#include "ProxyDragDropPayload.h"

#include <unordered_set>

namespace ui {
namespace drag_drop {

namespace {

bool isIllegalIdByte(unsigned char c) {
    return c < 0x20u || c == 0x7Fu;
}

bool hasIllegalIdByte(const std::string& id) {
    for (std::size_t i = 0; i < id.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(id[i]);
        if (isIllegalIdByte(c)) {
            return true;
        }
    }
    return false;
}

} // namespace

std::string encodeIndexIds(const std::vector<std::string>& indexIds) {
    std::string out;
    std::unordered_set<std::string> seen;
    for (const std::string& id : indexIds) {
        if (id.empty()) {
            continue;
        }
        if (hasIllegalIdByte(id)) {
            continue;
        }
        if (!seen.insert(id).second) {
            continue;
        }
        if (!out.empty()) {
            out.push_back('\n');
        }
        out += id;
    }
    return out;
}

std::vector<std::string> decodeIndexIds(const void* data, std::size_t size) {
    std::vector<std::string> result;
    if (data == nullptr || size == 0) {
        return result;
    }
    if (size > kMaxPayloadBytes) {
        return result;
    }

    const unsigned char* bytes = static_cast<const unsigned char*>(data);

    // Strip trailing '\0' terminator bytes produced by OLE HGLOBAL transport.
    std::size_t effective = size;
    while (effective > 0 && bytes[effective - 1] == 0u) {
        --effective;
    }
    if (effective == 0) {
        return result;
    }

    // Reject embedded NUL and any other illegal control byte; inspect bytes as
    // unsigned char so UTF-8 multibyte sequences (>= 0x80) are never sign-extended.
    for (std::size_t i = 0; i < effective; ++i) {
        const unsigned char c = bytes[i];
        if (c == '\r' || c == '\n') {
            continue;
        }
        if (isIllegalIdByte(c)) {
            return result;
        }
    }

    std::unordered_set<std::string> seen;
    std::string current;
    bool limitExceeded = false;
    for (std::size_t i = 0; i <= effective; ++i) {
        const bool atEnd = (i == effective);
        const bool isNewline = !atEnd && bytes[i] == '\n';
        if (atEnd || isNewline) {
            // Remove '\r' anywhere in the line (handles CRLF and stray '\r').
            std::string cleaned;
            cleaned.reserve(current.size());
            for (std::size_t j = 0; j < current.size(); ++j) {
                if (current[j] != '\r') {
                    cleaned.push_back(current[j]);
                }
            }
            current.clear();
            if (cleaned.empty()) {
                continue;
            }
            if (!seen.insert(cleaned).second) {
                continue;
            }
            if (result.size() >= kMaxDecodedIds) {
                limitExceeded = true;
                break;
            }
            result.push_back(cleaned);
        } else {
            current.push_back(static_cast<char>(bytes[i]));
        }
    }
    if (limitExceeded) {
        result.clear();
    }
    return result;
}

std::vector<std::string> normalizeIndexIds(const std::vector<std::string>& indexIds) {
    std::vector<std::string> result;
    result.reserve(indexIds.size());
    std::unordered_set<std::string> seen;
    for (const std::string& id : indexIds) {
        if (id.empty()) {
            continue;
        }
        if (hasIllegalIdByte(id)) {
            continue;
        }
        if (!seen.insert(id).second) {
            continue;
        }
        result.push_back(id);
    }
    return result;
}

} // namespace drag_drop
} // namespace ui
