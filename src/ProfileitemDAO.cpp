#include "Profileitem.h"
#include "i18n/I18n.h"
#include "Logger.h"
#include <sqlite3.h>
#include <string>
#include <vector>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <optional>

namespace db {
namespace models {

std::vector<Profileitem> ProfileitemDAO::getAll(const std::string& sql) {
    std::vector<Profileitem> result;

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
      Logger::write(i18n::u8(i18n::StrId::Db_SqlError) + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
      return result;
    }

    while (sqlite3_step(stmt) == SQLITE_ROW) {
      Profileitem item = Profileitem::fromStmt(stmt);
      result.push_back(std::move(item));
    }

    sqlite3_finalize(stmt);
    return result;
  }

std::vector<Profileitem> ProfileitemDAO::getAllLite() {
    // 7 columns only: the proxy list renders type/address/port/remarks/region
    // and routes every action by IndexId (details fetch the full row).
    const char* sql =
        "SELECT IndexId, Subid, ConfigType, Address, Port, Remarks, Region "
        "FROM ProfileItem;";
    std::vector<Profileitem> result;

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
      Logger::write("[StartupPerf] getAllLite prepare failed; falling back to "
                    "full ProfileItem read: " +
                    std::string(sqlite3_errmsg(db_)),
                    LogLevel::WARN);
      return getAll();
    }

    while (sqlite3_step(stmt) == SQLITE_ROW) {
      result.push_back(Profileitem::fromLiteStmt(stmt));
    }

    sqlite3_finalize(stmt);
    return result;
  }

std::unordered_map<std::string, int> ProfileitemDAO::countBySubId() {
    std::unordered_map<std::string, int> result;
    const char* sql = "SELECT SubId, COUNT(*) FROM ProfileItem GROUP BY SubId;";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
      Logger::write(i18n::u8(i18n::StrId::Db_SqlError) + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
      return result;
    }

    while (sqlite3_step(stmt) == SQLITE_ROW) {
      const char* subId = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
      int count = sqlite3_column_int(stmt, 1);
      if (subId) {
        result[subId] = count;
      }
    }
    sqlite3_finalize(stmt);
    return result;
  }

std::unordered_map<std::string, int> ProfileitemDAO::countValidBySubId() {
    std::unordered_map<std::string, int> result;
    const char* sql = "SELECT p.SubId, COUNT(DISTINCT p.IndexId) "
                      "FROM ProfileItem p "
                      "INNER JOIN ProfileExItem e ON p.IndexId = e.IndexId "
                      "WHERE CAST(e.delay AS INTEGER) > 0 "
                      "GROUP BY p.SubId;";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
      Logger::write(i18n::u8(i18n::StrId::Db_SqlError) + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
      return result;
    }

    while (sqlite3_step(stmt) == SQLITE_ROW) {
      const char* subId = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
      int count = sqlite3_column_int(stmt, 1);
      if (subId) {
        result[subId] = count;
      }
    }
    sqlite3_finalize(stmt);
    return result;
  }

std::optional<Profileitem> ProfileitemDAO::getByIndexId(const std::string& indexId) {
    const char* sql = "SELECT * FROM ProfileItem WHERE IndexId = ?;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
      return std::nullopt;
    }
    sqlite3_bind_text(stmt, 1, indexId.c_str(), -1, SQLITE_TRANSIENT);
    Profileitem item;
    bool found = false;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
      item = Profileitem::fromStmt(stmt);
      found = true;
    }
    sqlite3_finalize(stmt);
    if (found) {
      return item;
    }
    return std::nullopt;
  }

bool ProfileitemDAO::deleteByIndexId(const std::string& indexId) {
    char* errMsg = nullptr;
    if (sqlite3_exec(db_, "BEGIN", nullptr, nullptr, &errMsg) != SQLITE_OK) {
        Logger::write("deleteByIndexId begin error: " + std::string(errMsg ? errMsg : "unknown"), LogLevel::ERR);
        sqlite3_free(errMsg);
        return false;
    }

    bool ok = true;
    {
        const char* sql = "DELETE FROM ProfileExItem WHERE IndexId = ?;";
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
            Logger::write("deleteByIndexId ex prepare error: " + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
            return false;
        }
        sqlite3_bind_text(stmt, 1, indexId.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            Logger::write("deleteByIndexId ex error: " + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
            ok = false;
        }
        sqlite3_finalize(stmt);
    }

    if (ok) {
        const char* sql = "DELETE FROM ProfileItem WHERE IndexId = ?;";
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
            Logger::write("deleteByIndexId prepare error: " + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
            return false;
        }
        sqlite3_bind_text(stmt, 1, indexId.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            Logger::write("deleteByIndexId error: " + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
            ok = false;
        }
        sqlite3_finalize(stmt);
    }

    if (!ok) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        return false;
    }

    if (sqlite3_exec(db_, "COMMIT", nullptr, nullptr, &errMsg) != SQLITE_OK) {
        Logger::write("deleteByIndexId commit error: " + std::string(errMsg ? errMsg : "unknown"), LogLevel::ERR);
        sqlite3_free(errMsg);
        return false;
    }
    return sqlite3_changes(db_) > 0;
}

bool ProfileitemDAO::deleteByIndexIdNoTx(const std::string& indexId) {
    bool ok = true;
    {
        const char* sql = "DELETE FROM ProfileExItem WHERE IndexId = ?;";
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
            Logger::write("deleteByIndexIdNoTx ex prepare error: " + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
            return false;
        }
        sqlite3_bind_text(stmt, 1, indexId.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            Logger::write("deleteByIndexIdNoTx ex error: " + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
            ok = false;
        }
        sqlite3_finalize(stmt);
    }

    if (ok) {
        const char* sql = "DELETE FROM ProfileItem WHERE IndexId = ?;";
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
            Logger::write("deleteByIndexIdNoTx prepare error: " + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
            return false;
        }
        sqlite3_bind_text(stmt, 1, indexId.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            Logger::write("deleteByIndexIdNoTx error: " + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
            ok = false;
        }
        sqlite3_finalize(stmt);
    }
    return ok;
}

bool ProfileitemDAO::deleteBySubId(const std::string& subId) {
    char* errMsg = nullptr;
    
    if (sqlite3_exec(db_, "BEGIN TRANSACTION;", nullptr, nullptr, &errMsg) != SQLITE_OK) {
        Logger::write("deleteBySubId: BEGIN failed: " + std::string(errMsg ? errMsg : "unknown"), LogLevel::ERR);
        sqlite3_free(errMsg);
        return false;
    }
    
    bool ok = true;
    const char* sql = "DELETE FROM ProfileItem WHERE Subid = ?;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        Logger::write("deleteBySubId: prepare error: " + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
        ok = false;
    } else {
        sqlite3_bind_text(stmt, 1, subId.c_str(), -1, SQLITE_TRANSIENT);
        int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) {
            Logger::write("deleteBySubId: step error: " + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
            ok = false;
        }
    }
    
    if (!ok) {
        sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        return false;
    }
    
    if (sqlite3_exec(db_, "COMMIT;", nullptr, nullptr, &errMsg) != SQLITE_OK) {
        Logger::write("deleteBySubId: COMMIT failed: " + std::string(errMsg ? errMsg : "unknown"), LogLevel::ERR);
        sqlite3_free(errMsg);
        sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        return false;
    }
    
    return sqlite3_changes(db_) > 0;
  }

bool ProfileitemDAO::deleteByIndexIdsNoTx(const std::vector<std::string>& indexIds) {
    if (indexIds.empty()) {
        return true;
    }

    const int CHUNK_SIZE = 500;
    bool allOk = true;

    for (int offset = 0; offset < static_cast<int>(indexIds.size()); offset += CHUNK_SIZE) {
        int end = std::min(offset + CHUNK_SIZE, static_cast<int>(indexIds.size()));
        int chunkLen = end - offset;

        // Build "?,?,?..." placeholder string
        std::string placeholders;
        for (int i = 0; i < chunkLen; ++i) {
            if (i > 0) placeholders += ",";
            placeholders += "?";
        }

        // Delete from ProfileExItem first
        {
            std::string sql = "DELETE FROM ProfileExItem WHERE IndexId IN (" + placeholders + ")";
            sqlite3_stmt* stmt = nullptr;
            if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
                Logger::write("deleteByIndexIdsNoTx ex prepare error: " + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
                allOk = false;
                continue;
            }
            for (int i = 0; i < chunkLen; ++i) {
                sqlite3_bind_text(stmt, i + 1, indexIds[offset + i].c_str(), -1, SQLITE_TRANSIENT);
            }
            if (sqlite3_step(stmt) != SQLITE_DONE) {
                Logger::write("deleteByIndexIdsNoTx ex step error: " + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
                allOk = false;
            }
            sqlite3_finalize(stmt);
        }

        // Delete from ProfileItem
        {
            std::string sql = "DELETE FROM ProfileItem WHERE IndexId IN (" + placeholders + ")";
            sqlite3_stmt* stmt = nullptr;
            if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
                Logger::write("deleteByIndexIdsNoTx item prepare error: " + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
                allOk = false;
                continue;
            }
            for (int i = 0; i < chunkLen; ++i) {
                sqlite3_bind_text(stmt, i + 1, indexIds[offset + i].c_str(), -1, SQLITE_TRANSIENT);
            }
            if (sqlite3_step(stmt) != SQLITE_DONE) {
                Logger::write("deleteByIndexIdsNoTx item step error: " + std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
                allOk = false;
            }
            sqlite3_finalize(stmt);
        }
    }

    return allOk;
}

UpdateSubIdResult ProfileitemDAO::updateSubIdByIndexIds(
    const std::vector<std::string>& indexIds,
    const std::string& targetSubId) {
    UpdateSubIdResult result;
    if (db_ == nullptr) {
        result.ok = false;
        result.targetExists = false;
        result.updatedCount = 0;
        return result;
    }
    if (targetSubId.empty()) {
        result.ok = false;
        result.targetExists = false;
        result.updatedCount = 0;
        return result;
    }

    // Deduplicate and drop empty ids while preserving input order.
    std::vector<std::string> uniqueIds;
    uniqueIds.reserve(indexIds.size());
    std::unordered_set<std::string> seen;
    for (const std::string& id : indexIds) {
        if (id.empty()) {
            continue;
        }
        if (seen.insert(id).second) {
            uniqueIds.push_back(id);
        }
    }
    if (uniqueIds.empty()) {
        result.ok = true;
        result.targetExists = true;
        result.updatedCount = 0;
        return result;
    }

    char* errMsg = nullptr;
    if (sqlite3_exec(db_, "BEGIN IMMEDIATE;", nullptr, nullptr, &errMsg) != SQLITE_OK) {
        Logger::write("updateSubIdByIndexIds: BEGIN IMMEDIATE failed: " +
                      std::string(errMsg ? errMsg : "unknown"), LogLevel::ERR);
        sqlite3_free(errMsg);
        result.ok = false;
        result.targetExists = true;
        result.updatedCount = 0;
        return result;
    }

    {
        sqlite3_stmt* stmt = nullptr;
        const char* checkSql = "SELECT 1 FROM SubItem WHERE Id = ? LIMIT 1;";
        if (sqlite3_prepare_v2(db_, checkSql, -1, &stmt, nullptr) != SQLITE_OK) {
            Logger::write("updateSubIdByIndexIds: target check prepare error: " +
                          std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            result.ok = false;
            result.targetExists = true;
            result.updatedCount = 0;
            return result;
        }
        sqlite3_bind_text(stmt, 1, targetSubId.c_str(), -1, SQLITE_TRANSIENT);
        const int stepRc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (stepRc != SQLITE_ROW) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            result.ok = false;
            result.targetExists = false;
            result.updatedCount = 0;
            return result;
        }
    }

    const int CHUNK_SIZE = 500;
    bool allOk = true;
    int totalUpdated = 0;
    for (int offset = 0; offset < static_cast<int>(uniqueIds.size()); offset += CHUNK_SIZE) {
        const int end = std::min(offset + CHUNK_SIZE, static_cast<int>(uniqueIds.size()));
        const int chunkLen = end - offset;

        std::string placeholders;
        for (int i = 0; i < chunkLen; ++i) {
            if (i > 0) {
                placeholders += ",";
            }
            placeholders += "?";
        }

        const std::string sql =
            "UPDATE ProfileItem SET Subid = ? "
            "WHERE (Subid IS NULL OR Subid != ?) "
            "AND IndexId IN (" + placeholders + ");";
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
            Logger::write("updateSubIdByIndexIds prepare error: " +
                          std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
            allOk = false;
            break;
        }
        sqlite3_bind_text(stmt, 1, targetSubId.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, targetSubId.c_str(), -1, SQLITE_TRANSIENT);
        for (int i = 0; i < chunkLen; ++i) {
            sqlite3_bind_text(stmt, 3 + i, uniqueIds[offset + i].c_str(), -1, SQLITE_TRANSIENT);
        }
        const int rc = sqlite3_step(stmt);
        if (rc != SQLITE_DONE) {
            Logger::write("updateSubIdByIndexIds step error: " +
                          std::string(sqlite3_errmsg(db_)), LogLevel::ERR);
            allOk = false;
        } else {
            totalUpdated += sqlite3_changes(db_);
        }
        sqlite3_finalize(stmt);
        if (!allOk) {
            break;
        }
    }

    if (!allOk) {
        sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        result.ok = false;
        result.targetExists = true;
        result.updatedCount = 0;
        return result;
    }

    if (sqlite3_exec(db_, "COMMIT;", nullptr, nullptr, &errMsg) != SQLITE_OK) {
        Logger::write("updateSubIdByIndexIds: COMMIT failed: " +
                      std::string(errMsg ? errMsg : "unknown"), LogLevel::ERR);
        sqlite3_free(errMsg);
        sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        result.ok = false;
        result.targetExists = true;
        result.updatedCount = 0;
        return result;
    }

    result.ok = true;
    result.targetExists = true;
    result.updatedCount = totalUpdated;
    return result;
}

} // namespace models
} // namespace db
