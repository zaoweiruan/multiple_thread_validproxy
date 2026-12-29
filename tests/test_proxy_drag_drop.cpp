// Unit tests for drag-and-drop proxy move:
//   - ProxyDragDropPayload: encode/decode/normalize, limits and control-char guards
//   - ProfileitemDAO::updateSubIdByIndexIds: transactional chunked move semantics
//   - ProxyMoveService::executeMove: independent writer connection + concurrency
#include <gtest/gtest.h>
#include <sqlite3.h>

#include <wx/init.h>
#include <wx/dataview.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Profileitem.h"
#include "ProxyDragDropPayload.h"
#include "ProxyListSearch.h"
#include "ProxyMoveService.h"
#include "SubscriptionPanel.h"

namespace {

class ProxyDragDropPayloadTest : public ::testing::Test {
};

TEST_F(ProxyDragDropPayloadTest, RoundTripPreservesOrderAndDeduplicates) {
    std::vector<std::string> ids = {"a", "b", "a", "", "c"};
    const std::string payload = ui::drag_drop::encodeIndexIds(ids);
    EXPECT_EQ(payload, "a\nb\nc");

    std::vector<std::string> decoded =
        ui::drag_drop::decodeIndexIds(payload.data(), payload.size());
    ASSERT_EQ(decoded.size(), 3u);
    EXPECT_EQ(decoded[0], "a");
    EXPECT_EQ(decoded[1], "b");
    EXPECT_EQ(decoded[2], "c");
}

TEST_F(ProxyDragDropPayloadTest, NullOrEmptyDataReturnsEmpty) {
    EXPECT_TRUE(ui::drag_drop::decodeIndexIds(nullptr, 0).empty());
    EXPECT_TRUE(ui::drag_drop::decodeIndexIds(nullptr, 10).empty());
    const char raw[] = "abc";
    EXPECT_TRUE(ui::drag_drop::decodeIndexIds(raw, 0).empty());
}

TEST_F(ProxyDragDropPayloadTest, TrailingNulBytesAreStripped) {
    std::string raw = "one\ntwo";
    raw.push_back('\0');
    std::vector<std::string> single =
        ui::drag_drop::decodeIndexIds(raw.data(), raw.size());
    ASSERT_EQ(single.size(), 2u);
    EXPECT_EQ(single[0], "one");
    EXPECT_EQ(single[1], "two");

    raw.push_back('\0');
    raw.push_back('\0');
    std::vector<std::string> multi =
        ui::drag_drop::decodeIndexIds(raw.data(), raw.size());
    ASSERT_EQ(multi.size(), 2u);
    EXPECT_EQ(multi[0], "one");
    EXPECT_EQ(multi[1], "two");
}

TEST_F(ProxyDragDropPayloadTest, EmbeddedNulOrControlBytesRejected) {
    std::string embedded = "one";
    embedded.push_back('\0');
    embedded += "two";
    EXPECT_TRUE(ui::drag_drop::decodeIndexIds(embedded.data(), embedded.size()).empty());

    std::string ctrl = "one";
    ctrl.push_back(static_cast<char>(0x01));
    ctrl += "two";
    EXPECT_TRUE(ui::drag_drop::decodeIndexIds(ctrl.data(), ctrl.size()).empty());

    std::string del = "one";
    del.push_back(static_cast<char>(0x7F));
    del += "two";
    EXPECT_TRUE(ui::drag_drop::decodeIndexIds(del.data(), del.size()).empty());
}

TEST_F(ProxyDragDropPayloadTest, CrLfAndBlankLinesIgnored) {
    const std::string raw = "alpha\r\n\r\nbeta\r\n";
    std::vector<std::string> decoded =
        ui::drag_drop::decodeIndexIds(raw.data(), raw.size());
    ASSERT_EQ(decoded.size(), 2u);
    EXPECT_EQ(decoded[0], "alpha");
    EXPECT_EQ(decoded[1], "beta");
}

TEST_F(ProxyDragDropPayloadTest, Utf8MultibyteRoundTrips) {
    // Multibyte UTF-8 sequences (all bytes >= 0x80) must pass through untouched.
    const std::string utf8 = "\xE4\xBB\xA3\xE7\x90\x86-\xF0\x9F\x98\x80";
    std::vector<std::string> ids = {utf8, "plain"};
    const std::string payload = ui::drag_drop::encodeIndexIds(ids);
    std::vector<std::string> decoded =
        ui::drag_drop::decodeIndexIds(payload.data(), payload.size());
    ASSERT_EQ(decoded.size(), 2u);
    EXPECT_EQ(decoded[0], utf8);
    EXPECT_EQ(decoded[1], "plain");
}

TEST_F(ProxyDragDropPayloadTest, NormalizeDropsEmptyAndIllegal) {
    std::string illegal = "bad";
    illegal.push_back(static_cast<char>(0x0C));
    std::vector<std::string> ids = {"a", "", "a", illegal, "b"};
    std::vector<std::string> normalized = ui::drag_drop::normalizeIndexIds(ids);
    ASSERT_EQ(normalized.size(), 2u);
    EXPECT_EQ(normalized[0], "a");
    EXPECT_EQ(normalized[1], "b");
}

TEST_F(ProxyDragDropPayloadTest, OversizedPayloadReturnsEmpty) {
    const std::size_t oversized = ui::drag_drop::kMaxPayloadBytes + 1u;
    std::vector<char> big(oversized, 'a');
    EXPECT_TRUE(ui::drag_drop::decodeIndexIds(big.data(), big.size()).empty());
}

TEST_F(ProxyDragDropPayloadTest, TooManyDecodedIdsReturnsEmpty) {
    // Build kMaxDecodedIds + 1 unique ids (numeric, newline separated).
    std::string payload;
    payload.reserve(ui::drag_drop::kMaxDecodedIds * 7u);
    for (std::size_t i = 0; i <= ui::drag_drop::kMaxDecodedIds; ++i) {
        if (i > 0) {
            payload.push_back('\n');
        }
        payload += std::to_string(i);
    }
    ASSERT_LT(payload.size(), ui::drag_drop::kMaxPayloadBytes);
    EXPECT_TRUE(ui::drag_drop::decodeIndexIds(payload.data(), payload.size()).empty());
}

// ---------------------------------------------------------------------------

class ProfileitemDAOMoveTest : public ::testing::Test {
protected:
    sqlite3* db_ = nullptr;

    void SetUp() override {
        ASSERT_EQ(sqlite3_open(":memory:", &db_), SQLITE_OK);
        createSchema();
    }

    void TearDown() override {
        if (db_ != nullptr) {
            sqlite3_close(db_);
            db_ = nullptr;
        }
    }

    void createSchema() {
        exec("CREATE TABLE SubItem (Id TEXT PRIMARY KEY, Remarks TEXT, Url TEXT, Enabled INTEGER)");
        exec("CREATE TABLE ProfileItem (IndexId TEXT PRIMARY KEY, Subid TEXT, Address TEXT, Port TEXT)");
        exec("CREATE TABLE ProfileExItem (IndexId TEXT PRIMARY KEY, Delay TEXT)");
    }

    void exec(const std::string& sql) {
        char* errMsg = nullptr;
        ASSERT_EQ(sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &errMsg), SQLITE_OK)
            << (errMsg ? errMsg : "unknown sqlite error");
        sqlite3_free(errMsg);
    }

    void addSub(const std::string& id, const std::string& remarks) {
        sqlite3_stmt* stmt = nullptr;
        ASSERT_EQ(sqlite3_prepare_v2(db_,
            "INSERT INTO SubItem (Id, Remarks, Url, Enabled) VALUES (?, ?, 'http://example.invalid/', 1);",
            -1, &stmt, nullptr), SQLITE_OK);
        sqlite3_bind_text(stmt, 1, id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, remarks.c_str(), -1, SQLITE_TRANSIENT);
        ASSERT_EQ(sqlite3_step(stmt), SQLITE_DONE);
        sqlite3_finalize(stmt);
    }

    void addProxy(const std::string& indexId, const std::string& subId) {
        sqlite3_stmt* stmt = nullptr;
        ASSERT_EQ(sqlite3_prepare_v2(db_, "INSERT INTO ProfileItem (IndexId, Subid) VALUES (?, ?);",
                                     -1, &stmt, nullptr), SQLITE_OK);
        sqlite3_bind_text(stmt, 1, indexId.c_str(), -1, SQLITE_TRANSIENT);
        if (subId.empty()) {
            sqlite3_bind_null(stmt, 2);
        } else {
            sqlite3_bind_text(stmt, 2, subId.c_str(), -1, SQLITE_TRANSIENT);
        }
        ASSERT_EQ(sqlite3_step(stmt), SQLITE_DONE);
        sqlite3_finalize(stmt);
    }

    void addEx(const std::string& indexId, const std::string& delay) {
        sqlite3_stmt* stmt = nullptr;
        ASSERT_EQ(sqlite3_prepare_v2(db_,
            "INSERT INTO ProfileExItem (IndexId, Delay) VALUES (?, ?);",
            -1, &stmt, nullptr), SQLITE_OK);
        sqlite3_bind_text(stmt, 1, indexId.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, delay.c_str(), -1, SQLITE_TRANSIENT);
        ASSERT_EQ(sqlite3_step(stmt), SQLITE_DONE);
        sqlite3_finalize(stmt);
    }

    std::string subIdOf(const std::string& indexId, bool* isNull) {
        sqlite3_stmt* stmt = nullptr;
        std::string out;
        *isNull = false;
        if (sqlite3_prepare_v2(db_, "SELECT Subid FROM ProfileItem WHERE IndexId = ?;", -1,
                               &stmt, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(stmt, 1, indexId.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(stmt) == SQLITE_ROW) {
                if (sqlite3_column_type(stmt, 0) == SQLITE_NULL) {
                    *isNull = true;
                } else {
                    const char* txt =
                        reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
                    out = txt ? txt : "";
                }
            }
        }
        sqlite3_finalize(stmt);
        return out;
    }

    int countExRows() {
        sqlite3_stmt* stmt = nullptr;
        int count = 0;
        if (sqlite3_prepare_v2(db_, "SELECT COUNT(*) FROM ProfileExItem;", -1, &stmt, nullptr) ==
            SQLITE_OK) {
            if (sqlite3_step(stmt) == SQLITE_ROW) {
                count = sqlite3_column_int(stmt, 0);
            }
        }
        sqlite3_finalize(stmt);
        return count;
    }
};

TEST_F(ProfileitemDAOMoveTest, SingleAndMultiMovePreservesExItem) {
    addSub("A", "Sub A");
    addSub("B", "Sub B");
    addProxy("p1", "A");
    addProxy("p2", "A");
    addProxy("p3", "B");
    addEx("p1", "123");
    addEx("p2", "456");

    db::models::ProfileitemDAO dao(db_);
    db::models::UpdateSubIdResult res =
        dao.updateSubIdByIndexIds({"p1", "p2"}, "B");
    EXPECT_TRUE(res.ok);
    EXPECT_TRUE(res.targetExists);
    EXPECT_EQ(res.updatedCount, 2);

    bool isNull = false;
    EXPECT_EQ(subIdOf("p1", &isNull), "B");
    EXPECT_EQ(subIdOf("p2", &isNull), "B");
    EXPECT_EQ(subIdOf("p3", &isNull), "B");
    EXPECT_EQ(countExRows(), 2);
}

TEST_F(ProfileitemDAOMoveTest, NullSubIdCanBeMoved) {
    addSub("B", "Sub B");
    addProxy("n1", "");
    bool wasNull = false;
    EXPECT_TRUE(subIdOf("n1", &wasNull).empty());
    EXPECT_TRUE(wasNull);

    db::models::ProfileitemDAO dao(db_);
    db::models::UpdateSubIdResult res = dao.updateSubIdByIndexIds({"n1"}, "B");
    EXPECT_TRUE(res.ok);
    EXPECT_TRUE(res.targetExists);
    EXPECT_EQ(res.updatedCount, 1);
    bool isNull = true;
    EXPECT_EQ(subIdOf("n1", &isNull), "B");
    EXPECT_FALSE(isNull);
}

TEST_F(ProfileitemDAOMoveTest, MixedSourcesOnlyMovesRowsFromOtherSubscriptions) {
    addSub("A", "Sub A");
    addSub("B", "Sub B");
    addProxy("a1", "A");
    addProxy("a2", "A");
    addProxy("b1", "B");

    db::models::ProfileitemDAO dao(db_);
    db::models::UpdateSubIdResult res =
        dao.updateSubIdByIndexIds({"a1", "b1", "a2"}, "B");
    EXPECT_TRUE(res.ok);
    EXPECT_TRUE(res.targetExists);
    EXPECT_EQ(res.updatedCount, 2);

    bool isNull = false;
    EXPECT_EQ(subIdOf("a1", &isNull), "B");
    EXPECT_EQ(subIdOf("a2", &isNull), "B");
    EXPECT_EQ(subIdOf("b1", &isNull), "B");
}

TEST_F(ProfileitemDAOMoveTest, MissingTargetSubscriptionFails) {
    addSub("A", "Sub A");
    addProxy("a1", "A");

    db::models::ProfileitemDAO dao(db_);
    db::models::UpdateSubIdResult res = dao.updateSubIdByIndexIds({"a1"}, "NOPE");
    EXPECT_FALSE(res.ok);
    EXPECT_FALSE(res.targetExists);
    EXPECT_EQ(res.updatedCount, 0);

    bool isNull = false;
    EXPECT_EQ(subIdOf("a1", &isNull), "A");
}

TEST_F(ProfileitemDAOMoveTest, EmptyTargetFails) {
    addSub("A", "Sub A");
    addProxy("a1", "A");

    db::models::ProfileitemDAO dao(db_);
    db::models::UpdateSubIdResult res = dao.updateSubIdByIndexIds({"a1"}, "");
    EXPECT_FALSE(res.ok);
    EXPECT_FALSE(res.targetExists);
    EXPECT_EQ(res.updatedCount, 0);
}

TEST_F(ProfileitemDAOMoveTest, EmptyIndexIdsIsNoOpSuccess) {
    addSub("B", "Sub B");
    db::models::ProfileitemDAO dao(db_);
    db::models::UpdateSubIdResult res = dao.updateSubIdByIndexIds({}, "B");
    EXPECT_TRUE(res.ok);
    EXPECT_TRUE(res.targetExists);
    EXPECT_EQ(res.updatedCount, 0);
}

TEST_F(ProfileitemDAOMoveTest, DuplicateIndexIdsCountedOnce) {
    addSub("A", "Sub A");
    addSub("B", "Sub B");
    addProxy("a1", "A");

    db::models::ProfileitemDAO dao(db_);
    db::models::UpdateSubIdResult res =
        dao.updateSubIdByIndexIds({"a1", "a1", "a1"}, "B");
    EXPECT_TRUE(res.ok);
    EXPECT_EQ(res.updatedCount, 1);
}

TEST_F(ProfileitemDAOMoveTest, NullDbFails) {
    db::models::ProfileitemDAO dao(nullptr);
    db::models::UpdateSubIdResult res = dao.updateSubIdByIndexIds({"a1"}, "B");
    EXPECT_FALSE(res.ok);
    EXPECT_FALSE(res.targetExists);
    EXPECT_EQ(res.updatedCount, 0);
}

TEST_F(ProfileitemDAOMoveTest, MovesAcrossMultipleChunks) {
    addSub("A", "Sub A");
    addSub("B", "Sub B");
    std::vector<std::string> ids;
    ids.reserve(1205);
    for (int i = 0; i < 1205; ++i) {
        const std::string id = "id" + std::to_string(i);
        ids.push_back(id);
        addProxy(id, "A");
    }

    db::models::ProfileitemDAO dao(db_);
    db::models::UpdateSubIdResult res = dao.updateSubIdByIndexIds(ids, "B");
    EXPECT_TRUE(res.ok);
    EXPECT_TRUE(res.targetExists);
    EXPECT_EQ(res.updatedCount, 1205);

    bool isNull = false;
    EXPECT_EQ(subIdOf("id0", &isNull), "B");
    EXPECT_EQ(subIdOf("id600", &isNull), "B");
    EXPECT_EQ(subIdOf("id1204", &isNull), "B");
}

TEST_F(ProfileitemDAOMoveTest, TriggerFailureRollsBackWholeTransaction) {
    addSub("A", "Sub A");
    addSub("B", "Sub B");
    for (int i = 0; i < 800; ++i) {
        addProxy("id" + std::to_string(i), "A");
    }
    // Abort when row from the second chunk (>= 500) is updated.
    exec("CREATE TRIGGER block_second_chunk BEFORE UPDATE OF Subid ON ProfileItem "
         "WHEN NEW.IndexId = 'id600' "
         "BEGIN SELECT RAISE(ABORT, 'blocked'); END;");

    std::vector<std::string> ids;
    ids.reserve(800);
    for (int i = 0; i < 800; ++i) {
        ids.push_back("id" + std::to_string(i));
    }

    db::models::ProfileitemDAO dao(db_);
    db::models::UpdateSubIdResult res = dao.updateSubIdByIndexIds(ids, "B");
    EXPECT_FALSE(res.ok);
    EXPECT_EQ(res.updatedCount, 0);

    // First chunk must have been rolled back too.
    bool isNull = false;
    EXPECT_EQ(subIdOf("id0", &isNull), "A");
    EXPECT_EQ(subIdOf("id499", &isNull), "A");
}

TEST_F(ProfileitemDAOMoveTest, SqlInjectionStringsAreParameterized) {
    addSub("A", "Sub A");
    const std::string evilSub = "B'; DROP TABLE ProfileItem; --";
    addProxy("a1", "A");
    addProxy("evil'); DELETE FROM SubItem; --", "A");
    // The evil target does not exist -> rejected, no SQL executed.
    db::models::ProfileitemDAO dao(db_);
    db::models::UpdateSubIdResult res =
        dao.updateSubIdByIndexIds({"a1"}, evilSub);
    EXPECT_FALSE(res.ok);
    EXPECT_FALSE(res.targetExists);

    bool isNull = false;
    EXPECT_EQ(subIdOf("a1", &isNull), "A");

    // A legitimate target with an injection-looking indexId is parameterized safely.
    addSub("B", "Sub B");
    db::models::UpdateSubIdResult res2 =
        dao.updateSubIdByIndexIds({"evil'); DELETE FROM SubItem; --"}, "B");
    EXPECT_TRUE(res2.ok);
    EXPECT_EQ(res2.updatedCount, 1);
    bool isNull2 = false;
    EXPECT_EQ(subIdOf("evil'); DELETE FROM SubItem; --", &isNull2), "B");
}

TEST_F(ProfileitemDAOMoveTest, FileBackedSqlitePersistsAfterReopen) {
    const std::filesystem::path tmpDir = std::filesystem::temp_directory_path();
    const long long stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path dbPath =
        tmpDir / ("validproxy_dragdrop_test_" + std::to_string(stamp) + ".db");
    std::error_code ec;
    std::filesystem::remove(dbPath, ec);

    sqlite3* fileDb = nullptr;
    ASSERT_EQ(sqlite3_open(dbPath.string().c_str(), &fileDb), SQLITE_OK);
    char* errMsg = nullptr;
    ASSERT_EQ(sqlite3_exec(fileDb,
        "CREATE TABLE SubItem (Id TEXT PRIMARY KEY, Remarks TEXT, Url TEXT, Enabled INTEGER);"
        "CREATE TABLE ProfileItem (IndexId TEXT PRIMARY KEY, Subid TEXT, Address TEXT, Port TEXT);"
        "CREATE TABLE ProfileExItem (IndexId TEXT PRIMARY KEY, Delay TEXT);"
        "INSERT INTO SubItem (Id, Remarks, Enabled) VALUES ('A', 'Sub A', 1), ('B', 'Sub B', 1);"
        "INSERT INTO ProfileItem (IndexId, Subid) VALUES ('p1', 'A'), ('p2', 'A'), ('p3', 'B');"
        "INSERT INTO ProfileExItem (IndexId, Delay) VALUES ('p1', '10');",
        nullptr, nullptr, &errMsg), SQLITE_OK)
        << (errMsg ? errMsg : "setup failed");
    sqlite3_free(errMsg);

    {
        db::models::ProfileitemDAO dao(fileDb);
        db::models::UpdateSubIdResult res =
            dao.updateSubIdByIndexIds({"p1", "p2"}, "B");
        EXPECT_TRUE(res.ok);
        EXPECT_EQ(res.updatedCount, 2);
    }
    sqlite3_close(fileDb);

    // Reopen and assert persistence.
    sqlite3* reopened = nullptr;
    ASSERT_EQ(sqlite3_open(dbPath.string().c_str(), &reopened), SQLITE_OK);
    sqlite3_stmt* stmt = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(reopened,
        "SELECT IndexId, Subid FROM ProfileItem ORDER BY IndexId;", -1, &stmt, nullptr), SQLITE_OK);
    std::vector<std::pair<std::string, std::string>> rows;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const char* idTxt = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
        const char* subTxt = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
        rows.emplace_back(idTxt ? idTxt : "", subTxt ? subTxt : "");
    }
    sqlite3_finalize(stmt);
    sqlite3_close(reopened);
    std::filesystem::remove(dbPath, ec);

    ASSERT_EQ(rows.size(), 3u);
    EXPECT_EQ(rows[0].first, "p1");
    EXPECT_EQ(rows[0].second, "B");
    EXPECT_EQ(rows[1].first, "p2");
    EXPECT_EQ(rows[1].second, "B");
    EXPECT_EQ(rows[2].first, "p3");
    EXPECT_EQ(rows[2].second, "B");
}

// ---------------------------------------------------------------------------
// ProxyMoveService::executeMove — independent writer connection on file SQLite
// ---------------------------------------------------------------------------

class ProxyMoveServiceTest : public ::testing::Test {
protected:
    std::filesystem::path dbPath_;

    void SetUp() override {
        static std::atomic<int> sequence{0};
        const long long stamp =
            std::chrono::steady_clock::now().time_since_epoch().count();
        const std::filesystem::path tmpDir =
            std::filesystem::temp_directory_path();
        dbPath_ = tmpDir / ("validproxy_move_test_" + std::to_string(stamp) +
                            "_" + std::to_string(sequence.fetch_add(1)) + ".db");
        std::error_code ec;
        std::filesystem::remove(dbPath_, ec);
    }

    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove(dbPath_, ec);
        std::filesystem::remove(dbPath_.string() + "-wal", ec);
        std::filesystem::remove(dbPath_.string() + "-shm", ec);
    }

    sqlite3* openConnection(bool enableWal) {
        sqlite3* db = nullptr;
        EXPECT_EQ(sqlite3_open(dbPath_.string().c_str(), &db), SQLITE_OK);
        if (db != nullptr) {
            sqlite3_busy_timeout(db, 5000);
            if (enableWal) {
                execOn(db, "PRAGMA journal_mode=WAL;");
            }
        }
        return db;
    }

    void execOn(sqlite3* db, const std::string& sql) {
        char* errMsg = nullptr;
        ASSERT_EQ(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &errMsg), SQLITE_OK)
            << (errMsg ? errMsg : "unknown sqlite error");
        sqlite3_free(errMsg);
    }

    void createSchemaAndSeed(int proxyCount, bool enableWal) {
        sqlite3* db = openConnection(enableWal);
        ASSERT_NE(db, nullptr);
        execOn(db,
            "CREATE TABLE SubItem (Id TEXT PRIMARY KEY, Remarks TEXT, Url TEXT, Enabled INTEGER);"
            "CREATE TABLE ProfileItem (IndexId TEXT PRIMARY KEY, Subid TEXT, Address TEXT, Port TEXT);"
            "CREATE TABLE ProfileExItem (IndexId TEXT PRIMARY KEY, Delay TEXT);"
            "INSERT INTO SubItem (Id, Remarks, Enabled) VALUES "
            "('A', 'Sub A', 1), ('B', 'Sub B', 1), ('C', 'Sub C', 1);");
        sqlite3_stmt* stmt = nullptr;
        ASSERT_EQ(sqlite3_prepare_v2(db,
            "INSERT INTO ProfileItem (IndexId, Subid) VALUES (?, 'A');",
            -1, &stmt, nullptr), SQLITE_OK);
        for (int i = 0; i < proxyCount; ++i) {
            const std::string id = "p" + std::to_string(i);
            sqlite3_reset(stmt);
            sqlite3_clear_bindings(stmt);
            sqlite3_bind_text(stmt, 1, id.c_str(), -1, SQLITE_TRANSIENT);
            ASSERT_EQ(sqlite3_step(stmt), SQLITE_DONE);
        }
        sqlite3_finalize(stmt);
        sqlite3_close(db);
    }

    int countBySub(const std::string& subId) {
        sqlite3* db = openConnection(false);
        if (db == nullptr) {
            return -1;
        }
        int count = -1;
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db,
                "SELECT COUNT(*) FROM ProfileItem WHERE Subid = ?;", -1, &stmt,
                nullptr) == SQLITE_OK) {
            sqlite3_bind_text(stmt, 1, subId.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(stmt) == SQLITE_ROW) {
                count = sqlite3_column_int(stmt, 0);
            }
        }
        sqlite3_finalize(stmt);
        sqlite3_close(db);
        return count;
    }

    std::string subIdOf(const std::string& indexId) {
        sqlite3* db = openConnection(false);
        if (db == nullptr) {
            return "<open failed>";
        }
        std::string out;
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db,
                "SELECT Subid FROM ProfileItem WHERE IndexId = ?;", -1, &stmt,
                nullptr) == SQLITE_OK) {
            sqlite3_bind_text(stmt, 1, indexId.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(stmt) == SQLITE_ROW) {
                const char* txt =
                    reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
                out = txt ? txt : "";
            }
        }
        sqlite3_finalize(stmt);
        sqlite3_close(db);
        return out;
    }
};

TEST_F(ProxyMoveServiceTest, ExecuteMovePersistsToFileDatabase) {
    createSchemaAndSeed(3, false);

    db::models::UpdateSubIdResult res =
        proxy_move::executeMove(dbPath_.string(), {"p0", "p1", "p2"}, "B");
    EXPECT_TRUE(res.ok);
    EXPECT_TRUE(res.targetExists);
    EXPECT_EQ(res.updatedCount, 3);
    EXPECT_EQ(subIdOf("p0"), "B");
    EXPECT_EQ(subIdOf("p1"), "B");
    EXPECT_EQ(subIdOf("p2"), "B");
    EXPECT_EQ(countBySub("A"), 0);
    EXPECT_EQ(countBySub("B"), 3);
}

TEST_F(ProxyMoveServiceTest, ExecuteMoveMissingTargetReturnsInvalidTarget) {
    createSchemaAndSeed(1, false);

    db::models::UpdateSubIdResult res =
        proxy_move::executeMove(dbPath_.string(), {"p0"}, "NOPE");
    EXPECT_FALSE(res.ok);
    EXPECT_FALSE(res.targetExists);
    EXPECT_EQ(res.updatedCount, 0);
    EXPECT_EQ(subIdOf("p0"), "A");
}

TEST_F(ProxyMoveServiceTest, ExecuteMoveEmptyPathOrUnopenableReturnsDbErrorShape) {
    db::models::UpdateSubIdResult emptyPath =
        proxy_move::executeMove("", {"p0"}, "B");
    EXPECT_FALSE(emptyPath.ok);
    EXPECT_TRUE(emptyPath.targetExists);
    EXPECT_EQ(emptyPath.updatedCount, 0);

    // A non-existent directory makes SQLITE_OPEN_READWRITE fail without
    // creating a new database file.
    const std::filesystem::path missingDir =
        std::filesystem::temp_directory_path() / "validproxy_missing_dir_for_move_test" / "x.db";
    std::error_code ec;
    std::filesystem::remove_all(missingDir.parent_path(), ec);
    db::models::UpdateSubIdResult openFailed =
        proxy_move::executeMove(missingDir.string(), {"p0"}, "B");
    EXPECT_FALSE(openFailed.ok);
    EXPECT_TRUE(openFailed.targetExists);
    EXPECT_EQ(openFailed.updatedCount, 0);
}

TEST_F(ProxyMoveServiceTest, ExecuteMoveCountsOnlyRowsActuallyChanged) {
    createSchemaAndSeed(4, false);
    // Move p0 already into B so it is skipped, and request a missing id p999.
    ASSERT_TRUE(proxy_move::executeMove(dbPath_.string(), {"p0"}, "B").ok);

    db::models::UpdateSubIdResult res = proxy_move::executeMove(
        dbPath_.string(), {"p0", "p1", "p999", "p1"}, "B");
    EXPECT_TRUE(res.ok);
    EXPECT_TRUE(res.targetExists);
    EXPECT_EQ(res.updatedCount, 1);
    EXPECT_EQ(subIdOf("p0"), "B");
    EXPECT_EQ(subIdOf("p1"), "B");
    EXPECT_EQ(subIdOf("p2"), "A");
    EXPECT_EQ(countBySub("B"), 2);
}

TEST_F(ProxyMoveServiceTest, ConcurrentReadsAndMovesReportAccurateChanges) {
    const int kProxies = 200;
    createSchemaAndSeed(kProxies, true);

    sqlite3* readerDb = openConnection(true);
    ASSERT_NE(readerDb, nullptr);

    std::atomic<bool> failed{false};
    std::atomic<int> readIterations{0};
    const int kReadIterations = 200;

    std::thread reader([&]() {
        for (int i = 0; i < kReadIterations; ++i) {
            sqlite3_stmt* stmt = nullptr;
            if (sqlite3_prepare_v2(readerDb,
                    "SELECT COUNT(*) FROM ProfileItem;", -1, &stmt,
                    nullptr) != SQLITE_OK) {
                failed.store(true);
                break;
            }
            const int stepRc = sqlite3_step(stmt);
            if (stepRc != SQLITE_ROW || sqlite3_column_int(stmt, 0) != kProxies) {
                failed.store(true);
                sqlite3_finalize(stmt);
                break;
            }
            sqlite3_finalize(stmt);
            readIterations.fetch_add(1);
        }
    });

    std::thread writer([&]() {
        for (int batch = 0; batch < 20; ++batch) {
            std::vector<std::string> ids;
            for (int j = 0; j < 10; ++j) {
                ids.push_back("p" + std::to_string(batch * 10 + j));
            }
            const db::models::UpdateSubIdResult res =
                proxy_move::executeMove(dbPath_.string(), ids, "B");
            if (!res.ok || !res.targetExists || res.updatedCount != 10) {
                failed.store(true);
                break;
            }
        }
    });

    reader.join();
    writer.join();
    sqlite3_close(readerDb);

    EXPECT_FALSE(failed.load());
    EXPECT_EQ(readIterations.load(), kReadIterations);
    EXPECT_EQ(countBySub("A"), 0);
    EXPECT_EQ(countBySub("B"), kProxies);
}

TEST_F(ProxyMoveServiceTest, TwoConcurrentMovesHaveIsolatedChangeCounts) {
    const int kProxies = 200;
    createSchemaAndSeed(kProxies, true);

    std::vector<std::string> toB;
    std::vector<std::string> toC;
    for (int i = 0; i < kProxies; ++i) {
        if (i < 100) {
            toB.push_back("p" + std::to_string(i));
        } else {
            toC.push_back("p" + std::to_string(i));
        }
    }

    db::models::UpdateSubIdResult resB;
    db::models::UpdateSubIdResult resC;
    std::thread threadB([&]() {
        resB = proxy_move::executeMove(dbPath_.string(), toB, "B");
    });
    std::thread threadC([&]() {
        resC = proxy_move::executeMove(dbPath_.string(), toC, "C");
    });
    threadB.join();
    threadC.join();

    EXPECT_TRUE(resB.ok);
    EXPECT_TRUE(resB.targetExists);
    EXPECT_EQ(resB.updatedCount, 100);
    EXPECT_TRUE(resC.ok);
    EXPECT_TRUE(resC.targetExists);
    EXPECT_EQ(resC.updatedCount, 100);
    EXPECT_EQ(countBySub("A"), 0);
    EXPECT_EQ(countBySub("B"), 100);
    EXPECT_EQ(countBySub("C"), 100);
}

// ---------------------------------------------------------------------------
// SubscriptionListModel mapping + refresh selection rules
// ---------------------------------------------------------------------------

class SubscriptionListModelMappingTest : public ::testing::Test {
protected:
    void SetUp() override { wxInitialize(); }
    void TearDown() override { wxUninitialize(); }

    static db::models::Subitem makeSub(const std::string& id,
                                       const std::string& remarks,
                                       const std::string& enabled) {
        db::models::Subitem sub;
        sub.id = id;
        sub.remarks = remarks;
        sub.url = "";
        sub.enabled = enabled;
        sub.updatetime = "";
        return sub;
    }

    static void seedDisplayRows(std::vector<db::models::Subitem>& subs,
                                std::unordered_map<std::string, int>& proxyCounts,
                                std::unordered_map<std::string, int>& validCounts) {
        subs.clear();
        proxyCounts.clear();
        validCounts.clear();
        subs.push_back(makeSub("", "All", "1"));
        subs.push_back(makeSub("10", "First", "1"));
        subs.push_back(makeSub("20", "Second", "0"));
        proxyCounts[""] = 5;
        proxyCounts["10"] = 3;
        proxyCounts["20"] = 2;
        validCounts[""] = 4;
        validCounts["10"] = 1;
        validCounts["20"] = 2;
    }
};

TEST_F(SubscriptionListModelMappingTest, MapsOneBasedItemsWithAllRow) {
    std::vector<db::models::Subitem> subs;
    std::unordered_map<std::string, int> proxyCounts;
    std::unordered_map<std::string, int> validCounts;
    seedDisplayRows(subs, proxyCounts, validCounts);

    SubscriptionListModel model;
    model.setData(&subs, &proxyCounts, &validCounts);
    model.Reset(0);
    model.Reset(static_cast<unsigned int>(subs.size()));
    model.detectIdOffset();

    const wxDataViewItem allItem = model.GetItem(0);
    const wxDataViewItem firstItem = model.GetItem(1);
    const wxDataViewItem secondItem = model.GetItem(2);

    EXPECT_EQ(model.getDataIndexForItem(allItem), 0);
    EXPECT_EQ(model.getDataIndexForItem(firstItem), 1);
    EXPECT_EQ(model.getDataIndexForItem(secondItem), 2);
    EXPECT_EQ(model.getSubIdForItem(allItem), "");
    EXPECT_EQ(model.getSubIdForItem(firstItem), "10");
    EXPECT_EQ(model.getSubIdForItem(secondItem), "20");
    EXPECT_EQ(model.findRowBySubId("10"), 1);
    EXPECT_EQ(model.findRowBySubId("20"), 2);
    EXPECT_EQ(model.findRowBySubId("999"), -1);
}

TEST_F(SubscriptionListModelMappingTest, InvalidAndOutOfRangeItemsReturnEmpty) {
    std::vector<db::models::Subitem> subs;
    std::unordered_map<std::string, int> proxyCounts;
    std::unordered_map<std::string, int> validCounts;
    seedDisplayRows(subs, proxyCounts, validCounts);

    SubscriptionListModel model;
    model.setData(&subs, &proxyCounts, &validCounts);
    model.Reset(0);
    model.Reset(static_cast<unsigned int>(subs.size()));
    model.detectIdOffset();

    EXPECT_EQ(model.getDataIndexForItem(wxDataViewItem()), -1);
    EXPECT_EQ(model.getSubIdForItem(wxDataViewItem()), "");
    EXPECT_EQ(model.getDataIndexForItem(wxDataViewItem(wxUIntToPtr(0))), -1);
    EXPECT_EQ(model.getDataIndexForItem(wxDataViewItem(wxUIntToPtr(4))), -1);
    EXPECT_EQ(model.getDataIndexForItem(wxDataViewItem(wxUIntToPtr(99))), -1);
    EXPECT_EQ(model.getSubIdForItem(wxDataViewItem(wxUIntToPtr(99))), "");
}

TEST_F(SubscriptionListModelMappingTest, ZeroOffsetBranchUsesRawIdAsDataIndex) {
    std::vector<db::models::Subitem> subs;
    std::unordered_map<std::string, int> proxyCounts;
    std::unordered_map<std::string, int> validCounts;
    seedDisplayRows(subs, proxyCounts, validCounts);

    SubscriptionListModel model;
    model.setData(&subs, &proxyCounts, &validCounts);
    model.Reset(0);
    model.Reset(static_cast<unsigned int>(subs.size()));
    // Deliberately do not call detectIdOffset(): idOffset_ stays 0.
    EXPECT_EQ(model.getDataIndexForItem(wxDataViewItem(wxUIntToPtr(0))), -1);
    EXPECT_EQ(model.getDataIndexForItem(wxDataViewItem(wxUIntToPtr(1))), 1);
    EXPECT_EQ(model.getDataIndexForItem(wxDataViewItem(wxUIntToPtr(2))), 2);
    EXPECT_EQ(model.getDataIndexForItem(wxDataViewItem(wxUIntToPtr(3))), -1);
    EXPECT_EQ(model.getSubIdForItem(wxDataViewItem(wxUIntToPtr(1))), "10");
    EXPECT_EQ(model.getSubIdForItem(wxDataViewItem(wxUIntToPtr(2))), "20");
    EXPECT_EQ(model.getSubIdForItem(wxDataViewItem(wxUIntToPtr(3))), "");
}

TEST_F(SubscriptionListModelMappingTest, CompareSortResetAndTogglePreserveMapping) {
    std::vector<db::models::Subitem> subs;
    std::unordered_map<std::string, int> proxyCounts;
    std::unordered_map<std::string, int> validCounts;
    seedDisplayRows(subs, proxyCounts, validCounts);

    SubscriptionListModel model;
    model.setData(&subs, &proxyCounts, &validCounts);
    model.Reset(0);
    model.Reset(static_cast<unsigned int>(subs.size()));
    model.detectIdOffset();

    const wxDataViewItem firstItem = model.GetItem(1);
    const wxDataViewItem secondItem = model.GetItem(2);

    // Compare resolves data indices with the offset compensation.
    EXPECT_LT(model.Compare(firstItem, secondItem, SUB_COL_ID, true), 0);
    EXPECT_GT(model.Compare(firstItem, secondItem, SUB_COL_ID, false), 0);
    EXPECT_LT(model.Compare(firstItem, secondItem, SUB_COL_NAME, true), 0);
    EXPECT_GT(model.Compare(firstItem, secondItem, SUB_COL_PROXIES, true), 0);
    EXPECT_LT(model.Compare(firstItem, secondItem, SUB_COL_VALID, true), 0);

    model.Resort();
    EXPECT_EQ(model.getDataIndexForItem(firstItem), 1);
    EXPECT_EQ(model.getDataIndexForItem(secondItem), 2);
    EXPECT_EQ(model.GetRow(firstItem), 1u);
    EXPECT_EQ(model.GetRow(secondItem), 2u);

    // Enabled toggle updates the backing row via the same data index.
    wxVariant toggle(true);
    EXPECT_TRUE(model.SetValueByRow(toggle, 1, SUB_COL_ENABLED));
    EXPECT_EQ(subs[1].enabled, "1");
    EXPECT_EQ(subs[2].enabled, "0");
    wxVariant out;
    model.GetValueByRow(out, 1, SUB_COL_ENABLED);
    EXPECT_TRUE(out.GetBool());

    // Refresh (Reset + detectIdOffset) keeps the mapping stable.
    model.Reset(0);
    model.Reset(static_cast<unsigned int>(subs.size()));
    model.detectIdOffset();
    EXPECT_EQ(model.getDataIndexForItem(model.GetItem(0)), 0);
    EXPECT_EQ(model.getDataIndexForItem(model.GetItem(1)), 1);
    EXPECT_EQ(model.getDataIndexForItem(model.GetItem(2)), 2);
    EXPECT_EQ(model.getSubIdForItem(model.GetItem(0)), "");
    EXPECT_EQ(model.getSubIdForItem(model.GetItem(1)), "10");
    EXPECT_EQ(model.getSubIdForItem(model.GetItem(2)), "20");
}

class SubscriptionRefreshSelectionTest : public ::testing::Test {
};

TEST_F(SubscriptionRefreshSelectionTest, NoPreviousSelectionRestoresNothing) {
    const std::vector<std::string> available = {"10", "20"};
    const SubscriptionRefreshSelection sel =
        resolveSelectionAfterRefresh(false, false, "", available);
    EXPECT_EQ(sel.kind, SubscriptionRefreshSelectionKind::None);
    EXPECT_TRUE(sel.subId.empty());
}

TEST_F(SubscriptionRefreshSelectionTest, PreviousAllRowIsRestored) {
    const std::vector<std::string> available = {"10", "20"};
    const SubscriptionRefreshSelection sel =
        resolveSelectionAfterRefresh(true, true, "", available);
    EXPECT_EQ(sel.kind, SubscriptionRefreshSelectionKind::All);
    EXPECT_TRUE(sel.subId.empty());
}

TEST_F(SubscriptionRefreshSelectionTest, PreviousSubscriptionRestoredWhenStillPresent) {
    const std::vector<std::string> available = {"10", "20"};
    const SubscriptionRefreshSelection sel =
        resolveSelectionAfterRefresh(true, false, "20", available);
    EXPECT_EQ(sel.kind, SubscriptionRefreshSelectionKind::SubId);
    EXPECT_EQ(sel.subId, "20");
}

TEST_F(SubscriptionRefreshSelectionTest, MissingSubscriptionSelectionIsCleared) {
    const std::vector<std::string> available = {"10", "20"};
    const SubscriptionRefreshSelection sel =
        resolveSelectionAfterRefresh(true, false, "30", available);
    EXPECT_EQ(sel.kind, SubscriptionRefreshSelectionKind::None);
    EXPECT_TRUE(sel.subId.empty());
}

TEST_F(SubscriptionRefreshSelectionTest, AllFlagTakesPrecedenceOverSubId) {
    const std::vector<std::string> available = {"10", "20"};
    const SubscriptionRefreshSelection sel =
        resolveSelectionAfterRefresh(true, true, "20", available);
    EXPECT_EQ(sel.kind, SubscriptionRefreshSelectionKind::All);
    EXPECT_TRUE(sel.subId.empty());
}

// ---------------------------------------------------------------------------
// Proxy search helper: ASCII-only case-insensitive match + subscription
// intersection (pure C++ helper used by ProxyListPanel::rebuildVisibleProxies)
// ---------------------------------------------------------------------------

class ProxyListSearchTest : public ::testing::Test {
protected:
    static db::models::Profileitem makeProxy(const std::string& indexId,
                                             const std::string& subId,
                                             const std::string& address,
                                             const std::string& remarks,
                                             const std::string& region) {
        db::models::Profileitem p;
        p.indexid = indexId;
        p.subid = subId;
        p.address = address;
        p.remarks = remarks;
        p.region = region;
        return p;
    }
};

TEST_F(ProxyListSearchTest, AsciiLowerFoldsOnlyAsciiLetters) {
    const std::string raw =
        std::string("AbC") + "\xC3\x84\xC3\x96\xC3\x9C" + "_xyz";
    const std::string expected =
        std::string("abc") + "\xC3\x84\xC3\x96\xC3\x9C" + "_xyz";
    EXPECT_EQ(proxy_search::asciiLower(raw), expected);

    // Non-ASCII uppercase bytes (U+00C4 etc.) are not folded.
    const std::string nonAsciiUpper = "\xC3\x84\xC3\x96\xC3\x9C";
    EXPECT_EQ(proxy_search::asciiLower(nonAsciiUpper), nonAsciiUpper);
}

TEST_F(ProxyListSearchTest, CaseInsensitiveMatchAcrossAllFields) {
    const db::models::Profileitem p =
        makeProxy("NodeA1", "s1", "US.Example.COM", "MyRemark", "Japan");

    EXPECT_TRUE(proxy_search::matchesSearchQuery(p, proxy_search::asciiLower("US")));
    EXPECT_TRUE(proxy_search::matchesSearchQuery(p, proxy_search::asciiLower("us")));
    EXPECT_TRUE(proxy_search::matchesSearchQuery(p, proxy_search::asciiLower("Us")));
    EXPECT_TRUE(proxy_search::matchesSearchQuery(p, proxy_search::asciiLower("example")));
    EXPECT_TRUE(proxy_search::matchesSearchQuery(p, proxy_search::asciiLower("myremark")));
    EXPECT_TRUE(proxy_search::matchesSearchQuery(p, proxy_search::asciiLower("japan")));
    EXPECT_TRUE(proxy_search::matchesSearchQuery(p, proxy_search::asciiLower("nodea")));
    EXPECT_FALSE(proxy_search::matchesSearchQuery(p, proxy_search::asciiLower("europe")));

    // Empty query matches every row.
    EXPECT_TRUE(proxy_search::matchesSearchQuery(p, ""));
}

TEST_F(ProxyListSearchTest, NonAsciiBytesArePreservedAndMatched) {
    // UTF-8 for "节点" followed by ASCII 'A'.
    const std::string chinese = "\xE8\x8A\x82\xE7\x82\xB9";
    const db::models::Profileitem p =
        makeProxy("id1", "s1", "10.0.0.1", chinese + "A", "");

    EXPECT_TRUE(proxy_search::matchesSearchQuery(
        p, proxy_search::asciiLower(chinese)));
    // ASCII 'A' is folded to 'a'; the Chinese bytes are untouched.
    EXPECT_TRUE(proxy_search::matchesSearchQuery(p, "a"));
    EXPECT_FALSE(proxy_search::matchesSearchQuery(
        p, proxy_search::asciiLower(chinese + "B")));
}

TEST_F(ProxyListSearchTest, FilterVisibleProxiesIntersectsSubscriptionAndSearch) {
    std::vector<db::models::Profileitem> all;
    all.push_back(makeProxy("p1", "A", "us.example.com", "alpha", "US"));
    all.push_back(makeProxy("p2", "A", "de.example.com", "beta", "DE"));
    all.push_back(makeProxy("p3", "B", "us.other.com", "gamma", "US"));
    all.push_back(makeProxy("p4", "", "node.example.com", "delta", ""));

    // Subscription + search intersection.
    const std::vector<db::models::Profileitem> usInA =
        proxy_search::filterVisibleProxies(all, "A", "US");
    ASSERT_EQ(usInA.size(), 1u);
    EXPECT_EQ(usInA[0].indexid, "p1");

    // US / us / Us hit the same result.
    EXPECT_EQ(proxy_search::filterVisibleProxies(all, "A", "us").size(), 1u);
    EXPECT_EQ(proxy_search::filterVisibleProxies(all, "A", "Us").size(), 1u);
    EXPECT_EQ(proxy_search::filterVisibleProxies(all, "A", "Us")[0].indexid, "p1");

    // Subscription filter only (empty query): all rows of A.
    EXPECT_EQ(proxy_search::filterVisibleProxies(all, "A", "").size(), 2u);
    // Search only (empty subscription): matches across all subscriptions.
    EXPECT_EQ(proxy_search::filterVisibleProxies(all, "", "us").size(), 2u);
    // Empty subscription + empty query: all rows.
    EXPECT_EQ(proxy_search::filterVisibleProxies(all, "", "").size(), 4u);

    // Empty subscription present in data (p4) is kept for empty filter.
    const std::vector<db::models::Profileitem> nodeRows =
        proxy_search::filterVisibleProxies(all, "", "node");
    ASSERT_EQ(nodeRows.size(), 1u);
    EXPECT_EQ(nodeRows[0].indexid, "p4");

    // Empty / missing boundaries.
    EXPECT_TRUE(proxy_search::filterVisibleProxies(all, "missing", "").empty());
    EXPECT_TRUE(proxy_search::filterVisibleProxies(all, "A", "zzz").empty());
    const std::vector<db::models::Profileitem> emptyInput;
    EXPECT_TRUE(proxy_search::filterVisibleProxies(emptyInput, "", "").empty());
    EXPECT_TRUE(proxy_search::filterVisibleProxies(emptyInput, "A", "us").empty());
}

} // namespace
