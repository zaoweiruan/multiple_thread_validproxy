#ifndef PROXY_MOVE_SERVICE_H
#define PROXY_MOVE_SERVICE_H

#include <string>
#include <vector>

#include "Profileitem.h"

namespace proxy_move {

// Executes the proxy move transaction on an independent SQLite write connection:
// - empty dbPath returns {false, true, 0} (maps to DbError, not InvalidTarget)
// - sqlite3_open_v2(dbPath, SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX)
//   failure returns {false, true, 0}
// - sqlite3_busy_timeout(5000) and PRAGMA synchronous=NORMAL;
// - db::models::ProfileitemDAO(writerDb).updateSubIdByIndexIds(uniqueIds, targetSubId)
// - RAII closes writerDb
// - does not call DatabaseConnectionService::open() to avoid extra write locks
db::models::UpdateSubIdResult executeMove(const std::string& dbPath,
                                          const std::vector<std::string>& uniqueIds,
                                          const std::string& targetSubId);

} // namespace proxy_move

#endif // PROXY_MOVE_SERVICE_H
