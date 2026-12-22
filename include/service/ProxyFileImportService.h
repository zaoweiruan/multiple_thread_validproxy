#ifndef SERVICE_PROXY_FILE_IMPORT_SERVICE_H
#define SERVICE_PROXY_FILE_IMPORT_SERVICE_H

#include <atomic>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include <sqlite3.h>

#include "ConfigReader.h"
#include "task/TaskType.h"

namespace service {

// Outcome of a local proxy-file import. All counters are already reconciled:
// total == success + skipped + failed (failed includes invalid nodes).
struct ProxyFileImportResult {
    enum class Status { Ok, Cancelled, Failed };

    Status status = Status::Failed;
    int total = 0;
    int success = 0;
    int skipped = 0;          // includes skippedOtherSub
    int skippedOtherSub = 0;  // duplicates that already belonged to another sub
    int invalid = 0;
    int failed = 0;           // unparsed + invalid + insert failures
    int failedOnly = 0;       // unparsed + insert failures (summary "failed")
    bool committed = false;
    std::vector<std::string> invalidSamples; // up to 10 "address:port"
    // Up to 200 failed entries for the task report: parser failures + invalid
    // proxies + insert failures, each with line number and failure hint.
    std::vector<task::TaskFailure> failedProxies;
    std::string error;        // open-failed / too-large / too-many-nodes /
                              // no-proxies / sub-missing / write-failed

    bool ok() const { return status == Status::Ok; }
};

class ProxyFileImportService {
public:
    ProxyFileImportService(sqlite3* db, const config::AppConfig& config,
                           int maxLines = 100000, int maxProfiles = 100000);

    // Reads `filePath` on the calling (worker) thread, parses share links and
    // writes them into `subId`. Never touches wxWidgets.
    ProxyFileImportResult importFile(const std::filesystem::path& filePath,
                                     const std::string& subId,
                                     const std::atomic<bool>* cancelFlag = nullptr);

private:
    sqlite3* db_;
    config::AppConfig config_;
    int maxLines_;
    int maxProfiles_;
};

} // namespace service

#endif // SERVICE_PROXY_FILE_IMPORT_SERVICE_H
