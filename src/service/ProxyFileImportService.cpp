#include "service/ProxyFileImportService.h"

#include "Subitem.h"
#include "SubitemUpdaterV2.h"
#include "Logger.h"
#include "update/SubscriptionParser.h"

#include <cctype>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <string>
#include <utility>
#include <vector>
#include <boost/json.hpp>

namespace service {

namespace {

constexpr std::size_t kMaxImportFileBytes = 16u * 1024u * 1024u;
constexpr std::size_t kReadChunkBytes = 64u * 1024u;

int clampNonNegative(long long value) {
    return value < 0 ? 0 : static_cast<int>(value);
}

std::string trimCopy(const std::string& s) {
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b])) != 0) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])) != 0) --e;
    return s.substr(b, e - b);
}

std::string lowerCopy(const std::string& s) {
    std::string out = s;
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(out[i])));
    }
    return out;
}

std::string truncateForReport(const std::string& s, std::size_t maxLen = 120) {
    if (s.size() <= maxLen) return s;
    return s.substr(0, maxLen) + "...";
}

// Loose base64 decode (accepts URL alphabet, ignores non-alphabet chars), only
// used to extract add/port/id from failed vmess lines.
std::string base64DecodeLoose(const std::string& input) {
    const char* alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int values[4] = {0, 0, 0, 0};
    int count = 0;
    std::string out;
    for (std::size_t i = 0; i < input.size(); ++i) {
        char c = input[i];
        if (c == '=') break;
        if (c == '-') c = '+';
        else if (c == '_') c = '/';
        const char* pos = std::strchr(alphabet, c);
        if (pos == nullptr) continue;
        values[count++] = static_cast<int>(pos - alphabet);
        if (count == 4) {
            const unsigned int triple =
                (static_cast<unsigned int>(values[0]) << 18) |
                (static_cast<unsigned int>(values[1]) << 12) |
                (static_cast<unsigned int>(values[2]) << 6) |
                static_cast<unsigned int>(values[3]);
            out.push_back(static_cast<char>((triple >> 16) & 0xFF));
            out.push_back(static_cast<char>((triple >> 8) & 0xFF));
            out.push_back(static_cast<char>(triple & 0xFF));
            count = 0;
        }
    }
    if (count == 2) {
        const unsigned int triple =
            (static_cast<unsigned int>(values[0]) << 18) |
            (static_cast<unsigned int>(values[1]) << 12);
        out.push_back(static_cast<char>((triple >> 16) & 0xFF));
    } else if (count == 3) {
        const unsigned int triple =
            (static_cast<unsigned int>(values[0]) << 18) |
            (static_cast<unsigned int>(values[1]) << 12) |
            (static_cast<unsigned int>(values[2]) << 6);
        out.push_back(static_cast<char>((triple >> 16) & 0xFF));
        out.push_back(static_cast<char>((triple >> 8) & 0xFF));
    }
    return out;
}

// Extract a JSON string/number/boolean field without requiring the whole
// document to parse. Used for malformed vmess payloads, which is exactly the
// case where the report must still name the rejected node.
std::string extractJsonFieldValue(const std::string& json, const char* key) {
    const std::string needle = std::string("\"") + key + "\"";
    std::size_t pos = json.find(needle);
    if (pos == std::string::npos) return std::string();
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return std::string();
    ++pos;
    while (pos < json.size() &&
           std::isspace(static_cast<unsigned char>(json[pos])) != 0) {
        ++pos;
    }
    if (pos >= json.size()) return std::string();
    if (json[pos] == '"') {
        ++pos;
        std::string out;
        while (pos < json.size()) {
            const char c = json[pos++];
            if (c == '"') break;
            if (c == '\\' && pos < json.size()) {
                const char esc = json[pos++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        unsigned int code = 0;
                        int digits = 0;
                        while (digits < 4 && pos < json.size()) {
                            const char h = json[pos];
                            int v = -1;
                            if (h >= '0' && h <= '9') v = h - '0';
                            else if (h >= 'a' && h <= 'f') v = h - 'a' + 10;
                            else if (h >= 'A' && h <= 'F') v = h - 'A' + 10;
                            if (v < 0) break;
                            code = (code << 4) | static_cast<unsigned int>(v);
                            ++pos;
                            ++digits;
                        }
                        out.push_back(code <= 0x7F ? static_cast<char>(code) : '?');
                        break;
                    }
                    default: out.push_back(esc); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return out;
    }
    const std::size_t start = pos;
    while (pos < json.size() && json[pos] != ',' && json[pos] != '}' &&
           std::isspace(static_cast<unsigned char>(json[pos])) == 0) {
        ++pos;
    }
    return json.substr(start, pos - start);
}

// Best-effort extraction of host:port + proxy id from a failed raw line so the
// task report can name the rejected node (2026-12-21).
std::pair<std::string, std::string> failureKeyFromLine(const std::string& rawLine) {
    const std::string line = trimCopy(rawLine);
    if (line.empty()) return std::make_pair(std::string(), std::string());

    std::string noFrag = line;
    const std::size_t hashPos = noFrag.find('#');
    if (hashPos != std::string::npos) noFrag = noFrag.substr(0, hashPos);
    const std::size_t schemePos = noFrag.find("://");
    if (schemePos == std::string::npos) {
        return std::make_pair(truncateForReport(line), std::string());
    }
    const std::string scheme = lowerCopy(noFrag.substr(0, schemePos));
    const std::string rest = noFrag.substr(schemePos + 3);

    if (scheme == "vmess") {
        const std::string decoded = base64DecodeLoose(rest);
        const std::size_t brace = decoded.find('{');
        if (brace != std::string::npos) {
            std::string host;
            std::string port;
            std::string id;
            try {
                boost::json::object obj = boost::json::parse(decoded.substr(brace)).as_object();
                if (obj.contains("add") && obj.at("add").is_string()) {
                    host = obj.at("add").as_string().c_str();
                }
                if (obj.contains("port")) {
                    if (obj.at("port").is_string()) port = obj.at("port").as_string().c_str();
                    else if (obj.at("port").is_int64()) port = std::to_string(obj.at("port").as_int64());
                }
                if (obj.contains("id") && obj.at("id").is_string()) {
                    id = obj.at("id").as_string().c_str();
                }
            } catch (...) {
                // Malformed JSON is the expected failure mode: fall through to
                // tolerant field extraction below.
            }
            if (host.empty()) host = extractJsonFieldValue(decoded.substr(brace), "add");
            if (port.empty()) port = extractJsonFieldValue(decoded.substr(brace), "port");
            if (id.empty()) id = extractJsonFieldValue(decoded.substr(brace), "id");
            if (!host.empty()) {
                if (host.find(':') != std::string::npos && host[0] != '[') {
                    host = "[" + host + "]";
                }
                return std::make_pair(port.empty() ? host : host + ":" + port, id);
            }
        }
    }

    const std::size_t atPos = rest.rfind('@');
    if (atPos == std::string::npos) {
        return std::make_pair(truncateForReport(line), std::string());
    }
    const std::string id = rest.substr(0, atPos);
    std::string hostPort = rest.substr(atPos + 1);
    const std::size_t slash = hostPort.find('/');
    if (slash != std::string::npos) hostPort = hostPort.substr(0, slash);
    const std::size_t query = hostPort.find('?');
    if (query != std::string::npos) hostPort = hostPort.substr(0, query);
    if (hostPort.empty()) {
        return std::make_pair(truncateForReport(line), id);
    }
    return std::make_pair(hostPort, id);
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

    result.failedProxies.clear();
    const std::size_t kMaxFailureDetails = 200;
    for (const update::ParseStats::FailedLine& failed : parseStats.failedLines) {
        if (result.failedProxies.size() >= kMaxFailureDetails) break;
        const std::pair<std::string, std::string> key =
            failureKeyFromLine(failed.rawLine);
        task::TaskFailure failure;
        failure.name = key.first;
        failure.id = key.second;
        failure.line = failed.lineNumber;
        failure.reason = failed.reason;
        result.failedProxies.push_back(failure);
    }
    for (const task::TaskFailure& fd : writeStats.failureDetails) {
        if (result.failedProxies.size() >= kMaxFailureDetails) break;
        result.failedProxies.push_back(fd);
    }

    result.status = ProxyFileImportResult::Status::Ok;
    result.committed = true;
    return result;
}

} // namespace service
