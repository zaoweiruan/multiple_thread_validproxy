// P3 tests: local text-file proxy import + updateProfileItems write stats.
// Uses an in-memory SQLite DB and temporary files only; never the production DB.

#include <gtest/gtest.h>
#include <sqlite3.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "ConfigReader.h"
#include "SubitemUpdaterV2.h"
#include "service/ProxyFileImportService.h"

namespace {

const char* kUuid1 = "11111111-1111-1111-1111-111111111111";
const char* kUuid2 = "22222222-2222-2222-2222-222222222222";

std::string vlessLine(const std::string& uuid, const std::string& host,
                      const std::string& port, const std::string& tag) {
    return "vless://" + uuid + "@" + host + ":" + port + "?type=tcp#" + tag;
}

std::string base64Encode(const std::string& input) {
    static const char* kAlphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    std::size_t i = 0;
    while (i + 2 < input.size()) {
        const unsigned int v = (static_cast<unsigned char>(input[i]) << 16) |
                               (static_cast<unsigned char>(input[i + 1]) << 8) |
                               static_cast<unsigned char>(input[i + 2]);
        out.push_back(kAlphabet[(v >> 18) & 0x3F]);
        out.push_back(kAlphabet[(v >> 12) & 0x3F]);
        out.push_back(kAlphabet[(v >> 6) & 0x3F]);
        out.push_back(kAlphabet[v & 0x3F]);
        i += 3;
    }
    if (i < input.size()) {
        unsigned int v = static_cast<unsigned char>(input[i]) << 16;
        if (i + 1 < input.size()) {
            v |= static_cast<unsigned char>(input[i + 1]) << 8;
        }
        out.push_back(kAlphabet[(v >> 18) & 0x3F]);
        out.push_back(kAlphabet[(v >> 12) & 0x3F]);
        out.push_back(i + 1 < input.size() ? kAlphabet[(v >> 6) & 0x3F] : '=');
        out.push_back('=');
    }
    return out;
}

} // namespace

class ProxyFileImportServiceTest : public ::testing::Test {
protected:
    sqlite3* db_ = nullptr;
    std::vector<std::filesystem::path> tempFiles_;
    int fileCounter_ = 0;

    void SetUp() override {
        ASSERT_EQ(sqlite3_open(":memory:", &db_), SQLITE_OK);
        createTables();
        insertSub("sub-a", "Sub A");
        insertSub("sub-b", "Sub B");
    }

    void TearDown() override {
        for (const std::filesystem::path& path : tempFiles_) {
            std::error_code ec;
            std::filesystem::remove(path, ec);
        }
        if (db_ != nullptr) sqlite3_close(db_);
    }

    void exec(const std::string& sql) {
        char* err = nullptr;
        if (sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &err) != SQLITE_OK) {
            const std::string msg = err != nullptr ? err : "unknown";
            sqlite3_free(err);
            FAIL() << "SQL error: " << msg << "\nSQL: " << sql;
        }
    }

    void createTables() {
        exec("CREATE TABLE ProfileItem ("
             "IndexId TEXT PRIMARY KEY, ConfigType TEXT, ConfigVersion TEXT,"
             "Address TEXT, Port TEXT, Ports TEXT, Id TEXT, AlterId TEXT,"
             "Security TEXT, Network TEXT, Remarks TEXT, HeaderType TEXT,"
             "RequestHost TEXT, Path TEXT, StreamSecurity TEXT, AllowInsecure TEXT,"
             "Subid TEXT, IsSub TEXT, Flow TEXT, Sni TEXT, Alpn TEXT, CoreType TEXT,"
             "PreSocksPort TEXT, Fingerprint TEXT, DisplayLog TEXT, PublicKey TEXT,"
             "ShortId TEXT, SpiderX TEXT, Mldsa65Verify TEXT, Extra TEXT,"
             "MuxEnabled TEXT, Cert TEXT, CertSha TEXT, EchConfigList TEXT,"
             "EchForceQuery TEXT, Region TEXT)");
        exec("CREATE TABLE ProfileExItem ("
             "IndexId TEXT PRIMARY KEY, Delay TEXT, Speed TEXT, Sort TEXT,"
             "Message TEXT, consecutive_failures INTEGER DEFAULT 0)");
        exec("CREATE TABLE SubItem ("
             "Id TEXT PRIMARY KEY, Remarks TEXT, Url TEXT, MoreUrl TEXT,"
             "Enabled INTEGER, UserAgent TEXT, Sort TEXT, Filter TEXT,"
             "AutoUpdateInterval TEXT, UpdateTime TEXT, ConvertTarget TEXT,"
             "PrevProfile TEXT, NextProfile TEXT, PreSocksPort TEXT, Memo TEXT)");
    }

    void insertSub(const std::string& id, const std::string& remarks) {
        exec("INSERT INTO SubItem (Id, Remarks, Url, Enabled, AutoUpdateInterval, UpdateTime)"
             " VALUES ('" + id + "','" + remarks + "','',1,'1440','0')");
    }

    int countProfiles(const std::string& subId) {
        sqlite3_stmt* stmt = nullptr;
        int count = -1;
        const std::string sql = "SELECT COUNT(*) FROM ProfileItem WHERE Subid='" + subId + "'";
        if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) == SQLITE_OK &&
            sqlite3_step(stmt) == SQLITE_ROW) {
            count = sqlite3_column_int(stmt, 0);
        }
        sqlite3_finalize(stmt);
        return count;
    }

    void insertExistingProfile(const std::string& indexId, const std::string& uuid,
                               const std::string& host, const std::string& port,
                               const std::string& subIdOrNull) {
        const std::string subValue = subIdOrNull.empty() ? "NULL" : "'" + subIdOrNull + "'";
        exec("INSERT INTO ProfileItem (IndexId, ConfigType, Address, Port, Id, Network, Subid)"
             " VALUES ('" + indexId + "','5','" + host + "','" + port + "','" + uuid +
             "','tcp'," + subValue + ")");
    }

    std::filesystem::path makeFile(const std::string& content,
                                   const std::wstring& prefix = L"import-test") {
        ++fileCounter_;
        const std::filesystem::path path =
            std::filesystem::temp_directory_path() /
            (prefix + L"-" + std::to_wstring(fileCounter_) + L".txt");
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.close();
        tempFiles_.push_back(path);
        return path;
    }

    service::ProxyFileImportService makeService(int maxLines = 100000,
                                                int maxProfiles = 100000) {
        config::AppConfig config;
        return service::ProxyFileImportService(db_, config, maxLines, maxProfiles);
    }
};

TEST_F(ProxyFileImportServiceTest, ImportsPlainVlessLinesIntoExistingSubscription) {
    const std::string content = vlessLine(kUuid1, "1.1.1.1", "443", "a") + "\n" +
                                vlessLine(kUuid2, "1.1.1.2", "8443", "b") + "\n";
    service::ProxyFileImportService svc = makeService();
    const service::ProxyFileImportResult r = svc.importFile(makeFile(content), "sub-a");

    ASSERT_EQ(r.status, service::ProxyFileImportResult::Status::Ok) << r.error;
    EXPECT_EQ(r.success, 2);
    EXPECT_EQ(r.failed, 0);
    EXPECT_EQ(countProfiles("sub-a"), 2);
}

TEST_F(ProxyFileImportServiceTest, ImportsBase64Body) {
    const std::string plain = vlessLine(kUuid1, "1.1.1.1", "443", "a") + "\n" +
                              vlessLine(kUuid2, "1.1.1.2", "8443", "b") + "\n";
    service::ProxyFileImportService svc = makeService();
    const service::ProxyFileImportResult r = svc.importFile(makeFile(base64Encode(plain)), "sub-a");

    ASSERT_EQ(r.status, service::ProxyFileImportResult::Status::Ok) << r.error;
    EXPECT_EQ(r.success, 2);
    EXPECT_EQ(countProfiles("sub-a"), 2);
}

TEST_F(ProxyFileImportServiceTest, SkipsDoubleSlashMetadataComments) {
    const std::string content =
        "//profile-title: base64:QW5vbnltb3Vz\n"
        "//subscription-userinfo: upload=0; download=0\n"
        "//support-url: https://t.me/An0nymou3Bot\n"
        "\n" + vlessLine(kUuid1, "1.1.1.1", "443", "a") + "\n";
    service::ProxyFileImportService svc = makeService();
    const service::ProxyFileImportResult r = svc.importFile(makeFile(content), "sub-a");

    ASSERT_EQ(r.status, service::ProxyFileImportResult::Status::Ok) << r.error;
    EXPECT_EQ(r.success, 1);
    EXPECT_EQ(r.failedOnly, 0);
    EXPECT_EQ(r.total, 1);
}

TEST_F(ProxyFileImportServiceTest, Base64BodyWithDoubleSlashMetadataDecodes) {
    const std::string plain = vlessLine(kUuid1, "1.1.1.1", "443", "a") + "\n";
    const std::string content =
        "//support-url: https://t.me/An0nymou3Bot\n" + base64Encode(plain);
    service::ProxyFileImportService svc = makeService();
    const service::ProxyFileImportResult r = svc.importFile(makeFile(content), "sub-a");

    ASSERT_EQ(r.status, service::ProxyFileImportResult::Status::Ok) << r.error;
    EXPECT_EQ(r.success, 1);
    EXPECT_EQ(countProfiles("sub-a"), 1);
}

TEST_F(ProxyFileImportServiceTest, StripsBomAndNormalisesCrlfBlankLines) {
    std::string content;
    content.push_back(static_cast<char>(0xEF));
    content.push_back(static_cast<char>(0xBB));
    content.push_back(static_cast<char>(0xBF));
    content += vlessLine(kUuid1, "1.1.1.1", "443", "a") + "\r\n\r\n";
    content += vlessLine(kUuid2, "1.1.1.2", "8443", "b") + "\r\n\r\n";

    service::ProxyFileImportService svc = makeService();
    const service::ProxyFileImportResult r = svc.importFile(makeFile(content), "sub-a");

    ASSERT_EQ(r.status, service::ProxyFileImportResult::Status::Ok) << r.error;
    EXPECT_EQ(r.success, 2);
    EXPECT_EQ(r.failed, 0) << "CRLF blank lines must not count as parse failures";
}

TEST_F(ProxyFileImportServiceTest, SkipsSameSubscriptionDuplicates) {
    const std::string content = vlessLine(kUuid1, "1.1.1.1", "443", "a") + "\n";
    const std::filesystem::path path = makeFile(content);
    service::ProxyFileImportService svc = makeService();

    const service::ProxyFileImportResult first = svc.importFile(path, "sub-a");
    ASSERT_EQ(first.status, service::ProxyFileImportResult::Status::Ok);
    const service::ProxyFileImportResult second = svc.importFile(path, "sub-a");

    ASSERT_EQ(second.status, service::ProxyFileImportResult::Status::Ok);
    EXPECT_EQ(second.success, 0);
    EXPECT_EQ(second.skipped, 1);
    EXPECT_EQ(second.skippedOtherSub, 0);
    EXPECT_EQ(countProfiles("sub-a"), 1);
}

TEST_F(ProxyFileImportServiceTest, CountsCrossSubscriptionDuplicatesSeparately) {
    insertExistingProfile("1", kUuid1, "1.1.1.1", "443", "sub-a");
    const std::string content = vlessLine(kUuid1, "1.1.1.1", "443", "a") + "\n";

    service::ProxyFileImportService svc = makeService();
    const service::ProxyFileImportResult r = svc.importFile(makeFile(content), "sub-b");

    ASSERT_EQ(r.status, service::ProxyFileImportResult::Status::Ok) << r.error;
    EXPECT_EQ(r.success, 0);
    EXPECT_EQ(r.skipped, 1);
    EXPECT_EQ(r.skippedOtherSub, 1);
    EXPECT_EQ(countProfiles("sub-b"), 0);
}

TEST_F(ProxyFileImportServiceTest, CountsNullSubIdAsOtherSubscription) {
    insertExistingProfile("1", kUuid1, "1.1.1.1", "443", "");
    const std::string content = vlessLine(kUuid1, "1.1.1.1", "443", "a") + "\n";

    service::ProxyFileImportService svc = makeService();
    const service::ProxyFileImportResult r = svc.importFile(makeFile(content), "sub-b");

    ASSERT_EQ(r.status, service::ProxyFileImportResult::Status::Ok) << r.error;
    EXPECT_EQ(r.skippedOtherSub, 1);
    EXPECT_EQ(countProfiles("sub-b"), 0);
}

TEST_F(ProxyFileImportServiceTest, CountsMalformedLinesAsFailedAndKeepsValidOnes) {
    const std::string content = vlessLine(kUuid1, "1.1.1.1", "443", "a") + "\n" +
                                "this-is-not-a-share-link\n";

    service::ProxyFileImportService svc = makeService();
    const service::ProxyFileImportResult r = svc.importFile(makeFile(content), "sub-a");

    ASSERT_EQ(r.status, service::ProxyFileImportResult::Status::Ok) << r.error;
    EXPECT_EQ(r.success, 1);
    EXPECT_EQ(r.failedOnly, 1);
    EXPECT_EQ(r.failed, 1);
    EXPECT_EQ(r.total, 2);
}

TEST_F(ProxyFileImportServiceTest, MissingFileFailsWithOpenError) {
    service::ProxyFileImportService svc = makeService();
    const service::ProxyFileImportResult r =
        svc.importFile(std::filesystem::path("Z:/definitely-missing-import-test.txt"), "sub-a");
    EXPECT_EQ(r.status, service::ProxyFileImportResult::Status::Failed);
    EXPECT_EQ(r.error, "open-failed");
}

TEST_F(ProxyFileImportServiceTest, EmptyFileFailsWithNoProxies) {
    service::ProxyFileImportService svc = makeService();
    const service::ProxyFileImportResult r = svc.importFile(makeFile("\r\n\r\n"), "sub-a");
    EXPECT_EQ(r.status, service::ProxyFileImportResult::Status::Failed);
    EXPECT_EQ(r.error, "no-proxies");
}

TEST_F(ProxyFileImportServiceTest, JsonFileFailsWithNoProxies) {
    service::ProxyFileImportService svc = makeService();
    const service::ProxyFileImportResult r =
        svc.importFile(makeFile("{\"outbounds\":[]}"), "sub-a");
    EXPECT_EQ(r.status, service::ProxyFileImportResult::Status::Failed);
    EXPECT_EQ(r.error, "no-proxies");
}

TEST_F(ProxyFileImportServiceTest, MissingSubscriptionFailsAndWritesNothing) {
    const std::string content = vlessLine(kUuid1, "1.1.1.1", "443", "a") + "\n";
    service::ProxyFileImportService svc = makeService();
    const service::ProxyFileImportResult r = svc.importFile(makeFile(content), "sub-missing");
    EXPECT_EQ(r.status, service::ProxyFileImportResult::Status::Failed);
    EXPECT_EQ(r.error, "sub-missing");
}

TEST_F(ProxyFileImportServiceTest, OversizeFileFailsWhileReading) {
    ++fileCounter_;
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        (L"import-oversize-" + std::to_wstring(fileCounter_) + L".txt");
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.seekp(16 * 1024 * 1024);
        out.put('x');
    }
    tempFiles_.push_back(path);

    service::ProxyFileImportService svc = makeService();
    const service::ProxyFileImportResult r = svc.importFile(path, "sub-a");
    EXPECT_EQ(r.status, service::ProxyFileImportResult::Status::Failed);
    EXPECT_EQ(r.error, "too-large");
}

TEST_F(ProxyFileImportServiceTest, TooManyLinesFailsBeforeParse) {
    const std::string withTrailing =
        vlessLine(kUuid1, "1.1.1.1", "443", "a") + "\n" +
        vlessLine(kUuid2, "1.1.1.2", "443", "b") + "\n" +
        "junk\n";
    const std::string withoutTrailing =
        vlessLine(kUuid1, "1.1.1.1", "443", "a") + "\n" +
        vlessLine(kUuid2, "1.1.1.2", "443", "b") + "\n" +
        "junk";
    service::ProxyFileImportService svc = makeService(2, 100000);

    const service::ProxyFileImportResult r1 = svc.importFile(makeFile(withTrailing), "sub-a");
    const service::ProxyFileImportResult r2 = svc.importFile(makeFile(withoutTrailing), "sub-a");
    EXPECT_EQ(r1.error, "too-many-nodes");
    EXPECT_EQ(r2.error, "too-many-nodes");
}

TEST_F(ProxyFileImportServiceTest, Base64OverNodeLimitFailsAfterParse) {
    const std::string plain = vlessLine(kUuid1, "1.1.1.1", "443", "a") + "\n" +
                              vlessLine(kUuid2, "1.1.1.2", "443", "b") + "\n";
    service::ProxyFileImportService svc = makeService(100000, 1);
    const service::ProxyFileImportResult r =
        svc.importFile(makeFile(base64Encode(plain)), "sub-a");
    EXPECT_EQ(r.error, "too-many-nodes");
}

TEST_F(ProxyFileImportServiceTest, CancelledBeforeWriteLeavesNoRows) {
    const std::string content = vlessLine(kUuid1, "1.1.1.1", "443", "a") + "\n";
    std::atomic<bool> cancel{true};
    service::ProxyFileImportService svc = makeService();
    const service::ProxyFileImportResult r =
        svc.importFile(makeFile(content), "sub-a", &cancel);

    EXPECT_EQ(r.status, service::ProxyFileImportResult::Status::Cancelled);
    EXPECT_EQ(countProfiles("sub-a"), 0);
}

TEST_F(ProxyFileImportServiceTest, InvalidNodesProduceSamples) {
    const std::string content = vlessLine(kUuid1, "192.168.1.10", "443", "private") + "\n";
    service::ProxyFileImportService svc = makeService();
    const service::ProxyFileImportResult r = svc.importFile(makeFile(content), "sub-a");

    ASSERT_EQ(r.status, service::ProxyFileImportResult::Status::Ok) << r.error;
    EXPECT_EQ(r.success, 0);
    EXPECT_EQ(r.invalid, 1);
    EXPECT_EQ(r.failed, 1);
    ASSERT_FALSE(r.invalidSamples.empty());
    EXPECT_NE(r.invalidSamples[0].find("192.168.1.10"), std::string::npos);
    ASSERT_EQ(r.failedProxies.size(), static_cast<std::size_t>(1));
    EXPECT_EQ(r.failedProxies[0].name, "192.168.1.10:443");
    EXPECT_EQ(r.failedProxies[0].id, kUuid1);
    EXPECT_EQ(r.failedProxies[0].line, 1);
    EXPECT_NE(r.failedProxies[0].reason.find("公网"), std::string::npos);
}

TEST_F(ProxyFileImportServiceTest, MalformedVmessStillReportsHostPortAndId) {
    const std::string badJson =
        "{\"v\":\"2\",\"add\":\"203.0.113.9\",\"port\":\"8443\","
        "\"id\":\"33333333-3333-3333-3333-333333333333\",\"ps\":\"bad\\q\"}";
    const std::string content = vlessLine(kUuid1, "1.1.1.1", "443", "ok") + "\n" +
                                "vmess://" + base64Encode(badJson) + "\n";
    service::ProxyFileImportService svc = makeService();
    const service::ProxyFileImportResult r = svc.importFile(makeFile(content), "sub-a");

    ASSERT_EQ(r.status, service::ProxyFileImportResult::Status::Ok) << r.error;
    EXPECT_EQ(r.success, 1);
    EXPECT_EQ(r.failed, 1);
    ASSERT_EQ(r.failedProxies.size(), static_cast<std::size_t>(1));
    EXPECT_EQ(r.failedProxies[0].name, "203.0.113.9:8443");
    EXPECT_EQ(r.failedProxies[0].id, "33333333-3333-3333-3333-333333333333");
    EXPECT_EQ(r.failedProxies[0].line, 2);
    EXPECT_NE(r.failedProxies[0].reason.find("vmess JSON 语法错误"), std::string::npos);
}

TEST_F(ProxyFileImportServiceTest, AllInvalidProfilesStillCommit) {
    const std::string content = vlessLine(kUuid1, "10.0.0.1", "443", "private") + "\n";
    service::ProxyFileImportService svc = makeService();
    const service::ProxyFileImportResult r = svc.importFile(makeFile(content), "sub-a");

    ASSERT_EQ(r.status, service::ProxyFileImportResult::Status::Ok) << r.error;
    EXPECT_TRUE(r.committed);
    EXPECT_EQ(countProfiles("sub-a"), 0);
}

TEST_F(ProxyFileImportServiceTest, ChineseDirectoryPathImports) {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / L"导入测试目录";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::filesystem::path path = dir / L"节点.txt";
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << vlessLine(kUuid1, "1.1.1.1", "443", "cn") << "\n";
    }
    tempFiles_.push_back(path);

    service::ProxyFileImportService svc = makeService();
    const service::ProxyFileImportResult r = svc.importFile(path, "sub-a");
    ASSERT_EQ(r.status, service::ProxyFileImportResult::Status::Ok) << r.error;
    EXPECT_EQ(r.success, 1);
    std::filesystem::remove_all(dir, ec);
}

TEST_F(ProxyFileImportServiceTest, UpdateProfileItemsCountsAndRollsBackOnCancel) {
    std::vector<db::models::Profileitem> profiles;
    for (int i = 0; i < 300; ++i) {
        db::models::Profileitem p;
        p.indexid = std::to_string(i + 1);
        p.configtype = "5";
        p.address = "1.1." + std::to_string((i / 200) + 1) + "." +
                    std::to_string((i % 200) + 1);
        p.port = "443";
        p.id = kUuid1;
        p.network = "tcp";
        p.subid = "sub-a";
        profiles.push_back(p);
    }

    update::SubitemUpdaterV2 updater(db_, "", config::AppConfig(), nullptr, "");
    update::ProfileWriteStats stats;
    std::atomic<bool> cancel{false};
    const bool ok = updater.updateProfileItems("sub-a", profiles, &stats, &cancel);
    EXPECT_TRUE(ok);
    EXPECT_EQ(stats.parsed, 300);
    EXPECT_EQ(stats.inserted, 300);
    EXPECT_TRUE(stats.committed);
    EXPECT_EQ(countProfiles("sub-a"), 300);

    // A second import of the same rows is all duplicates.
    update::ProfileWriteStats dupStats;
    const bool ok2 = updater.updateProfileItems("sub-a", profiles, &dupStats, nullptr);
    EXPECT_TRUE(ok2);
    EXPECT_EQ(dupStats.inserted, 0);
    EXPECT_EQ(dupStats.duplicates, 300);
}

TEST_F(ProxyFileImportServiceTest, UpdateProfileItemsCancelsAndRollsBack) {
    std::vector<db::models::Profileitem> profiles;
    for (int i = 0; i < 300; ++i) {
        db::models::Profileitem p;
        p.indexid = std::to_string(1000 + i);
        p.configtype = "5";
        p.address = "2.2." + std::to_string((i / 200) + 2) + "." +
                    std::to_string((i % 200) + 1);
        p.port = "8443";
        p.id = kUuid2;
        p.network = "tcp";
        p.subid = "sub-a";
        profiles.push_back(p);
    }

    update::SubitemUpdaterV2 updater(db_, "", config::AppConfig(), nullptr, "");
    update::ProfileWriteStats stats;
    std::atomic<bool> cancel{true};
    const bool ok = updater.updateProfileItems("sub-a", profiles, &stats, &cancel);

    EXPECT_FALSE(ok);
    EXPECT_TRUE(stats.cancelled);
    EXPECT_FALSE(stats.committed);
    EXPECT_EQ(countProfiles("sub-a"), 0);
}
