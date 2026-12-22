#include "SubitemUpdaterV2.h"
#include "Subitem.h"
#include "Profileitem.h"
#include "Profileexitem.h"
#include "ConfigGenerator.h"
#include "XrayApi.h"
#include "PortManager.h"
#include "Utils.h"
#include "Logger.h"
#include "CurlEasyHandle.h"
#include "NetworkMonitor.h"
#include "service/DatabaseConnectionService.h"

#include <curl/curl.h>
#include <chrono>
#include <ctime>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <array>
#include <functional>
#include <cstdint>
#include <cstring>
#include <random>
#include <windows.h>

namespace update {

namespace {

    void bindTextOrNull(sqlite3_stmt* stmt, int idx, const std::string& val) {
        if (val.empty()) {
            sqlite3_bind_null(stmt, idx);
        } else {
            sqlite3_bind_text(stmt, idx, val.c_str(), -1, SQLITE_TRANSIENT);
        }
    }


    // Pre-filter invalid proxies using checkRequired() + network validation
    bool isValidProxy(const db::models::Profileitem& p, std::string* reason = nullptr) {
        try {
            p.checkRequired();
        } catch (const std::exception& e) {
            if (reason != nullptr) *reason = std::string("地址或端口无效: ") + e.what();
            Logger::write("SKIP: " + p.address + ":" + p.port + " - " + e.what(), LogLevel::INFO);
            return false;
        }
        if (!p.network.empty() && !utils::isValidNetwork(p.network)) {
            if (reason != nullptr) *reason = "网络类型无效: " + p.network;
            Logger::write("SKIP: " + p.address + ":" + p.port + " - invalid network: '" + p.network + "'", LogLevel::WARN);
            return false;
        }
        if (!utils::isPrintableAscii(p.security) || !utils::isPrintableAscii(p.id)) {
            // Binary garbage in Security (cipher) / Id (password) can never be
            // injected into xray - reject before insert, matching the dedup
            // phase's deduplicateConfigErrorPhase check.
            if (reason != nullptr) *reason = "加密方式或凭据包含不可打印字符";
            Logger::write("SKIP: " + p.address + ":" + p.port + " - non-printable Security/Id (cannot build xray config)", LogLevel::WARN);
            return false;
        }
        if (!utils::isPublicAddress(p.address)) {
            if (reason != nullptr) *reason = "地址不是公网 IP";
            Logger::write("SKIP: " + p.address + ":" + p.port + " - private/invalid address", LogLevel::WARN);
            return false;
        }
        if (p.configtype == "1" || p.configtype == "5") {
            if (!utils::isValidUuid(p.id)) {
                if (reason != nullptr) *reason = "UUID 格式无效";
                Logger::write("SKIP: " + p.address + ":" + p.port + " - invalid UUID format", LogLevel::WARN);
                return false;
            }
        }
        if (p.configtype == "3") {
            if (!utils::isSupportedSsCipher(p.security)) {
                if (reason != nullptr) *reason = "不支持的 SS 加密方式: " + p.security;
                Logger::write("SKIP: " + p.address + ":" + p.port + " - unsupported SS cipher: '" + p.security + "'", LogLevel::WARN);
                return false;
            }
        }
        return true;
    }

    bool insertSubItem(sqlite3* db, const db::models::Subitem& subitem) {
        std::string sql = "INSERT INTO SubItem (Id, Remarks, Url, MoreUrl, Enabled, "
                         "UserAgent, Sort, Filter, AutoUpdateInterval, UpdateTime, "
                         "ConvertTarget, PrevProfile, NextProfile, PreSocksPort, Memo) "
                         "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)";
        
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
            Logger::write("ERROR: insertSubItem prepare failed: " + std::string(sqlite3_errmsg(db)), LogLevel::ERR);
            return false;
        }
        
        // 必须字段：不允许 NULL
        sqlite3_bind_text(stmt, 1, subitem.id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, subitem.remarks.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, subitem.url.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, subitem.enabled.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 7, subitem.sort.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 9, subitem.autoupdateinterval.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 10, subitem.updatetime.c_str(), -1, SQLITE_TRANSIENT);
        
        // 可选字段：空字符串绑定为 NULL
        bindTextOrNull(stmt, 4, subitem.moreurl);
        bindTextOrNull(stmt, 6, subitem.useragent);
        bindTextOrNull(stmt, 8, subitem.filter);
        bindTextOrNull(stmt, 11, subitem.converttarget);
        bindTextOrNull(stmt, 12, subitem.prevprofile);
        bindTextOrNull(stmt, 13, subitem.nextprofile);
        bindTextOrNull(stmt, 14, subitem.presocksport);
        bindTextOrNull(stmt, 15, subitem.memo);
        
        bool success = (sqlite3_step(stmt) == SQLITE_DONE);
        if (!success) {
            Logger::write("ERROR: insertSubItem failed for id=" + subitem.id + ": " + std::string(sqlite3_errmsg(db)), LogLevel::ERR);
        }
        sqlite3_finalize(stmt);
        return success;
    }
}

// True when the subscription URL targets a GitHub host (github.com /
// *.githubusercontent.com / gist...). Used only to decide whether a 404
// returned by the URL accelerator can be attributed to the origin - see
// httpStatusIsAboutOrigin in processSub().
static bool isGitHubHostedUrl(const std::string& url) {
    return url.find("github.com") != std::string::npos ||
           url.find("githubusercontent.com") != std::string::npos;
}

// Single label switch for an update method (task-report-format Task 2).
// Replaces the three inline switches (run methodsLog, run loop, runSingleWithProxy)
// and builds the runSingle update-methods label. Format is the lowercase
// method name; callers join with ", ".
std::string SubitemUpdaterV2::methodName(UpdateMethod method) {
    switch (method) {
        case UpdateMethod::Accelerator: return "accelerator";
        case UpdateMethod::Proxy: return "proxy";
        case UpdateMethod::Direct: return "direct";
    }
    return "unknown";
}

SubitemUpdaterV2::SubitemUpdaterV2(sqlite3* db,
                                    const std::string& xrayPath,
                                    const config::AppConfig& config,
                                    std::ofstream* logOut,
                                    const std::string& baseDir,
                                    std::atomic<bool>* externalCancel,
                                    const NetworkMonitor* netMon)
    : db_(db), xrayPath_(xrayPath), config_(config), logOut_(logOut), baseDir_(baseDir),
      xrayMgr_(nullptr), proxyFinder_(nullptr), xrayProcessId_(0), xrayJob_(nullptr),
      externalCancel_(externalCancel), netMon_(netMon) {
}

// ── batch-update breakdown helpers (owner request 2026-11-05) ──────────
int SubitemUpdaterV2::findUpdateStep(const std::string& subId) const {
    for (std::size_t i = 0; i < updateSteps_.size(); ++i) {
        if (updateSteps_[i].subId == subId) return static_cast<int>(i);
    }
    return -1;
}

void SubitemUpdaterV2::setUpdateStepStatus(const std::string& subId, UpdateStepStatus status) {
    const int idx = findUpdateStep(subId);
    if (idx < 0) return;
    UpdateStepStatus& cur = updateSteps_[static_cast<std::size_t>(idx)].status;
    // SUCCESS is sticky: a later retry-phase bookkeeping must not downgrade a
    // subscription that already updated this run (FAILED→SUCCESS upgrade IS
    // allowed when a retry succeeds, handled by the caller setting SUCCESS).
    if (cur == UpdateStepStatus::SUCCESS && status != UpdateStepStatus::SUCCESS) return;
    cur = status;
    publishUpdateSteps();
}

void SubitemUpdaterV2::publishUpdateSteps() {
    if (stepObserver_) {
        try { stepObserver_(updateSteps_); } catch (...) {}
    }
}

bool SubitemUpdaterV2::run(task::TaskStats* stats, std::string* updateMethods) {
    Logger::write("========================================", LogLevel::INFO);
    Logger::write("INFO: Starting SubitemUpdaterV2", LogLevel::INFO);
    Logger::write("========================================", LogLevel::INFO);

    // Fresh breakdown per run (the object may run only once, but be safe).
    updateSteps_.clear();
    dedupStepTracked_ = false;

    std::vector<UpdateMethod> methods = parseUpdateMethods(config_.update_methods);
    std::string methodsLog;
    for (const UpdateMethod& m : methods) {
        if (!methodsLog.empty()) methodsLog += ", ";
        methodsLog += methodName(m);
    }
    Logger::write("INFO: Update methods: " + methodsLog, LogLevel::INFO);

    // task-report-format Task 2: fill the update-methods out-param after the
    // label is built and before any early return (incl. the empty-subscription
    // return below), so the caller always receives the configured methods.
    if (updateMethods) {
        *updateMethods = methodsLog;
    }

    db::models::SubitemDAO subDao(db_);
    std::vector<db::models::Subitem> enabledSubs = subDao.getEnabledSubscriptions();

    if (enabledSubs.empty()) {
        Logger::write("No enabled subscriptions found", LogLevel::WARN);
        return true;
    }

    Logger::write("INFO: Found " + std::to_string(enabledSubs.size()) + " enabled subscriptions", LogLevel::INFO);

    // Task-monitor breakdown: one row per enabled subscription, plus the
    // trailing 清洗 row when post-update dedup will run (owner 2026-11-05).
    for (const db::models::Subitem& sub : enabledSubs) {
        UpdateStepInfo info;
        info.subId = sub.id;
        info.remarks = sub.remarks;
        info.status = UpdateStepStatus::PENDING;
        updateSteps_.push_back(info);
    }
    if (config_.dedup_after_update && config_.dedup_enabled) {
        UpdateStepInfo dedupRow;
        dedupRow.subId = kDedupStepId;
        dedupRow.remarks = dedupStepName();
        dedupRow.status = UpdateStepStatus::PENDING;
        dedupStepTracked_ = true;
        updateSteps_.push_back(dedupRow);
    }
    publishUpdateSteps();

    bool needProxy = false;
    for (const UpdateMethod& m : methods) {
        if (m == UpdateMethod::Proxy) {
            needProxy = true;
            break;
        }
    }

    int proxySocksPort = -1;
    int proxyApiPort = -1;
    (void)proxyApiPort;
    int totalSubs = enabledSubs.size();

    if (needProxy && !enabledSubs.empty()) {
        Logger::write("INFO: Pre-finding proxy...", LogLevel::INFO);
        std::pair<int, int> result = getProxyPorts(enabledSubs[0].url);
        proxySocksPort = result.first;
        proxyApiPort = result.second;
        if (proxySocksPort > 0) {
            Logger::write("INFO: Pre-found working proxy, socks=" + std::to_string(proxySocksPort), LogLevel::INFO);
        } else {
            Logger::write("WARN: Failed to find working proxy", LogLevel::WARN);
        }
    }

    int successCount = 0;
    int skippedCount = 0;
    int attemptedCount = 0;
    int parsedProfiles = 0;
    int insertedProfiles = 0;
    std::vector<std::tuple<std::string, std::string, std::string>> failedSubs;
    int phaseIndex = 0;
    int phaseCount = static_cast<int>(methods.size());

    for (const UpdateMethod& method : methods) {
        phaseIndex++;
        const std::string methodLabel = methodName(method);

        // First phase: process all enabled subs. Later phases: only failed subs.
        if (phaseIndex == 1 && enabledSubs.empty()) continue;
        if (phaseIndex > 1 && failedSubs.empty()) continue;

        size_t subsCount = (phaseIndex == 1) ? enabledSubs.size() : failedSubs.size();

        Logger::write("========================================", LogLevel::INFO);
        Logger::write("INFO: Phase " + std::to_string(phaseIndex) + "/" + std::to_string(phaseCount)
                       + " - " + methodLabel + " connection (" + std::to_string(subsCount) + " subs)", LogLevel::INFO);
        Logger::write("========================================", LogLevel::INFO);

        std::vector<std::tuple<std::string, std::string, std::string>> stillFailed;
        int phaseSuccess = 0;
        int phaseFail = 0;

        std::function<bool(const std::string&, const std::string&, const std::string&)> processSub = [&](const std::string& subId, const std::string& subRemarks,
                               const std::string& subUrl) {
            if (isCancelled()) return false;
            if (netMon_ && !netMon_->IsConnected()) {
                Logger::write("[SubitemUpdaterV2] network disconnected — aborting subscription update", LogLevel::WARN);
                return false;
            }

            Logger::write("INFO: " + methodLabel + ": " + subUrl, LogLevel::REPORT);
            // Task-monitor: this subscription is being fetched right now
            // (retry phases re-enter RUNNING; SUCCESS is sticky).
            setUpdateStepStatus(subId, UpdateStepStatus::RUNNING);

            std::string content;
            long httpStatus = 0;
            switch (method) {
                case UpdateMethod::Accelerator:
                    content = fetchUrlViaAccelerator(subUrl, &httpStatus);
                    break;
                case UpdateMethod::Proxy:
                    if (proxySocksPort > 0) {
                        content = fetchUrlViaProxy(subUrl, proxySocksPort, &httpStatus);
                    }
                    break;
                case UpdateMethod::Direct:
                    content = fetchUrl(subUrl, &httpStatus);
                    break;
            }

            // A 404 is only authoritative evidence about the SUBSCRIPTION when the
            // response can be attributed to the origin:
            //  - direct / proxy fetch, or accelerator with no accelerator_url
            //    (fetchUrlViaAccelerator degrades to a plain direct fetch):
            //    the request reached the origin -> trust the 404;
            //  - accelerator configured AND the target is GitHub-hosted
            //    (isGitHubHostedUrl): the accelerator (production: gh-proxy.com)
            //    transparently relays GitHub content and forwards the origin's
            //    status code, so its 404 is still the origin's verdict. Production
            //    runs update_methods = ["accelerator"], so without this arm the
            //    whole 404-marking feature would never fire there;
            //  - accelerator + NON-GitHub target: the accelerator itself may be
            //    refusing the target (it is GitHub-specific) -> the 404 says
            //    nothing about the origin, keep the old retry behaviour.
            const bool httpStatusIsAboutOrigin =
                (method != UpdateMethod::Accelerator) || config_.accelerator_url.empty() ||
                isGitHubHostedUrl(subUrl);

            if (isCancelled()) return false;
            if (netMon_ && !netMon_->IsConnected()) {
                Logger::write("[SubitemUpdaterV2] network disconnected — aborting subscription update", LogLevel::WARN);
                return false;
            }

            if (!content.empty()) {
                Logger::write("INFO: " + methodLabel + " connection successful", LogLevel::INFO);
                std::vector<db::models::Profileitem> profiles = parseSubscription(content, subId);
                if (!profiles.empty()) {
                    ProfileWriteStats writeStats;
                    updateProfileItems(subId, profiles, &writeStats);
                    parsedProfiles += writeStats.parsed;
                    insertedProfiles += writeStats.inserted;
                    successCount++;
                    phaseSuccess++;
                    setUpdateStepStatus(subId, UpdateStepStatus::SUCCESS);
                    // Upstream produced nodes again -> drop the 404- marker if any.
                    clearSourceGoneMarker(subId, subRemarks);
                    Logger::write("INFO: Updated successfully: " + subId, LogLevel::INFO);
                    std::string newTime = getCurrentTimestamp();
                    std::string updateSql = "UPDATE SubItem SET UpdateTime = '" + newTime + "' WHERE Id = '" + subId + "'";
                    execSql(updateSql, "[SubitemUpdaterV2] SQL exec failed");
                } else {
                    // HTTP 404 means the upstream repository/endpoint is gone: the
                    // body ("404: Not Found") is non-empty, so without this check it
                    // would be reported as "Parse failed" and retried through every
                    // remaining method — three futile fetches per dead subscription.
                    // A gone source cannot recover on its own, so the row is marked
                    // (Remarks += "404-", Enabled = 0) to make the failure visible in
                    // the UI list and to stop it from feeding scheduled updates.
                    // The marker is NOT a death sentence: run() still probes marked
                    // subscriptions once per run and clears it if nodes come back.
                    if (httpStatus == 404 && httpStatusIsAboutOrigin) {
                        phaseFail++;
                        markSourceGone(subId, subRemarks);
                        setUpdateStepStatus(subId, UpdateStepStatus::FAILED);
                        Logger::write("ERROR: Subscription source gone (HTTP 404): " + subId
                                      + " remarks=" + subRemarks + " url=" + subUrl
                                      + " - upstream removed/renamed; marked and disabled",
                                      LogLevel::ERR);
                    } else {
                        phaseFail++;
                        stillFailed.push_back({subId, subRemarks, subUrl});
                        // Still recoverable in a later phase → FAILED for now;
                        // the retry loop re-enters RUNNING and may upgrade it.
                        setUpdateStepStatus(subId, UpdateStepStatus::FAILED);
                        Logger::write("ERROR: Parse failed: " + subId + " (http=" + std::to_string(httpStatus)
                                      + ", content=" + std::to_string(content.size()) + " bytes)", LogLevel::ERR);
                    }
                }
            } else {
                Logger::write(methodLabel + " connection failed", LogLevel::ERR);
                phaseFail++;
                stillFailed.push_back({subId, subRemarks, subUrl});
                setUpdateStepStatus(subId, UpdateStepStatus::FAILED);
                Logger::write("ERROR: Failed to update: " + subId, LogLevel::ERR);
            }
            return true;
        };

        if (phaseIndex == 1) {
            for (size_t i = 0; i < enabledSubs.size(); ++i) {
                if (isCancelled()) {
                    Logger::write("INFO: Update cancelled by user during " + methodLabel + " phase", LogLevel::REPORT);
                    break;
                }
                if (netMon_ && !netMon_->IsConnected()) {
                    Logger::write("[SubitemUpdaterV2] network disconnected — aborting update", LogLevel::WARN);
                    break;
                }
                const db::models::Subitem& sub = enabledSubs[i];
                if (shouldSkipUpdate(sub)) {
                    Logger::write("INFO: Skipping sub " + sub.id + " (within update interval)", LogLevel::INFO);
                    setUpdateStepStatus(sub.id, UpdateStepStatus::SKIPPED);
                    ++skippedCount;   // skipped, NOT failed (bugfix 2026-11-26)
                    continue;
                }
                Logger::write("[" + std::to_string(i + 1) + "/" + std::to_string(enabledSubs.size()) + "] " + methodLabel + ": " + sub.url, LogLevel::REPORT);
                attemptedCount++;
                if (!processSub(sub.id, sub.remarks, sub.url)) break;
            }
        } else {
            for (size_t i = 0; i < failedSubs.size(); ++i) {
                if (isCancelled()) {
                    Logger::write("INFO: Update cancelled by user during " + methodLabel + " phase", LogLevel::REPORT);
                    break;
                }
                if (netMon_ && !netMon_->IsConnected()) {
                    Logger::write("[SubitemUpdaterV2] network disconnected — aborting update", LogLevel::WARN);
                    break;
                }
                Logger::write("[" + std::to_string(i + 1) + "/" + std::to_string(failedSubs.size()) + "] " + methodLabel + ": " + std::get<2>(failedSubs[i]), LogLevel::REPORT);
                if (!processSub(std::get<0>(failedSubs[i]), std::get<1>(failedSubs[i]), std::get<2>(failedSubs[i]))) break;
            }
        }

        Logger::write("INFO: Phase " + std::to_string(phaseIndex) + " (" + methodLabel + "): "
                       + std::to_string(phaseSuccess) + " success, " + std::to_string(phaseFail) + " failed", LogLevel::INFO);

        if (phaseIndex == 1) {
            failedSubs = std::move(stillFailed);
        } else {
            failedSubs = std::move(stillFailed);
        }
    }

    releaseProxyPorts();

    Logger::write("========================================", LogLevel::REPORT);
    Logger::write("Update Summary", LogLevel::REPORT);
    Logger::write("Total subscriptions: " + std::to_string(totalSubs), LogLevel::REPORT);
    Logger::write("Update methods: " + methodsLog, LogLevel::REPORT);
    // Skipped (within update interval) is its own bucket: it is not a failure
    // (bugfix 2026-11-26). failed = total - success - skipped.
    const int failedCount = totalSubs - successCount - skippedCount;
    Logger::write("Total - Success: " + std::to_string(successCount)
                   + ", Failed: " + std::to_string(failedCount)
                   + ", Skipped: " + std::to_string(skippedCount), LogLevel::REPORT);

    // Report stats at the existing Update Summary (task-report-hover Task 4).
    // Uses only the counts the summary already reports; never recomputes.
    if (stats) {
        stats->total = totalSubs;
        stats->success = successCount;
        stats->skipped = skippedCount;
        stats->failed = failedCount;
        stats->profilesParsed = parsedProfiles;
        stats->profilesInserted = insertedProfiles;
        // Identities of failed subscriptions for the report (2026-11-26): the
        // final breakdown already marks every genuinely failed row FAILED
        // (retry-then-success rows are SUCCESS, skipped rows are SKIPPED).
        stats->failures.clear();
        for (const UpdateStepInfo& row : updateSteps_) {
            if (row.subId == kDedupStepId) continue;
            if (row.status != UpdateStepStatus::FAILED) continue;
            task::TaskFailure failure;
            failure.name = row.remarks;
            failure.id = row.subId;
            stats->failures.push_back(failure);
        }
    }

    if (!failedSubs.empty()) {
        Logger::write("========================================", LogLevel::REPORT);
        Logger::write("Failed subscriptions:", LogLevel::REPORT);
        for (const std::tuple<std::string, std::string, std::string>& sub : failedSubs) {
            Logger::write("  Id: " + std::get<0>(sub) + ", Remarks: " + std::get<1>(sub) + ", URL: " + std::get<2>(sub), LogLevel::REPORT);
        }
    }
    Logger::write("========================================", LogLevel::REPORT);

    // Final breakdown pass: rows still PENDING/RUNNING were never reached
    // (user cancel or network abort mid-loop) — show them as CANCELLED so the
    // monitor never freezes on RUNNING. FAILED rows stay FAILED: they were
    // genuinely attempted and every configured method was exhausted. The
    // dedup row is excluded — it runs right below (or was gated off).
    for (UpdateStepInfo& row : updateSteps_) {
        if (row.subId == kDedupStepId) continue;
        if (row.status == UpdateStepStatus::PENDING || row.status == UpdateStepStatus::RUNNING) {
            row.status = UpdateStepStatus::CANCELLED;
        }
    }
    publishUpdateSteps();

    if (config_.dedup_after_update && config_.dedup_enabled) {
        Logger::write("INFO: Running dedup after subscription update...", LogLevel::INFO);
        setUpdateStepStatus(kDedupStepId, UpdateStepStatus::RUNNING);
        const bool dedupOk = deduplicate();
        setUpdateStepStatus(kDedupStepId,
                            dedupOk ? UpdateStepStatus::SUCCESS : UpdateStepStatus::FAILED);
    } else if (dedupStepTracked_) {
        // Row was built but the dedup gate flipped meanwhile — be honest.
        setUpdateStepStatus(kDedupStepId, UpdateStepStatus::SKIPPED);
    }

    if (successCount <= 0) {
        if (!enabledSubs.empty() && attemptedCount == 0) {
            Logger::write("All subscriptions skipped by update interval - nothing to update", LogLevel::REPORT);
            return true;
        }
        if (!enabledSubs.empty()) {
            Logger::write("All subscriptions failed to update - check network connectivity", LogLevel::ERR);
        }
    }
    return successCount > 0;
}

bool SubitemUpdaterV2::runSingle(const std::string& subId, task::TaskStats* stats,
                                 std::string* updateMethods) {
    Logger::write("INFO: runSingle - subId: " + subId, LogLevel::INFO);

    // Build the update-methods label FIRST and fill the out-param before any
    // early return (task-report-format Task 2), so a caller always receives the
    // configured methods even on the not-found / disabled / skip paths.
    std::vector<UpdateMethod> methods = parseUpdateMethods(config_.update_methods);
    std::string methodsText;
    for (const UpdateMethod& m : methods) {
        if (!methodsText.empty()) methodsText += ", ";
        methodsText += methodName(m);
    }
    if (updateMethods) {
        *updateMethods = methodsText;
    }

    std::optional<db::models::Subitem> optSub = getSubscription(subId);
    if (!optSub) {
        Logger::write("ERROR: Subscription not found: " + subId, LogLevel::ERR);
        return false;
    }
    const db::models::Subitem& sub = *optSub;

    if (sub.enabled != "1") {
        Logger::write("ERROR: Subscription is disabled: " + subId, LogLevel::ERR);
        return false;
    }

    if (shouldSkipUpdate(sub)) {
        Logger::write("INFO: Skipping sub " + sub.id + " (within update interval)", LogLevel::INFO);
        // Skipped, NOT failed (bugfix 2026-11-26).
        if (stats) {
            stats->total = 1;
            stats->success = 0;
            stats->failed = 0;
            stats->skipped = 1;
            stats->profilesParsed = 0;
            stats->profilesInserted = 0;
            stats->failures.clear();
        }
        return true;
    }

    if (isCancelled()) {
        Logger::write("INFO: Single update cancelled by user: " + subId, LogLevel::REPORT);
        return false;
    }
    if (netMon_ && !netMon_->IsConnected()) {
        Logger::write("[SubitemUpdaterV2] network disconnected — aborting single update: " + subId, LogLevel::WARN);
        return false;
    }
    ProfileWriteStats writeStats;
    bool result = updateWithMethods(sub.url, sub.id, methods, &writeStats);

    if (result) {
        std::string newTime = getCurrentTimestamp();
        std::string updateSql = "UPDATE SubItem SET UpdateTime = '" + newTime + "' WHERE Id = '" + sub.id + "'";
        execSql(updateSql, "[SubitemUpdaterV2] SQL exec failed");
    }

    releaseProxyPorts();

    if (config_.dedup_after_update && config_.dedup_enabled) {
        Logger::write("INFO: Running dedup after subscription update...", LogLevel::INFO);
        deduplicate();
    }

    // Single-subscription outcome (task-report-hover Task 4): one item total.
    // A failure also records the subscription name + id for the report
    // (2026-11-26).
    if (stats) {
        stats->total = 1;
        stats->success = result ? 1 : 0;
        stats->failed = result ? 0 : 1;
        stats->skipped = 0;
        stats->profilesParsed = writeStats.parsed;
        stats->profilesInserted = writeStats.inserted;
        stats->failures.clear();
        if (!result) {
            task::TaskFailure failure;
            failure.name = sub.remarks;
            failure.id = sub.id;
            stats->failures.push_back(failure);
        }
    }

    return result;
}

bool SubitemUpdaterV2::runSingleWithProxy(const std::string& subId, int socksPort) {
    Logger::write("INFO: runSingleWithProxy - subId: " + subId + ", socksPort: " + std::to_string(socksPort), LogLevel::INFO);

    std::optional<db::models::Subitem> optSub = getSubscription(subId);
    if (!optSub) {
        Logger::write("ERROR: Subscription not found: " + subId, LogLevel::ERR);
        return false;
    }
    const db::models::Subitem& sub = *optSub;

    if (sub.enabled != "1") {
        Logger::write("ERROR: Subscription is disabled: " + subId, LogLevel::ERR);
        return false;
    }

    if (shouldSkipUpdate(sub)) {
        Logger::write("INFO: Skipping sub " + subId + " (within update interval)", LogLevel::INFO);
        return true;
    }

    if (isCancelled()) {
        Logger::write("INFO: Single proxy update cancelled by user: " + subId, LogLevel::REPORT);
        return false;
    }
    if (netMon_ && !netMon_->IsConnected()) {
        Logger::write("[SubitemUpdaterV2] network disconnected — aborting single proxy update: " + subId, LogLevel::WARN);
        return false;
    }
    std::string content = fetchUrlViaProxy(sub.url, socksPort);
    if (content.empty()) {
        Logger::write("Failed to fetch via proxy", LogLevel::INFO);
        return false;
    }

    std::vector<db::models::Profileitem> profiles = parseSubscription(content, sub.id);
    bool result = updateProfileItems(sub.id, profiles);
    // Only update UpdateTime when we actually fetched and parsed content successfully
    if (result) {
        std::string newTime = getCurrentTimestamp();
        std::string updateSql = "UPDATE SubItem SET UpdateTime = '" + newTime + "' WHERE Id = '" + sub.id + "'";
        execSql(updateSql, "[SubitemUpdaterV2] SQL exec failed");
    }
    return result;
}

bool SubitemUpdaterV2::execSql(const std::string& sql, const std::string& errorContext) {
    char* errMsg = nullptr;
    if (sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &errMsg) != SQLITE_OK) {
        Logger::write(errorContext + ": " + std::string(errMsg), LogLevel::ERR);
        sqlite3_free(errMsg);
        return false;
    }
    return true;
}

bool SubitemUpdaterV2::execSqlBind(const std::string& sql, const std::string& first,
                                    const std::string& second) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        Logger::write("ERROR: SQL prepare failed - " + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
        return false;
    }
    // SQLITE_TRANSIENT: sqlite3 copies the bound text, so the caller's
    // std::string may go out of scope immediately after this call.
    sqlite3_bind_text(stmt, 1, first.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, second.c_str(), -1, SQLITE_TRANSIENT);
    const bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    if (!ok) {
        Logger::write("ERROR: SQL exec failed - " + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
    }
    sqlite3_finalize(stmt);
    return ok;
}

bool SubitemUpdaterV2::hasSourceGoneMarker(const std::string& remarks) {
    return remarks.compare(0, std::strlen(kSourceGonePrefix), kSourceGonePrefix) == 0;
}

void SubitemUpdaterV2::markSourceGone(const std::string& subId, const std::string& remarks) {
    if (hasSourceGoneMarker(remarks)) {
        // Already marked. Still make sure Enabled is 0 — a user may have
        // re-enabled it manually after the source disappeared again.
        execSqlBind("UPDATE SubItem SET Enabled = 0 WHERE Id = ?1", subId, std::string());
        return;
    }
    // A remark consisting only of the prefix marker would be indistinguishable
    // from an unmarked empty remark, so refuse to create that degenerate row.
    if (remarks.empty()) {
        Logger::write("WARN: cannot mark source gone for " + subId
                      + " - remark is empty, prefix would be indistinguishable", LogLevel::WARN);
        execSqlBind("UPDATE SubItem SET Enabled = 0 WHERE Id = ?1", subId, std::string());
        return;
    }
    const std::string marked = std::string(kSourceGonePrefix) + remarks;
    if (execSqlBind("UPDATE SubItem SET Remarks = ?1, Enabled = 0 WHERE Id = ?2", marked, subId)) {
        Logger::write("Marked subscription source gone: " + subId
                      + " remarks=" + marked + " (Enabled=0; still probed for recovery)",
                      LogLevel::REPORT);
    }
}

void SubitemUpdaterV2::clearSourceGoneMarker(const std::string& subId, const std::string& remarks) {
    if (!hasSourceGoneMarker(remarks)) return;
    const std::size_t prefixLen = std::strlen(kSourceGonePrefix);
    const std::string restored = remarks.substr(prefixLen);
    // Only the Remarks column is touched: Enabled is deliberately left at 0 so a
    // recovered source does not silently rejoin the scheduled update batch.
    // Re-enabling stays an explicit user action (UI checkbox), which is the
    // point of having marked it gone in the first place.
    if (execSqlBind("UPDATE SubItem SET Remarks = ?1 WHERE Id = ?2", restored, subId)) {
        Logger::write("Subscription source recovered: " + subId
                      + " remarks=" + restored + " (404- prefix removed; Enabled left as-is)",
                      LogLevel::REPORT);
    }
}

std::vector<db::models::Subitem> SubitemUpdaterV2::getSourceGoneSubscriptions() {
    std::vector<db::models::Subitem> subs;
    std::string sql = "SELECT * FROM SubItem WHERE Enabled = 0 AND Remarks LIKE '404-%';";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        Logger::write("ERROR: SQL prepare failed - " + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
        return subs;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        subs.push_back(db::models::Subitem::fromStmt(stmt));
    }
    sqlite3_finalize(stmt);
    return subs;
}

std::optional<db::models::Subitem> SubitemUpdaterV2::getSubscription(const std::string& subId) {
    std::string sql = "SELECT * FROM SubItem WHERE Id = '" + subId + "';";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        Logger::write("ERROR: SQL prepare failed - " + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
        return std::nullopt;
    }

    db::models::Subitem sub;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        sub = db::models::Subitem::fromStmt(stmt);
    }
    sqlite3_finalize(stmt);

    if (sub.id.empty()) {
        return std::nullopt;
    }
    return sub;
}

bool SubitemUpdaterV2::updateWithMethods(const std::string& subUrl, const std::string& subId,
                                          const std::vector<UpdateMethod>& methods,
                                          ProfileWriteStats* writeStats) {
    // Read the remark once: it carries the "404-" marker that has to be added or
    // removed when this single-subscription update concludes.
    std::string subRemarks;
    std::optional<db::models::Subitem> markerRow = getSubscription(subId);
    if (markerRow) subRemarks = markerRow->remarks;

    for (const UpdateMethod& method : methods) {
        const std::string methodLabel = methodName(method);

        Logger::write("INFO: Trying " + methodLabel + " connection...", LogLevel::INFO);

        std::string content;
        long httpStatus = 0;
        switch (method) {
            case UpdateMethod::Accelerator:
                content = fetchUrlViaAccelerator(subUrl, &httpStatus);
                break;
            case UpdateMethod::Proxy: {
                std::pair<int, int> proxyResult = getProxyPorts(subUrl);
                int socks = proxyResult.first;
                if (socks > 0) {
                    content = fetchUrlViaProxy(subUrl, socks, &httpStatus);
                } else {
                    Logger::write("WARN: No proxy available for " + methodLabel, LogLevel::WARN);
                }
                break;
            }
            case UpdateMethod::Direct:
                content = fetchUrl(subUrl, &httpStatus);
                break;
        }

        if (!content.empty()) {
            Logger::write("INFO: " + methodLabel + " connection successful", LogLevel::INFO);
            std::vector<db::models::Profileitem> profiles = parseSubscription(content, subId);
            if (!profiles.empty()) {
                clearSourceGoneMarker(subId, subRemarks);
                ProfileWriteStats ws;
                const bool ok = updateProfileItems(subId, profiles, &ws);
                if (writeStats != nullptr) *writeStats = ws;
                return ok;
            }
            // Same rationale as processSub(): a 404 body is non-empty, so without
            // this branch a dead upstream is indistinguishable from a parse bug and
            // every remaining method is tried for nothing. The three-arm origin
            // attribution (direct / accelerator+GitHub / accelerator+non-GitHub)
            // is spelled out at httpStatusIsAboutOrigin in processSub().
            const bool statusIsAboutOrigin =
                (method != UpdateMethod::Accelerator) || config_.accelerator_url.empty() ||
                isGitHubHostedUrl(subUrl);
            if (httpStatus == 404 && statusIsAboutOrigin) {
                markSourceGone(subId, subRemarks);
                Logger::write("ERROR: Subscription source gone (HTTP 404): " + subId
                              + " url=" + subUrl
                              + " - upstream removed/renamed; marked and disabled",
                              LogLevel::ERR);
                return false;
            }
        }
    }

    return false;
}

std::string SubitemUpdaterV2::fetchUrlViaAccelerator(const std::string& url, long* httpStatus) {
    if (httpStatus) *httpStatus = 0;
    if (config_.accelerator_url.empty()) {
        Logger::write("accelerator_url empty, falling back to direct fetch", LogLevel::ERR);
        return fetchUrl(url, httpStatus);
    }
    std::string joinedUrl = utils::joinUrl(config_.accelerator_url, url);
    Logger::write("INFO: Fetching via accelerator: " + joinedUrl, LogLevel::INFO);
    return fetchUrl(joinedUrl, httpStatus);
}

std::string SubitemUpdaterV2::fetchUrl(const std::string& url, long* httpStatus) {
    if (httpStatus) *httpStatus = 0;
    try {
        std::string response;
        CurlEasyHandle curl;
        curl.setUrl(url)
            .setWriteCallback(CurlEasyHandle::writeCallback, &response)
            .setFollowLocation()
            .setConnectTimeoutMs(config_.subscription_connect_timeout_ms)
            .setTimeoutMs(config_.subscription_timeout_ms);

        curl.perform();
        if (httpStatus) *httpStatus = curl.getResponseCode();
        return response;

    } catch (const std::exception& e) {
        Logger::write("fetchUrl failed - " + std::string(e.what()), LogLevel::ERR);
        return "";
    }
}

std::string SubitemUpdaterV2::fetchUrlViaProxy(const std::string& url, int socksPort, long* httpStatus) {
    if (httpStatus) *httpStatus = 0;
    try {
        std::string response;
        CurlEasyHandle curl;
        std::string proxyStr = "socks5h://127.0.0.1:" + std::to_string(socksPort);
        
        curl.setProxy(proxyStr)
            .setUrl(url)
            .setWriteCallback(CurlEasyHandle::writeCallback, &response)
            .setFollowLocation()
            .setConnectTimeoutMs(config_.subscription_connect_timeout_ms)
            .setTimeoutMs(config_.subscription_timeout_ms)
            // SSL verification disabled: proxy endpoints may use self-signed certificates
            .setSslVerifyPeer(false)
            .setSslVerifyHost(false);

        curl.perform();
        if (httpStatus) *httpStatus = curl.getResponseCode();
        return response;

    } catch (const std::exception& e) {
        Logger::write("fetchUrlViaProxy failed - " + std::string(e.what()), LogLevel::INFO);
        return "";
    }
}

std::vector<db::models::Profileitem> SubitemUpdaterV2::parseSubscription(const std::string& content, const std::string& subid) {
     SubscriptionParser parser;
     return parser.parse(content, subid);
 }
bool SubitemUpdaterV2::updateProfileItems(const std::string& subid,
                                          const std::vector<db::models::Profileitem>& profiles,
                                          ProfileWriteStats* stats,
                                          const std::atomic<bool>* cancelFlag) {
    if (stats != nullptr) {
        *stats = ProfileWriteStats{};
        stats->parsed = static_cast<int>(profiles.size());
    }

    // Empty input is not a failure, just no work to do.
    if (profiles.empty()) {
        Logger::write("INFO: No profiles to update (empty input)", LogLevel::INFO);
        return true;
    }

    // Never start a transaction on top of a leftover one: a previous task that
    // threw before COMMIT/ROLLBACK would otherwise have its half-written rows
    // committed (or locked) by this call.
    if (sqlite3_get_autocommit(db_) == 0) {
        Logger::write("ERROR: updateProfileItems refused: an open transaction already exists",
                      LogLevel::ERR);
        if (stats != nullptr) stats->transactionFailed = true;
        return false;
    }

    // Phase 0: pre-filter invalid proxies, keeping indices instead of copying
    // whole Profileitem objects (100k × 36 strings would otherwise double the
    // peak memory).
    std::vector<std::size_t> validIndices;
    validIndices.reserve(profiles.size());
    for (std::size_t i = 0; i < profiles.size(); ++i) {
        const db::models::Profileitem& p = profiles[i];
        std::string invalidReason;
        if (isValidProxy(p, &invalidReason)) {
            validIndices.push_back(i);
        } else if (stats != nullptr) {
            ++stats->invalid;
            if (stats->invalidSamples.size() < 10) {
                stats->invalidSamples.push_back(p.address + ":" + p.port);
            }
            if (stats->failureDetails.size() < 200) {
                task::TaskFailure failure;
                failure.name = p.address + ":" + p.port;
                failure.id = p.id;
                failure.line = p.sourceLine;
                failure.reason = invalidReason;
                stats->failureDetails.push_back(failure);
            }
        }
    }
    const int filteredCount = static_cast<int>(profiles.size() - validIndices.size());
    if (filteredCount > 0) {
        Logger::write("FILTER: Removed " + std::to_string(filteredCount) +
                          " invalid proxies before insert",
                      LogLevel::REPORT);
    }
    if (validIndices.empty()) {
        Logger::write("INFO: All profiles filtered out (no valid proxies to insert)",
                      LogLevel::INFO);
        return true;
    }

    int beginRc = sqlite3_exec(db_, "BEGIN TRANSACTION;", nullptr, nullptr, nullptr);
    if (beginRc != SQLITE_OK) {
        Logger::write("ERROR: BEGIN TRANSACTION failed - " +
                          std::string(sqlite3_errmsg(db_)),
                      LogLevel::ERR);
        if (stats != nullptr) stats->transactionFailed = true;
        return false;
    }

    int inserted = 0;

    // Dedup check: find existing record by lower(Address)+Port+ConfigType+lower(Id)+lower(Network).
    // Subid is selected only for statistics: the dedup key is intentionally global.
    const char* dedupSql = "SELECT IndexId, Subid FROM ProfileItem WHERE lower(Address)=lower(?) "
                           "AND (Port IS NULL OR Port='' OR Port=?) "
                           "AND ConfigType=? "
                           "AND lower(Id)=lower(?) "
                           "AND (Network IS NULL OR Network='' OR lower(Network)=lower(?)) "
                           "LIMIT 1";

    // Insert new ProfileItem
    const char* insertSql = "INSERT INTO ProfileItem (IndexId, ConfigType, ConfigVersion, Address, Port, Ports, Id, "
                           "AlterId, Security, Network, Remarks, HeaderType, RequestHost, Path, StreamSecurity, "
                           "AllowInsecure, Subid, IsSub, Flow, Sni, Alpn, CoreType, PreSocksPort, Fingerprint, "
                           "DisplayLog, PublicKey, ShortId, SpiderX, Mldsa65Verify, EchConfigList, Extra, MuxEnabled, Cert, "
                            "CertSha, EchForceQuery) "
                            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)";

    const char* exSql = "INSERT INTO ProfileExItem (indexid, delay, speed, sort, message, consecutive_failures) "
                        "VALUES (?, ?, ?, ?, ?, ?)";

    sqlite3_stmt* checkStmt = nullptr;
    if (sqlite3_prepare_v2(db_, dedupSql, -1, &checkStmt, nullptr) != SQLITE_OK) {
        Logger::write("ERROR: Dedup check prepare failed - " +
                          std::string(sqlite3_errmsg(db_)),
                      LogLevel::ERR);
        sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        if (stats != nullptr) stats->transactionFailed = true;
        return false;
    }

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, insertSql, -1, &stmt, nullptr) != SQLITE_OK) {
        Logger::write("ERROR: Insert prepare failed - " +
                          std::string(sqlite3_errmsg(db_)),
                      LogLevel::ERR);
        sqlite3_finalize(checkStmt);
        sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        if (stats != nullptr) stats->transactionFailed = true;
        return false;
    }

    sqlite3_stmt* exStmt = nullptr;
    if (sqlite3_prepare_v2(db_, exSql, -1, &exStmt, nullptr) != SQLITE_OK) {
        Logger::write("ERROR: ProfileExItem insert prepare failed - " +
                          std::string(sqlite3_errmsg(db_)),
                      LogLevel::ERR);
        sqlite3_finalize(checkStmt);
        sqlite3_finalize(stmt);
        sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        if (stats != nullptr) stats->transactionFailed = true;
        return false;
    }

    bool cancelledInWrite = false;
    try {
        std::size_t count = 0;
        for (const std::size_t idx : validIndices) {
            if (cancelFlag != nullptr && (count % 16u) == 0u && cancelFlag->load()) {
                cancelledInWrite = true;
                break;
            }
            ++count;
            const db::models::Profileitem& p = profiles[idx];
            if (count % 100 == 0) {
                Logger::write("Progress: " + std::to_string(count) + "/" +
                                  std::to_string(validIndices.size()) +
                                  " profiles processed",
                              LogLevel::REPORT);
            }

            sqlite3_reset(checkStmt);
            sqlite3_clear_bindings(checkStmt);
            sqlite3_bind_text(checkStmt, 1, p.address.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(checkStmt, 2, p.port.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(checkStmt, 3, p.configtype.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(checkStmt, 4, p.id.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(checkStmt, 5, p.network.c_str(), -1, SQLITE_TRANSIENT);

            const bool isDuplicate = (sqlite3_step(checkStmt) == SQLITE_ROW);
            if (isDuplicate) {
                const unsigned char* idRaw = sqlite3_column_text(checkStmt, 0);
                const unsigned char* ownerRaw = sqlite3_column_text(checkStmt, 1);
                const std::string existingId =
                    idRaw != nullptr ? reinterpret_cast<const char*>(idRaw) : std::string();
                const std::string owner =
                    ownerRaw != nullptr ? reinterpret_cast<const char*>(ownerRaw) : std::string();
                Logger::write("INFO: Skipping duplicate profile, keep existing IndexId: " + existingId,
                              LogLevel::INFO);
                if (stats != nullptr) {
                    ++stats->duplicates;
                    if (owner != subid) ++stats->duplicatesOtherSub;
                }
                continue;
            }

            sqlite3_reset(stmt);
            sqlite3_clear_bindings(stmt);
            sqlite3_bind_text(stmt, 1, p.indexid.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 2, p.configtype.c_str(), -1, SQLITE_TRANSIENT);
            bindTextOrNull(stmt, 3, p.configversion);
            sqlite3_bind_text(stmt, 4, p.address.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 5, p.port.c_str(), -1, SQLITE_TRANSIENT);
            bindTextOrNull(stmt, 6, p.ports);
            sqlite3_bind_text(stmt, 7, p.id.c_str(), -1, SQLITE_TRANSIENT);
            bindTextOrNull(stmt, 8, p.alterid);
            bindTextOrNull(stmt, 9, p.security);
            bindTextOrNull(stmt, 10, p.network);
            bindTextOrNull(stmt, 11, p.remarks);
            bindTextOrNull(stmt, 12, p.headertype);
            bindTextOrNull(stmt, 13, p.requesthost);
            bindTextOrNull(stmt, 14, p.path);
            bindTextOrNull(stmt, 15, p.streamsecurity);
            bindTextOrNull(stmt, 16, p.allowinsecure);
            bindTextOrNull(stmt, 17, p.subid);
            bindTextOrNull(stmt, 18, p.issub);
            bindTextOrNull(stmt, 19, p.flow);
            bindTextOrNull(stmt, 20, p.sni);
            bindTextOrNull(stmt, 21, p.alpn);
            bindTextOrNull(stmt, 22, p.coretype);
            bindTextOrNull(stmt, 23, p.presocksport);
            bindTextOrNull(stmt, 24, p.fingerprint);
            bindTextOrNull(stmt, 25, p.displaylog);
            bindTextOrNull(stmt, 26, p.publickey);
            bindTextOrNull(stmt, 27, p.shortid);
            bindTextOrNull(stmt, 28, p.spiderx);
            bindTextOrNull(stmt, 29, p.mldsa65verify);
            bindTextOrNull(stmt, 30, p.echconfiglist);
            bindTextOrNull(stmt, 31, p.extra);
            bindTextOrNull(stmt, 32, p.muxenabled);
            bindTextOrNull(stmt, 33, p.cert);
            bindTextOrNull(stmt, 34, p.certsha);
            bindTextOrNull(stmt, 35, p.echforcequery);

            if (sqlite3_step(stmt) == SQLITE_DONE) {
                ++inserted;
                if (stats != nullptr) ++stats->inserted;

                sqlite3_reset(exStmt);
                sqlite3_clear_bindings(exStmt);
                sqlite3_bind_text(exStmt, 1, p.indexid.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(exStmt, 2, "0", -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(exStmt, 3, "0", -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(exStmt, 4, "0", -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(exStmt, 5, "", -1, SQLITE_TRANSIENT);
                sqlite3_bind_int(exStmt, 6, 0);
                sqlite3_step(exStmt);
            } else {
                if (stats != nullptr) {
                    ++stats->failed;
                    if (stats->failureDetails.size() < 200) {
                        task::TaskFailure failure;
                        failure.name = p.address + ":" + p.port;
                        failure.id = p.id;
                        failure.line = p.sourceLine;
                        failure.reason = std::string("写入数据库失败: ") + sqlite3_errmsg(db_);
                        stats->failureDetails.push_back(failure);
                    }
                }
                Logger::write("ERROR: Insert failed for " + p.indexid + " - " +
                                  sqlite3_errmsg(db_),
                              LogLevel::ERR);
            }
        }
    } catch (...) {
        sqlite3_finalize(checkStmt);
        sqlite3_finalize(stmt);
        sqlite3_finalize(exStmt);
        if (sqlite3_get_autocommit(db_) == 0) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        }
        if (stats != nullptr) stats->transactionFailed = true;
        throw;
    }

    sqlite3_finalize(checkStmt);
    sqlite3_finalize(stmt);
    sqlite3_finalize(exStmt);

    // Last cancellation check before COMMIT: a cancel that arrived while the
    // loop was finishing must still roll back rather than commit.
    if (cancelFlag != nullptr && cancelFlag->load()) {
        cancelledInWrite = true;
    }
    if (cancelledInWrite) {
        const int rollbackRc = sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        if (rollbackRc != SQLITE_OK) {
            Logger::write("ERROR: ROLLBACK after cancel failed - " +
                              std::string(sqlite3_errmsg(db_)),
                          LogLevel::ERR);
            if (stats != nullptr) stats->transactionFailed = true;
        }
        if (stats != nullptr) stats->cancelled = true;
        Logger::write("INFO: updateProfileItems cancelled; transaction rolled back",
                      LogLevel::INFO);
        return false;
    }

    const int commitRc = sqlite3_exec(db_, "COMMIT;", nullptr, nullptr, nullptr);
    if (commitRc != SQLITE_OK) {
        Logger::write("ERROR: COMMIT failed - " + std::string(sqlite3_errmsg(db_)),
                      LogLevel::ERR);
        if (sqlite3_get_autocommit(db_) == 0) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        }
        if (stats != nullptr) stats->transactionFailed = true;
        return false;
    }

    if (stats != nullptr) stats->committed = true;
    Logger::write("Inserted " + std::to_string(inserted) +
                      " new profiles, skipped duplicates",
                  LogLevel::REPORT);
    // Dedup skips are normal behavior, not failures.
    return true;
}

std::pair<int, int> SubitemUpdaterV2::getProxyPorts(const std::string& targetUrl) {
    Logger::write("INFO: Getting proxy ports via ProxyFinder...", LogLevel::INFO);

    std::string configDir = baseDir_.empty() ? utils::getExecutableDir() + "/config" : baseDir_ + "/config";
    xrayMgr_ = XrayManager::getInstance(xrayPath_, configDir, config_.xray_workers, db_);

    int started = xrayMgr_->start(1, config_.xray_start_port, config_.xray_api_port);
    if (started == 0) {
        Logger::write("ERROR: Failed to start xray instance", LogLevel::ERR);
        XrayManager::release();
        xrayMgr_ = nullptr;
        return {-1, -1};
    }

proxyFinder_ = new ProxyFinder(db_, xrayMgr_, xrayPath_,
                                     config_.test_url,
                                     targetUrl,
                                     config_.test_timeout_ms,
                                     externalCancel_ ? externalCancel_ : nullptr);

    std::pair<int, int> result = proxyFinder_->findFirstWorkingProxy(targetUrl);
    Logger::write("INFO: ProxyFinder returned socks=" + std::to_string(result.first) + ", api=" + std::to_string(result.second), LogLevel::INFO);

    return result;
}

void SubitemUpdaterV2::releaseProxyPorts() {
    if (!xrayMgr_ && !proxyFinder_) {
        return;
    }
    Logger::write("INFO: Releasing proxy ports...", LogLevel::INFO);

    if (proxyFinder_) {
        proxyFinder_->release();
        delete proxyFinder_;
        proxyFinder_ = nullptr;
    }

    if (xrayMgr_) {
        xrayMgr_->stopAll();
        XrayManager::release();
        xrayMgr_ = nullptr;
    }

    Logger::write("INFO: Proxy ports released", LogLevel::INFO);
}

bool SubitemUpdaterV2::startXray(const std::string& indexId, int socksPort, int apiPort) {
    (void)indexId;
    (void)socksPort;
    (void)apiPort;
    return true;
}

void SubitemUpdaterV2::cleanupXray() {
    releaseProxyPorts();
}

bool SubitemUpdaterV2::shouldSkipUpdate(const db::models::Subitem& sub) const
{
    if (!config_.check_auto_update_interval)
        return false;

    if (sub.autoupdateinterval.empty() || sub.updatetime.empty())
        return false;

    int intervalMinutes = std::stoi(sub.autoupdateinterval);
    if (intervalMinutes <= 0)
        return false;

    if (sub.updatetime == "0")
        return false;

    try {
        std::chrono::system_clock::time_point lastUpdate = std::chrono::system_clock::from_time_t(std::stoll(sub.updatetime));
        std::chrono::system_clock::time_point now = std::chrono::system_clock::now();
        long long elapsed = std::chrono::duration_cast<std::chrono::minutes>(now - lastUpdate).count();
        return elapsed < intervalMinutes;
    } catch (...) {
        return false;
    }
}

std::vector<SubitemUpdaterV2::UpdateMethod> SubitemUpdaterV2::parseUpdateMethods(
    const std::vector<std::string>& methods)
{
    std::vector<UpdateMethod> result;
    for (const std::string& m : methods) {
        if (m == "accelerator" && std::find(result.begin(), result.end(), UpdateMethod::Accelerator) == result.end()) {
            result.push_back(UpdateMethod::Accelerator);
        } else if (m == "proxy" && std::find(result.begin(), result.end(), UpdateMethod::Proxy) == result.end()) {
            result.push_back(UpdateMethod::Proxy);
        } else if (m == "direct" && std::find(result.begin(), result.end(), UpdateMethod::Direct) == result.end()) {
            result.push_back(UpdateMethod::Direct);
        }
    }
    if (result.empty()) {
        result.push_back(UpdateMethod::Accelerator);
    }
    return result;
}

std::string SubitemUpdaterV2::getCurrentTimestamp() {
    std::chrono::system_clock::time_point now = std::chrono::system_clock::now();
    long long timestamp = std::chrono::duration_cast<std::chrono::seconds>(
        now.time_since_epoch()).count();
    return std::to_string(timestamp);
}

bool SubitemUpdaterV2::migrateSubscription(sqlite3* srcDb, sqlite3* dstDb,
                                             const std::string& subid) {
    if (subid.empty()) {
        return true; // No subscription to migrate
    }
    
    // Check if subscription exists in target DB
    std::string checkSql = "SELECT COUNT(*) FROM SubItem WHERE Id = ?";
    sqlite3_stmt* checkStmt = nullptr;
    bool exists = false;
    
    if (sqlite3_prepare_v2(dstDb, checkSql.c_str(), -1, &checkStmt, nullptr) != SQLITE_OK) {
        Logger::write("ERROR: Check prepare failed: " + std::string(sqlite3_errmsg(dstDb)), LogLevel::ERR);
        return false;
    }
    sqlite3_bind_text(checkStmt, 1, subid.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(checkStmt) == SQLITE_ROW) {
        exists = sqlite3_column_int(checkStmt, 0) > 0;
    }
    sqlite3_finalize(checkStmt);
    
    if (exists) {
        return true; // Already exists, skip
    }
    
    // Get subscription from source DB
    std::string srcSql = "SELECT * FROM SubItem WHERE Id = ?";
    sqlite3_stmt* srcStmt = nullptr;
    db::models::Subitem subitem;
    
    if (sqlite3_prepare_v2(srcDb, srcSql.c_str(), -1, &srcStmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(srcStmt, 1, subid.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(srcStmt) == SQLITE_ROW) {
            subitem = db::models::Subitem::fromStmt(srcStmt);
        }
        sqlite3_finalize(srcStmt);
    } else {
        Logger::write("ERROR: migrateSubscription prepare failed for src: " + std::string(sqlite3_errmsg(srcDb)), LogLevel::ERR);
        return false;
    }

    if (subitem.id.empty()) {
        return false; // No valid subscription found
    }
    
    // New subscriptions synced to target should start disabled
    subitem.enabled = "0";

    return insertSubItem(dstDb, subitem);
}

bool SubitemUpdaterV2::migrateProxy(sqlite3* srcDb, sqlite3* dstDb,
                                     const db::models::Profileitem& proxy) {
    // Check if proxy exists in target DB
    std::string checkSql = "SELECT COUNT(*) FROM ProfileItem WHERE IndexId = ?";
    sqlite3_stmt* checkStmt = nullptr;
    bool exists = false;
    
    if (sqlite3_prepare_v2(dstDb, checkSql.c_str(), -1, &checkStmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(checkStmt, 1, proxy.indexid.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(checkStmt) == SQLITE_ROW) {
            exists = sqlite3_column_int(checkStmt, 0) > 0;
        }
        sqlite3_finalize(checkStmt);
    }
    
    if (exists) {
        // UPDATE existing proxy
        std::string updateSql = "UPDATE ProfileItem SET ConfigType = ?, ConfigVersion = ?, Address = ?, Port = ?, Ports = ?, Id = ?, AlterId = ?, Security = ?, Network = ?, Remarks = ?, HeaderType = ?, RequestHost = ?, Path = ?, StreamSecurity = ?, AllowInsecure = ?, SubId = ?, IsSub = ?, Flow = ?, Sni = ?, Alpn = ?, CoreType = ?, PreSocksPort = ?, Fingerprint = ?, DisplayLog = ?, PublicKey = ?, ShortId = ?, SpiderX = ?, Mldsa65Verify = ?, Extra = ?, MuxEnabled = ?, Cert = ?, CertSha = ?, EchConfigList = ?, EchForceQuery = ?, Region = ? WHERE IndexId = ?";
        
        sqlite3_stmt* updateStmt = nullptr;
        if (sqlite3_prepare_v2(dstDb, updateSql.c_str(), -1, &updateStmt, nullptr) != SQLITE_OK) {
            Logger::write("UPDATE prepare failed for " + proxy.indexid + ": " + std::string(sqlite3_errmsg(dstDb)), LogLevel::ERR);
            return false;
        }
        
        // 必须字段：IndexId, Address, Port, Id, ConfigType
        sqlite3_bind_text(updateStmt, 1, proxy.configtype.c_str(), -1, SQLITE_TRANSIENT);
        bindTextOrNull(updateStmt, 2, proxy.configversion);
        sqlite3_bind_text(updateStmt, 3, proxy.address.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(updateStmt, 4, proxy.port.c_str(), -1, SQLITE_TRANSIENT);
        bindTextOrNull(updateStmt, 5, proxy.ports);
        sqlite3_bind_text(updateStmt, 6, proxy.id.c_str(), -1, SQLITE_TRANSIENT);
        bindTextOrNull(updateStmt, 7, proxy.alterid);
        bindTextOrNull(updateStmt, 8, proxy.security);
        bindTextOrNull(updateStmt, 9, proxy.network);
        bindTextOrNull(updateStmt, 10, proxy.remarks);
        bindTextOrNull(updateStmt, 11, proxy.headertype);
        bindTextOrNull(updateStmt, 12, proxy.requesthost);
        bindTextOrNull(updateStmt, 13, proxy.path);
        bindTextOrNull(updateStmt, 14, proxy.streamsecurity);
        bindTextOrNull(updateStmt, 15, proxy.allowinsecure);
        bindTextOrNull(updateStmt, 16, proxy.subid);
        bindTextOrNull(updateStmt, 17, proxy.issub);
        bindTextOrNull(updateStmt, 18, proxy.flow);
        bindTextOrNull(updateStmt, 19, proxy.sni);
        bindTextOrNull(updateStmt, 20, proxy.alpn);
        bindTextOrNull(updateStmt, 21, proxy.coretype);
        bindTextOrNull(updateStmt, 22, proxy.presocksport);
        bindTextOrNull(updateStmt, 23, proxy.fingerprint);
        bindTextOrNull(updateStmt, 24, proxy.displaylog);
        bindTextOrNull(updateStmt, 25, proxy.publickey);
        bindTextOrNull(updateStmt, 26, proxy.shortid);
        bindTextOrNull(updateStmt, 27, proxy.spiderx);
        bindTextOrNull(updateStmt, 28, proxy.mldsa65verify);
        bindTextOrNull(updateStmt, 29, proxy.extra);
        bindTextOrNull(updateStmt, 30, proxy.muxenabled);
        bindTextOrNull(updateStmt, 31, proxy.cert);
        bindTextOrNull(updateStmt, 32, proxy.certsha);
        bindTextOrNull(updateStmt, 33, proxy.echconfiglist);
        bindTextOrNull(updateStmt, 34, proxy.echforcequery);
        bindTextOrNull(updateStmt, 35, proxy.region);
        sqlite3_bind_text(updateStmt, 36, proxy.indexid.c_str(), -1, SQLITE_TRANSIENT);
        
        bool result = (sqlite3_step(updateStmt) == SQLITE_DONE);
        if (!result) {
            Logger::write("UPDATE step failed for " + proxy.indexid + ": " + std::string(sqlite3_errmsg(dstDb)), LogLevel::ERR);
        }
        sqlite3_finalize(updateStmt);
        
        // Update ProfileExItem
        bool exResult = migrateProfileExItem(srcDb, dstDb, proxy.indexid);
        if (!exResult) {
            return false;
        }
        
        return result;
    } else {
        // INSERT new proxy
        std::string insertSql = "INSERT INTO ProfileItem (IndexId, ConfigType, ConfigVersion, Address, Port, Ports, Id, AlterId, Security, Network, Remarks, HeaderType, RequestHost, Path, StreamSecurity, AllowInsecure, SubId, IsSub, Flow, Sni, Alpn, CoreType, PreSocksPort, Fingerprint, DisplayLog, PublicKey, ShortId, SpiderX, Mldsa65Verify, Extra, MuxEnabled, Cert, CertSha, EchConfigList, EchForceQuery, Region) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)";
        
        sqlite3_stmt* insertStmt = nullptr;
        if (sqlite3_prepare_v2(dstDb, insertSql.c_str(), -1, &insertStmt, nullptr) != SQLITE_OK) {
            Logger::write("ERROR: INSERT prepare failed for proxy " + proxy.indexid + ": " + std::string(sqlite3_errmsg(dstDb)), LogLevel::ERR);
            return false;
        }
        
        // 必须字段：IndexId, ConfigType, Address, Port, Id
        sqlite3_bind_text(insertStmt, 1, proxy.indexid.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(insertStmt, 2, proxy.configtype.c_str(), -1, SQLITE_TRANSIENT);
        bindTextOrNull(insertStmt, 3, proxy.configversion);
        sqlite3_bind_text(insertStmt, 4, proxy.address.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(insertStmt, 5, proxy.port.c_str(), -1, SQLITE_TRANSIENT);
        bindTextOrNull(insertStmt, 6, proxy.ports);
        sqlite3_bind_text(insertStmt, 7, proxy.id.c_str(), -1, SQLITE_TRANSIENT);
        bindTextOrNull(insertStmt, 8, proxy.alterid);
        bindTextOrNull(insertStmt, 9, proxy.security);
        bindTextOrNull(insertStmt, 10, proxy.network);
        bindTextOrNull(insertStmt, 11, proxy.remarks);
        bindTextOrNull(insertStmt, 12, proxy.headertype);
        bindTextOrNull(insertStmt, 13, proxy.requesthost);
        bindTextOrNull(insertStmt, 14, proxy.path);
        bindTextOrNull(insertStmt, 15, proxy.streamsecurity);
        bindTextOrNull(insertStmt, 16, proxy.allowinsecure);
        bindTextOrNull(insertStmt, 17, proxy.subid);
        bindTextOrNull(insertStmt, 18, proxy.issub);
        bindTextOrNull(insertStmt, 19, proxy.flow);
        bindTextOrNull(insertStmt, 20, proxy.sni);
        bindTextOrNull(insertStmt, 21, proxy.alpn);
        bindTextOrNull(insertStmt, 22, proxy.coretype);
        bindTextOrNull(insertStmt, 23, proxy.presocksport);
        bindTextOrNull(insertStmt, 24, proxy.fingerprint);
        bindTextOrNull(insertStmt, 25, proxy.displaylog);
        bindTextOrNull(insertStmt, 26, proxy.publickey);
        bindTextOrNull(insertStmt, 27, proxy.shortid);
        bindTextOrNull(insertStmt, 28, proxy.spiderx);
        bindTextOrNull(insertStmt, 29, proxy.mldsa65verify);
        bindTextOrNull(insertStmt, 30, proxy.extra);
        bindTextOrNull(insertStmt, 31, proxy.muxenabled);
        bindTextOrNull(insertStmt, 32, proxy.cert);
        bindTextOrNull(insertStmt, 33, proxy.certsha);
        bindTextOrNull(insertStmt, 34, proxy.echconfiglist);
        bindTextOrNull(insertStmt, 35, proxy.echforcequery);
        bindTextOrNull(insertStmt, 36, proxy.region);
        
        bool result = (sqlite3_step(insertStmt) == SQLITE_DONE);
        sqlite3_finalize(insertStmt);
        
        // Insert ProfileExItem
        bool exResult = migrateProfileExItem(srcDb, dstDb, proxy.indexid);
        if (!exResult) {
            Logger::write("ERROR: migrateProfileExItem failed for proxy " + proxy.indexid, LogLevel::ERR);
            return false;
        }
        
        return result;
    }
}

bool SubitemUpdaterV2::migrateProfileExItem(sqlite3* srcDb, sqlite3* dstDb,
                                                 const std::string& indexid) {
    // Get ProfileExItem from source
    std::string srcSql = "SELECT * FROM ProfileExItem WHERE IndexId = ?";
    sqlite3_stmt* srcStmt = nullptr;
    db::models::ProfileExItem exItem;
    bool found = false;
    
    if (sqlite3_prepare_v2(srcDb, srcSql.c_str(), -1, &srcStmt, nullptr) != SQLITE_OK) {
        Logger::write("migrateProfileExItem: Prepare source select failed for " + indexid + ": " + std::string(sqlite3_errmsg(srcDb)), LogLevel::ERR);
        return false;
    }
    sqlite3_bind_text(srcStmt, 1, indexid.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(srcStmt) == SQLITE_ROW) {
        exItem = db::models::ProfileExItem::fromStmt(srcStmt);
        found = true;
    }
    sqlite3_finalize(srcStmt);
    
    if (!found) {
        return true; // No extension item to migrate
    }
    
    // Check if exists in target
    std::string checkSql = "SELECT COUNT(*) FROM ProfileExItem WHERE IndexId = ?";
    sqlite3_stmt* checkStmt = nullptr;
    bool exists = false;
    
    if (sqlite3_prepare_v2(dstDb, checkSql.c_str(), -1, &checkStmt, nullptr) != SQLITE_OK) {
        Logger::write("migrateProfileExItem: Prepare target check failed for " + indexid + ": " + std::string(sqlite3_errmsg(dstDb)), LogLevel::ERR);
        return false;
    }
    sqlite3_bind_text(checkStmt, 1, indexid.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(checkStmt) == SQLITE_ROW) {
        exists = sqlite3_column_int(checkStmt, 0) > 0;
    }
    sqlite3_finalize(checkStmt);
    
    if (exists) {
        // UPDATE
        std::string updateSql = "UPDATE ProfileExItem SET Delay = ?, Speed = ?, Sort = ?, Message = ?, consecutive_failures = ?, start_count = ?, total_runtime_ms = ?, crash_count = ? WHERE IndexId = ?";
        sqlite3_stmt* updateStmt = nullptr;
        if (sqlite3_prepare_v2(dstDb, updateSql.c_str(), -1, &updateStmt, nullptr) != SQLITE_OK) {
            Logger::write("migrateProfileExItem: Prepare UPDATE failed for " + indexid + ": " + std::string(sqlite3_errmsg(dstDb)), LogLevel::ERR);
            return false;
        }
        bindTextOrNull(updateStmt, 1, exItem.delay);
        bindTextOrNull(updateStmt, 2, exItem.speed);
        bindTextOrNull(updateStmt, 3, exItem.sort);
        bindTextOrNull(updateStmt, 4, exItem.message);
        sqlite3_bind_int(updateStmt, 5, exItem.consecutive_failures);
        sqlite3_bind_int(updateStmt, 6, exItem.start_count);
        sqlite3_bind_int64(updateStmt, 7, exItem.total_runtime_ms);
        sqlite3_bind_int(updateStmt, 8, exItem.crash_count);
        sqlite3_bind_text(updateStmt, 9, indexid.c_str(), -1, SQLITE_TRANSIENT);
        bool result = (sqlite3_step(updateStmt) == SQLITE_DONE);
        sqlite3_finalize(updateStmt);
        if (!result) {
            Logger::write("migrateProfileExItem: UPDATE step failed for " + indexid + ": " + std::string(sqlite3_errmsg(dstDb)), LogLevel::ERR);
            return false;
        }
    } else {
        // INSERT
        std::string insertSql = "INSERT INTO ProfileExItem (IndexId, Delay, Speed, Sort, Message, consecutive_failures, start_count, total_runtime_ms, crash_count) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)";
        sqlite3_stmt* insertStmt = nullptr;
        if (sqlite3_prepare_v2(dstDb, insertSql.c_str(), -1, &insertStmt, nullptr) != SQLITE_OK) {
            Logger::write("migrateProfileExItem: Prepare INSERT failed for " + indexid + ": " + std::string(sqlite3_errmsg(dstDb)), LogLevel::ERR);
            return false;
        }
        sqlite3_bind_text(insertStmt, 1, indexid.c_str(), -1, SQLITE_TRANSIENT);
        bindTextOrNull(insertStmt, 2, exItem.delay);
        bindTextOrNull(insertStmt, 3, exItem.speed);
        bindTextOrNull(insertStmt, 4, exItem.sort);
        bindTextOrNull(insertStmt, 5, exItem.message);
        sqlite3_bind_int(insertStmt, 6, exItem.consecutive_failures);
        sqlite3_bind_int(insertStmt, 7, exItem.start_count);
        sqlite3_bind_int64(insertStmt, 8, exItem.total_runtime_ms);
        sqlite3_bind_int(insertStmt, 9, exItem.crash_count);
        bool result = (sqlite3_step(insertStmt) == SQLITE_DONE);
        sqlite3_finalize(insertStmt);
        if (!result) {
            Logger::write("migrateProfileExItem: INSERT step failed for " + indexid + ": " + std::string(sqlite3_errmsg(dstDb)), LogLevel::ERR);
            return false;
        }
    }
    return true;
}

bool SubitemUpdaterV2::syncDatabases(const std::string& sourceDbPath,
                                         const std::string& targetDbPath,
                                         task::TaskStats* stats) {
    sqlite3* srcDb = nullptr;
    sqlite3* dstDb = nullptr;
    
    // 0. Check if source and target are the same database
    Logger::write("========================================", LogLevel::INFO);
    Logger::write("INFO: Proxy Database Sync", LogLevel::INFO);
    Logger::write("========================================", LogLevel::INFO);
    Logger::write("INFO: Source: " + sourceDbPath, LogLevel::INFO);
    Logger::write("INFO: Target: " + targetDbPath, LogLevel::INFO);
    Logger::write("========================================", LogLevel::INFO);
    if (sourceDbPath == targetDbPath) {
        Logger::write("ERROR: Error: Source and target databases are the same: " + sourceDbPath, LogLevel::ERR);
        Logger::write("ERROR: Please specify different databases for sync.", LogLevel::ERR);
        return false;
    }
    
    // 1. Open source database
    if (sqlite3_open_v2(sourceDbPath.c_str(), &srcDb, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK) {
        Logger::write("Failed to open source database: " + std::string(sqlite3_errmsg(srcDb)) + " Path: " + sourceDbPath, LogLevel::ERR);
        return false;
    }
    service::DatabaseConnectionService::applyPragmas(srcDb);
    Logger::write("Source database opened", LogLevel::DEBUG);
    
    // 2. Open target database
    if (sqlite3_open_v2(targetDbPath.c_str(), &dstDb, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK) {
        Logger::write("Failed to open target database: " + std::string(sqlite3_errmsg(dstDb)) + " Path: " + targetDbPath, LogLevel::ERR);
        sqlite3_close(srcDb);
        return false;
    }
    service::DatabaseConnectionService::applyPragmas(dstDb);
    Logger::write("Target database opened", LogLevel::DEBUG);
    
    // 3. Query valid proxies from source (delay > 0)
    std::string sql = R"(
        SELECT p.* FROM ProfileItem p
        LEFT JOIN ProfileExItem pe ON p.IndexId = pe.IndexId
        WHERE CAST(COALESCE(pe.Delay, 0) AS INTEGER) > 0
        ORDER BY CAST(pe.Delay AS INTEGER) ASC
    )";
    
    std::vector<db::models::Profileitem> profiles = db::models::ProfileitemDAO(srcDb).getAll(sql);
    Logger::write("Found " + std::to_string(profiles.size()) + " valid proxies to migrate", LogLevel::INFO);
    
    int successCount = 0;
    int failCount = 0;
    
    // Begin transaction on dstDb for atomic proxy migration
    char* errMsg = nullptr;
    if (sqlite3_exec(dstDb, "BEGIN TRANSACTION;", nullptr, nullptr, &errMsg) != SQLITE_OK) {
        Logger::write("syncDatabases: BEGIN TRANSACTION failed: " + std::string(errMsg ? errMsg : "unknown"), LogLevel::ERR);
        sqlite3_free(errMsg);
        sqlite3_close(srcDb);
        sqlite3_close(dstDb);
        return false;
    }
    
    // 4. Migrate each proxy
    for (const db::models::Profileitem& profile : profiles) {
        // Skip proxies whose Subid is in dedup_subids when sync_skip_subids is enabled
        if (config_.sync.sync_skip_subids && !profile.subid.empty()) {
            bool skip = false;
            for (const std::string& sid : config_.dedup_subids) {
                if (profile.subid == sid) {
                    skip = true;
                    break;
                }
            }
            if (skip) {
                Logger::write("Skipping proxy (protected subid): " + profile.indexid + " (" + profile.remarks + ")", LogLevel::DEBUG);
                continue;
            }
        }
        
        // Migrate subscription first
        if (!profile.subid.empty()) {
            if (!migrateSubscription(srcDb, dstDb, profile.subid)) {
                Logger::write("Warning: Failed to migrate subscription " + profile.subid, LogLevel::WARN);
            }
        }
        
        // Migrate proxy
        if (migrateProxy(srcDb, dstDb, profile)) {
            successCount++;
        } else {
            Logger::write("Failed to migrate proxy " + profile.indexid, LogLevel::ERR);
            failCount++;
        }
    }
    
    // 5. Output statistics
    Logger::write("Migration Result — Total: " + std::to_string(profiles.size()) + ", Succeeded: " + std::to_string(successCount) + ", Failed: " + std::to_string(failCount), LogLevel::REPORT);

    // Report stats at the existing Migration Result (task-report-hover Task 4).
    // skipped is derived so success+failed+skipped==total holds by construction.
    if (stats) {
        stats->total = static_cast<int>(profiles.size());
        stats->success = successCount;
        stats->failed = failCount;
        stats->skipped = stats->total - stats->success - stats->failed;
    }

    // Commit the transaction
    if (sqlite3_exec(dstDb, "COMMIT;", nullptr, nullptr, &errMsg) != SQLITE_OK) {
        Logger::write("syncDatabases: COMMIT failed, attempting ROLLBACK: " + std::string(errMsg ? errMsg : "unknown"), LogLevel::ERR);
        sqlite3_free(errMsg);
        sqlite3_exec(dstDb, "ROLLBACK;", nullptr, nullptr, nullptr);
        sqlite3_close(srcDb);
        sqlite3_close(dstDb);
        return false;
    }

    if (failCount > 0) {
        Logger::write("Sync failed: " + std::to_string(failCount) + " proxy(es) failed to migrate", LogLevel::ERR);
    }

    sqlite3_close(srcDb);
    sqlite3_close(dstDb);

    return failCount == 0;
}

bool SubitemUpdaterV2::deduplicate(task::TaskStats* stats) {
    Deduplicator dedup(db_, config_);
    return dedup.deduplicate(stats);
}

// Import subitems from file
bool SubitemUpdaterV2::importSubitemsFromFile(const std::string& filePath, 
                                               const std::string& baseDir) {
    (void)baseDir; // Kept for API compatibility
    Importer importer(db_, config_);
    return importer.importFromFile(filePath);
}

// Import single URL directly
bool SubitemUpdaterV2::importSingleUrl(const std::string& url) {
    Importer importer(db_, config_);
    return importer.importSingleUrl(url);
}

} // namespace update
