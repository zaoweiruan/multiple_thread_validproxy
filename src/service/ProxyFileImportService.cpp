#include "service/ProxyFileImportService.h"

#include "Subitem.h"
#include "SubitemUpdaterV2.h"
#include "Logger.h"
#include "update/SubscriptionParser.h"

#include <cstddef>
#include <fstream>
#include <string>
#include <vector>

namespace service {

namespace {

constexpr std::size_t kMaxImportFileBytes = 16u * 1024u * 1024u;
constexpr std::size_t kReadChunkBytes = 64u * 1024u;

int clampNonNegative(long long value) {
    return value < 0 ? 0 : static_cast<int>(value);
}

} // namespace

ProxyFileImportService::ProxyFileImportService(sqlite3* db,
                                               const config::AppConfig& config,
                                               int maxLines,
                                               int maxProfiles)
    : db_(db), config_(config), maxLines_(maxLines), maxProfiles_(maxProfiles) {
}

ProxyFileImportResult ProxyFileImportService::importFile(
    const std::filesystem::path& filePath,
    const std::string& subId,
    const std::atomic<bool>* cancelFlag) {
    ProxyFileImportResult result;

    db::models::SubitemDAO subDao(db_);
    std::vector<db::models::Subitem> subs = subDao.getAll();
    bool subFound = false;
    for (const db::models::Subitem& sub : subs) {
        if (sub.id == subId) {
            subFound = true;
            break;
        }
    }
    if (!subFound) {
        result.error = "sub-missing";
        return result;
    }

    if (cancelFlag != nullptr && cancelFlag->load()) {
        result.status = ProxyFileImportResult::Status::Cancelled;
        return result;
    }

    std::ifstream in(filePath, std::ios::binary);
    if (!in.is_open()) {
        result.error = "open-failed";
        return result;
    }

    std::string content;
    std::vector<char> buffer(kReadChunkBytes);
    while (in.good()) {
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = in.gcount();
        if (got <= 0) break;
        if (content.size() + static_cast<std::size_t>(got) > kMaxImportFileBytes) {
            result.error = "too-large";
            return result;
        }
        content.append(buffer.data(), static_cast<std::size_t>(got));
    }
    if (in.bad()) {
        result.error = "open-failed";
        return result;
    }

    // UTF-8 BOM.
    if (content.size() >= 3 &&
        static_cast<unsigned char>(content[0]) == 0xEF &&
        static_cast<unsigned char>(content[1]) == 0xBB &&
        static_cast<unsigned char>(content[2]) == 0xBF) {
        content.erase(0, 3);
    }

    // Normalise CRLF / lone CR so the parser's line accounting is predictable.
    std::string normalized;
    normalized.reserve(content.size());
    for (std::size_t i = 0; i < content.size(); ++i) {
        const char c = content[i];
        if (c == '\r') {
            normalized.push_back('\n');
            if (i + 1 < content.size() && content[i + 1] == '\n') ++i;
        } else {
            normalized.push_back(c);
        }
    }
    content.swap(normalized);

    std::size_t lineCount = 0;
    for (const char c : content) {
        if (c == '\n') ++lineCount;
    }
    if (!content.empty() && content.back() != '\n') ++lineCount;

    const bool plainText = content.find("://") != std::string::npos;
    if (plainText && maxLines_ > 0 &&
        lineCount > static_cast<std::size_t>(maxLines_)) {
        result.error = "too-many-nodes";
        return result;
    }

    if (cancelFlag != nullptr && cancelFlag->load()) {
        result.status = ProxyFileImportResult::Status::Cancelled;
        return result;
    }

    update::SubscriptionParser parser;
    update::ParseStats parseStats;
    std::vector<db::models::Profileitem> profiles =
        parser.parse(content, subId, parseStats);
    if (profiles.empty()) {
        result.error = "no-proxies";
        return result;
    }
    if (maxProfiles_ > 0 &&
        profiles.size() > static_cast<std::size_t>(maxProfiles_)) {
        result.error = "too-many-nodes";
        return result;
    }

    if (cancelFlag != nullptr && cancelFlag->load()) {
        result.status = ProxyFileImportResult::Status::Cancelled;
        return result;
    }

    for (db::models::Profileitem& profile : profiles) {
        profile.subid = subId;
    }

    update::SubitemUpdaterV2 updater(db_, config_.proxy.xray_executable, config_,
                                     nullptr, "");
    update::ProfileWriteStats writeStats;
    const bool ok =
        updater.updateProfileItems(subId, profiles, &writeStats, cancelFlag);
    if (writeStats.cancelled) {
        result.status = ProxyFileImportResult::Status::Cancelled;
        return result;
    }
    if (!ok) {
        result.error = "write-failed";
        return result;
    }

    const long long unparsedLong =
        static_cast<long long>(parseStats.vmessFailParse) +
        static_cast<long long>(parseStats.vmessSkipEmpty) +
        static_cast<long long>(parseStats.unrecognizedLines) +
        static_cast<long long>(parseStats.droppedMalformedLine);
    const int unparsed = clampNonNegative(unparsedLong);
    const int parsed = static_cast<int>(profiles.size());

    result.total = parsed + unparsed;
    result.success = writeStats.inserted;
    result.skipped = writeStats.duplicates;
    result.skippedOtherSub = writeStats.duplicatesOtherSub;
    result.invalid = writeStats.invalid;
    result.invalidSamples = writeStats.invalidSamples;
    result.failedOnly = unparsed + writeStats.failed;
    result.failed = unparsed + writeStats.invalid + writeStats.failed;

    const int reconciledFailed = result.total - result.success - result.skipped;
    if (result.total != result.success + result.skipped + result.failed) {
        Logger::write("WARN: import statistics did not close (total=" +
                          std::to_string(result.total) + " success=" +
                          std::to_string(result.success) + " skipped=" +
                          std::to_string(result.skipped) + " failed=" +
                          std::to_string(result.failed) + "); using " +
                          std::to_string(reconciledFailed),
                      LogLevel::WARN);
        result.failed = reconciledFailed > 0 ? reconciledFailed : 0;
    }

    result.status = ProxyFileImportResult::Status::Ok;
    result.committed = true;
    return result;
}

} // namespace service
