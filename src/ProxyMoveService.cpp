#include "ProxyMoveService.h"

#include <sqlite3.h>

namespace proxy_move {

namespace {

// RAII wrapper that always closes the independent writer connection.
class WriterDbGuard {
public:
    explicit WriterDbGuard(sqlite3* db) : db_(db) {}
    ~WriterDbGuard() {
        if (db_ != nullptr) {
            sqlite3_close(db_);
        }
    }
    WriterDbGuard(const WriterDbGuard&) = delete;
    WriterDbGuard& operator=(const WriterDbGuard&) = delete;

private:
    sqlite3* db_;
};

} // namespace

db::models::UpdateSubIdResult executeMove(const std::string& dbPath,
                                          const std::vector<std::string>& uniqueIds,
                                          const std::string& targetSubId) {
    db::models::UpdateSubIdResult openFailure;
    openFailure.ok = false;
    openFailure.targetExists = true;
    openFailure.updatedCount = 0;

    if (dbPath.empty()) {
        return openFailure;
    }

    sqlite3* writerDb = nullptr;
    const int openRc = sqlite3_open_v2(
        dbPath.c_str(), &writerDb,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX, nullptr);
    if (openRc != SQLITE_OK) {
        if (writerDb != nullptr) {
            sqlite3_close(writerDb);
        }
        return openFailure;
    }

    WriterDbGuard writerGuard(writerDb);
    sqlite3_busy_timeout(writerDb, 5000);
    sqlite3_exec(writerDb, "PRAGMA synchronous=NORMAL;", nullptr, nullptr, nullptr);

    db::models::ProfileitemDAO dao(writerDb);
    return dao.updateSubIdByIndexIds(uniqueIds, targetSubId);
}

} // namespace proxy_move
