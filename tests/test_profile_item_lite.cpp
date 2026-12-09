// Tests for the 7-column list projection used by the proxy list (2026-12-09).
#include "Profileitem.h"
#include <gtest/gtest.h>
#include <sqlite3.h>
#include <string>

namespace {

class ProfileItemLiteTest : public ::testing::Test {
protected:
  sqlite3* db_ = nullptr;

  void SetUp() override {
    ASSERT_EQ(sqlite3_open(":memory:", &db_), SQLITE_OK);
    exec(
        "CREATE TABLE ProfileItem ("
        "IndexId TEXT, ConfigType TEXT, ConfigVersion TEXT, Address TEXT, Port TEXT, "
        "Ports TEXT, Id TEXT, AlterId TEXT, Security TEXT, Network TEXT, Remarks TEXT, "
        "HeaderType TEXT, RequestHost TEXT, Path TEXT, StreamSecurity TEXT, "
        "AllowInsecure TEXT, Subid TEXT, IsSub TEXT, Flow TEXT, Sni TEXT, Alpn TEXT, "
        "CoreType TEXT, PreSocksPort TEXT, Fingerprint TEXT, DisplayLog TEXT, "
        "PublicKey TEXT, ShortId TEXT, SpiderX TEXT, Mldsa65Verify TEXT, Extra TEXT, "
        "MuxEnabled TEXT, Cert TEXT, CertSha TEXT, EchConfigList TEXT, "
        "EchForceQuery TEXT, Region TEXT)");
    exec(
        "INSERT INTO ProfileItem "
        "(IndexId, Subid, ConfigType, Address, Port, Remarks, Region, Path, Id) VALUES "
        "('i1','s1','5','a.example','443','remark-1','US','/p1','uuid-1'),"
        "('i2','s2','6','b.example','8443','remark-2','','/p2','uuid-2'),"
        "('i3','s1','3','c.example','80','remark-3','JP','/p3','uuid-3')");
  }

  void TearDown() override {
    if (db_) {
      sqlite3_close(db_);
      db_ = nullptr;
    }
  }

  void exec(const std::string& sql) {
    char* errMsg = nullptr;
    ASSERT_EQ(sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &errMsg), SQLITE_OK)
        << (errMsg ? errMsg : "unknown sqlite error");
    sqlite3_free(errMsg);
  }
};

TEST_F(ProfileItemLiteTest, ReturnsSevenColumnsInRowOrder) {
  db::models::ProfileitemDAO dao(db_);
  std::vector<db::models::Profileitem> lite = dao.getAllLite();
  ASSERT_EQ(lite.size(), 3u);

  EXPECT_EQ(lite[0].indexid, "i1");
  EXPECT_EQ(lite[0].subid, "s1");
  EXPECT_EQ(lite[0].configtype, "5");
  EXPECT_EQ(lite[0].address, "a.example");
  EXPECT_EQ(lite[0].port, "443");
  EXPECT_EQ(lite[0].remarks, "remark-1");
  EXPECT_EQ(lite[0].region, "US");

  EXPECT_EQ(lite[1].indexid, "i2");
  EXPECT_EQ(lite[1].region, "");
  EXPECT_EQ(lite[2].indexid, "i3");
  EXPECT_EQ(lite[2].region, "JP");
}

TEST_F(ProfileItemLiteTest, NonProjectedFieldsAreEmptyOrDefault) {
  db::models::ProfileitemDAO dao(db_);
  std::vector<db::models::Profileitem> lite = dao.getAllLite();
  ASSERT_EQ(lite.size(), 3u);
  for (const db::models::Profileitem& p : lite) {
    EXPECT_TRUE(p.path.empty());
    EXPECT_TRUE(p.id.empty());
    EXPECT_TRUE(p.network.empty());
    EXPECT_TRUE(p.security.empty());
    EXPECT_TRUE(p.extra.empty());
    EXPECT_EQ(p.muxEnabled, 0);
  }
}

TEST_F(ProfileItemLiteTest, MatchesFullReadForProjectedColumns) {
  db::models::ProfileitemDAO dao(db_);
  std::vector<db::models::Profileitem> lite = dao.getAllLite();
  std::vector<db::models::Profileitem> full = dao.getAll();
  ASSERT_EQ(lite.size(), full.size());
  for (std::size_t i = 0; i < lite.size(); ++i) {
    EXPECT_EQ(lite[i].indexid, full[i].indexid);
    EXPECT_EQ(lite[i].subid, full[i].subid);
    EXPECT_EQ(lite[i].configtype, full[i].configtype);
    EXPECT_EQ(lite[i].address, full[i].address);
    EXPECT_EQ(lite[i].port, full[i].port);
    EXPECT_EQ(lite[i].remarks, full[i].remarks);
    EXPECT_EQ(lite[i].region, full[i].region);
  }
}

TEST_F(ProfileItemLiteTest, FallsBackToFullReadWhenRegionColumnMissing) {
  // Older/custom schema: no Region column. The projection cannot be prepared;
  // DAO must fall back to SELECT * so callers never lose rows.
  exec("DROP TABLE ProfileItem");
  exec(
      "CREATE TABLE ProfileItem ("
      "IndexId TEXT, ConfigType TEXT, ConfigVersion TEXT, Address TEXT, Port TEXT, "
      "Ports TEXT, Id TEXT, AlterId TEXT, Security TEXT, Network TEXT, Remarks TEXT, "
      "HeaderType TEXT, RequestHost TEXT, Path TEXT, StreamSecurity TEXT, "
      "AllowInsecure TEXT, Subid TEXT, IsSub TEXT, Flow TEXT, Sni TEXT, Alpn TEXT, "
      "CoreType TEXT, PreSocksPort TEXT, Fingerprint TEXT, DisplayLog TEXT, "
      "PublicKey TEXT, ShortId TEXT, SpiderX TEXT, Mldsa65Verify TEXT, Extra TEXT, "
      "MuxEnabled TEXT, Cert TEXT, CertSha TEXT, EchConfigList TEXT, "
      "EchForceQuery TEXT)");
  exec("INSERT INTO ProfileItem (IndexId, Subid, ConfigType, Address, Port, Remarks, Path) "
       "VALUES ('old-1','s1','5','old.example','443','legacy','/legacy')");

  db::models::ProfileitemDAO dao(db_);
  std::vector<db::models::Profileitem> rows = dao.getAllLite();
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_EQ(rows[0].indexid, "old-1");
  EXPECT_EQ(rows[0].address, "old.example");
  EXPECT_EQ(rows[0].path, "/legacy");
  EXPECT_EQ(rows[0].region, "");
}

}  // namespace
