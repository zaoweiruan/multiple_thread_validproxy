#include "ProxyListSearch.h"

namespace proxy_search {

std::string asciiLower(const std::string& input) {
    std::string out = input;
    for (std::size_t i = 0; i < out.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(out[i]);
        if (c >= 'A' && c <= 'Z') {
            out[i] = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

bool matchesSearchQuery(const db::models::Profileitem& proxy,
                        const std::string& asciiLowerQuery) {
    if (asciiLowerQuery.empty()) {
        return true;
    }
    const std::string fields[4] = {
        asciiLower(proxy.address),
        asciiLower(proxy.remarks),
        asciiLower(proxy.region),
        asciiLower(proxy.indexid),
    };
    for (int i = 0; i < 4; ++i) {
        if (fields[i].find(asciiLowerQuery) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::vector<db::models::Profileitem> filterVisibleProxies(
    const std::vector<db::models::Profileitem>& allProxies,
    const std::string& currentSubId,
    const std::string& rawSearchQuery) {
    const std::string loweredQuery = asciiLower(rawSearchQuery);
    std::vector<db::models::Profileitem> visible;
    if (currentSubId.empty() && rawSearchQuery.empty()) {
        visible = allProxies;
        return visible;
    }
    for (const db::models::Profileitem& p : allProxies) {
        if (!currentSubId.empty() && p.subid != currentSubId) {
            continue;
        }
        if (!loweredQuery.empty() && !matchesSearchQuery(p, loweredQuery)) {
            continue;
        }
        visible.push_back(p);
    }
    return visible;
}

} // namespace proxy_search
