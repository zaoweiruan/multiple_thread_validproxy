#ifndef PROXY_LIST_SEARCH_H
#define PROXY_LIST_SEARCH_H

#include <string>
#include <vector>

#include "Profileitem.h"

namespace proxy_search {

// Lowercase only ASCII 'A'-'Z' to 'a'-'z'; all other bytes are preserved.
std::string asciiLower(const std::string& input);

// ASCII case-insensitive substring match against address / remarks / region /
// indexid.  `asciiLowerQuery` must already be passed through asciiLower().
// An empty query matches everything.
bool matchesSearchQuery(const db::models::Profileitem& proxy,
                        const std::string& asciiLowerQuery);

// Return the rows matching the intersection of the subscription filter
// (empty = all subscriptions) and the ASCII case-insensitive search query
// (empty = all rows), preserving input order.
std::vector<db::models::Profileitem> filterVisibleProxies(
    const std::vector<db::models::Profileitem>& allProxies,
    const std::string& currentSubId,
    const std::string& rawSearchQuery);

} // namespace proxy_search

#endif // PROXY_LIST_SEARCH_H
