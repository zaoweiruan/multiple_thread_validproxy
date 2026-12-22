#include "task/TaskReportService.h"
#include "task/TaskFormat.h"

#include <chrono>
#include <fstream>
#include <sstream>

namespace {

// Status label for the metadata header (TaskType.h exports taskTypeToString but
// no status equivalent; kept file-local, matching the UI's local helper).
const char* taskStatusToString(task::TaskStatus s) {
    switch (s) {
    case task::TaskStatus::PENDING:   return "PENDING";
    case task::TaskStatus::QUEUED:    return "QUEUED";
    case task::TaskStatus::RUNNING:   return "RUNNING";
    case task::TaskStatus::COMPLETED: return "COMPLETED";
    case task::TaskStatus::FAILED:    return "FAILED";
    case task::TaskStatus::CANCELLED: return "CANCELLED";
    case task::TaskStatus::REJECTED:  return "REJECTED";
    case task::TaskStatus::SKIPPED:   return "SKIPPED";
    }
    return "UNKNOWN";
}

} // namespace

namespace task {

TaskReportService::TaskReportService(std::string logDir)
    : logDir_(std::move(logDir)) {
}

std::string TaskReportService::formatReport(const task::TaskHandle& handle,
                                            const task::TaskStats& stats,
                                            const std::string& updateMethods,
                                            const std::string& targetName) const {
    std::ostringstream out;

    // A single clock snapshot so all three time fields share one reference
    // instant (the wall clock is derived from the steady stamps relative to
    // now; capturing now() per field could straddle a second boundary).
    const std::chrono::steady_clock::time_point steadyNow =
        std::chrono::steady_clock::now();
    const std::chrono::system_clock::time_point wallNow =
        std::chrono::system_clock::now();

    // ── metadata header: horizontal layout, present fields only (spec R3) ──
    // 2026-11-26 layout: related fields share one line to keep the hover popup
    // short (taskId / type+targetId / status+durationMinutes / all timestamps).
    out << "taskId: " << handle.taskId << "\n";
    // 2026-12-01: subtask reports are keyed by a run-unique reportKey; print it
    // only when it differs from the display id (legacy tasks stay v3-identical).
    if (!handle.reportKey.empty() && handle.reportKey != handle.taskId) {
        out << "reportKey: " << handle.reportKey << "\n";
    }

    out << "type: " << taskTypeToString(handle.type);
    // Subscription-scoped tasks show the subscription name; fall back to the
    // stable id when the subscription was deleted or the name is unknown.
    if (!targetName.empty()) {
        out << " target: " << targetName;
    } else if (!handle.targetId.empty()) {
        out << " targetId: " << handle.targetId;
    }
    out << "\n";

    // durationMinutes: floor minutes between the two steady stamps; -1 (either
    // stamp invalid) → the field is omitted.
    const long long durationMinutes =
        task::durationMinutesBetween(handle.startedAt, handle.completedAt);
    out << "status: " << taskStatusToString(handle.status);
    if (durationMinutes >= 0) out << " durationMinutes: " << durationMinutes;
    out << "\n";

    // Format v2: steady stamps rendered as local wall-clock; invalid/empty
    // stamps produce the empty string → the field is omitted from the line.
    const std::string createdAt =
        task::wallClockDateTime(handle.createdAt, steadyNow, wallNow);
    const std::string startedAt =
        task::wallClockDateTime(handle.startedAt, steadyNow, wallNow);
    const std::string completedAt =
        task::wallClockDateTime(handle.completedAt, steadyNow, wallNow);
    bool wroteTime = false;
    if (!createdAt.empty()) { out << "createdAt: " << createdAt; wroteTime = true; }
    if (!startedAt.empty()) {
        if (wroteTime) out << ' ';
        out << "startedAt: " << startedAt;
        wroteTime = true;
    }
    if (!completedAt.empty()) {
        if (wroteTime) out << ' ';
        out << "completedAt: " << completedAt;
        wroteTime = true;
    }
    if (wroteTime) out << "\n";

    if (!handle.error.empty()) out << "error: " << handle.error << "\n";
    if (handle.progressTotal != 0 || handle.progressCurrent != 0) {
        out << "progressCurrent: " << handle.progressCurrent
            << " progressTotal: " << handle.progressTotal << "\n";
    }
    if (!handle.parentTaskId.empty()) out << "parentTaskId: " << handle.parentTaskId << "\n";
    // Format v2: updateMethods emitted only when non-empty, after parentTaskId
    // and before the statistics section.
    if (!updateMethods.empty()) out << "updateMethods: " << updateMethods << "\n";

    // ── statistics section (structured, spec R3 / D6) ──
    // 2026-11-26: one pipe-separated line instead of four.
    out << "---- statistics ----\n";
    out << "total: " << stats.total << " | success: " << stats.success
        << " | failed: " << stats.failed << " | skipped: " << stats.skipped << "\n";
    // Optional breakdown for local-file imports: skipped rows that already
    // belonged to a different subscription. Emitted only when non-zero so the
    // historical report format is unchanged for every existing task type.
    if (stats.skippedOtherSub > 0) {
        out << "skipped (other subscription): " << stats.skippedOtherSub << "\n";
    }
    // Subscription updates also report the proxy-level totals (2026-12-07):
    // how many share links were parsed and how many new ProfileItem rows were
    // inserted. Emitted for update tasks even when both are zero; other task
    // types only when a container aggregated non-zero child counters.
    const bool updateTask = handle.type == task::TaskType::UPDATE_SUBSCRIPTION ||
                            handle.type == task::TaskType::UPDATE_ALL;
    if (updateTask || stats.profilesParsed > 0 || stats.profilesInserted > 0) {
        out << "parsedProxies: " << stats.profilesParsed
            << " | insertedProxies: " << stats.profilesInserted << "\n";
    }

    // ── failed identities: subscriptions (update) / proxies (file import) ──
    const bool importTask = handle.type == task::TaskType::IMPORT_PROXY_FILE;
    if (!stats.failures.empty() || (importTask && stats.failed > 0)) {
        out << (importTask ? "---- failed proxies ----\n"
                           : "---- failed subscriptions ----\n");
        for (const task::TaskFailure& f : stats.failures) {
            if (importTask) {
                if (f.line > 0) out << "line " << f.line << ": ";
                if (!f.name.empty()) out << f.name;
                if (!f.id.empty()) out << " id: " << f.id;
                if (!f.reason.empty()) out << " — " << f.reason;
                out << "\n";
            } else if (!f.name.empty()) {
                out << f.name << " (" << f.id << ")\n";
            } else {
                out << f.id << "\n";
            }
        }
        if (importTask && stats.failed > static_cast<int>(stats.failures.size())) {
            out << "(showing " << stats.failures.size() << " of " << stats.failed
                << " failed)\n";
        }
    }

    return out.str();
}

std::string TaskReportService::publish(const task::TaskHandle& handle,
                                       const task::TaskStats& stats,
                                       const std::string& updateMethods,
                                       const std::string& targetName) {
    const std::string key = handle.reportKey.empty() ? handle.taskId : handle.reportKey;
    const std::string content = formatReport(handle, stats, updateMethods, targetName);
    const std::string filePath = logDir_ + "/report_" + key + ".txt";

    // Format + write OUTSIDE the lock: publish now runs on the queue worker
    // between auto-task steps, and the UI thread must not block on disk I/O.
    {
        std::ofstream file(filePath, std::ios::out | std::ios::trunc | std::ios::binary);
        if (!file.is_open()) {
            Logger::write("TaskReportService: failed to open report file for task " +
                          key + " at " + filePath, LogLevel::WARN);
            return "";
        }
        file << content;
        file.flush();
        if (!file.good()) {
            Logger::write("TaskReportService: failed to write report file for task " +
                          key + " at " + filePath, LogLevel::WARN);
            return "";
        }
    }

    task::TaskReportInfo info;
    info.taskId = handle.taskId;
    info.filePath = filePath;
    info.content = content;
    std::lock_guard<std::mutex> lock(mutex_);
    index_[key] = info;   // only after the disk write succeeded
    return filePath;
}

bool TaskReportService::findLocked(const std::string& key, task::TaskReportInfo& out) const {
    std::unordered_map<std::string, task::TaskReportInfo>::const_iterator it = index_.find(key);
    if (it == index_.end()) {
        return false; // no empty entry inserted; `out` untouched
    }
    out = it->second; // copy under the lock — no pointer escapes
    return true;
}

bool TaskReportService::find(const std::string& key, task::TaskReportInfo& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return findLocked(key, out);
}

namespace {

// Append `text` as a block whose trailing newlines collapse to exactly one.
void appendBlock(std::ostringstream& out, const std::string& text) {
    std::size_t end = text.size();
    while (end > 0 && (text[end - 1] == '\n' || text[end - 1] == '\r')) --end;
    out.write(text.data(), static_cast<std::streamsize>(end));
    out << "\n";
}

} // namespace

bool TaskReportService::composeLocked(const std::string& parentKey,
                                      const std::string& parentLabel,
                                      const std::vector<task::ReportSectionRef>& sections,
                                      task::TaskReportInfo& out) const {
    std::ostringstream body;
    bool any = false;
    task::TaskReportInfo parent;
    const bool hasParent = !parentKey.empty() && findLocked(parentKey, parent);
    if (hasParent) {
        if (!parentLabel.empty()) body << parentLabel << "\n";
        appendBlock(body, parent.content);
        any = true;
    }

    for (std::size_t i = 0; i < sections.size(); ++i) {
        const task::ReportSectionRef& section = sections[i];
        task::TaskReportInfo info;
        const bool hasSection = !section.reportKey.empty() && findLocked(section.reportKey, info);
        if (any) body << "\n";   // exactly one blank line between blocks
        body << "---- " << section.label << " ----\n";
        if (hasSection) {
            appendBlock(body, info.content);
        } else {
            body << "(no report)\n";
        }
        any = true;
    }

    if (!any) return false;   // nothing to show: leave `out` untouched

    task::TaskReportInfo composed;
    composed.taskId = parentKey;
    composed.filePath = hasParent ? parent.filePath : std::string();
    composed.content = body.str();
    out = composed;
    return true;
}

bool TaskReportService::compose(const std::string& parentKey,
                                const std::string& parentLabel,
                                const std::vector<task::ReportSectionRef>& sections,
                                task::TaskReportInfo& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return composeLocked(parentKey, parentLabel, sections, out);
}

} // namespace task
