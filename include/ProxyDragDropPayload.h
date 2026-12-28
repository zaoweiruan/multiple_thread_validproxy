#ifndef PROXY_DRAG_DROP_PAYLOAD_H
#define PROXY_DRAG_DROP_PAYLOAD_H

#include <cstddef>
#include <string>
#include <vector>

namespace ui {
namespace drag_drop {

// Custom MIME format used by ProxyListPanel drag source and SubscriptionPanel drop target.
inline constexpr const char* kProxyDragFormatId = "application/x-validproxy-index-ids";
// Upper bound for a raw payload received from OLE (16 MiB).
inline constexpr std::size_t kMaxPayloadBytes = 16u * 1024u * 1024u;
// Upper bound for the number of decoded index ids (1,000,000).
inline constexpr std::size_t kMaxDecodedIds = 1000000u;

// Encodes index ids into a UTF-8 '\n'-separated byte stream:
// - ignores empty strings
// - filters ids containing illegal control characters
// - keeps first-occurrence order and deduplicates
std::string encodeIndexIds(const std::vector<std::string>& indexIds);

// Decodes a raw byte stream into index ids:
// - returns empty when data == nullptr || size == 0
// - returns empty when size > kMaxPayloadBytes
// - strips trailing '\0' bytes (OLE HGLOBAL terminator)
// - rejects any remaining control character except '\r' and '\n' (and 0x7F)
// - splits on '\n', removes '\r', ignores empty lines, deduplicates in order
// - returns empty when more than kMaxDecodedIds ids would be produced
std::vector<std::string> decodeIndexIds(const void* data, std::size_t size);

// Preserves order, drops empty strings and ids with illegal control characters,
// and removes duplicates.
std::vector<std::string> normalizeIndexIds(const std::vector<std::string>& indexIds);

} // namespace drag_drop
} // namespace ui

#endif // PROXY_DRAG_DROP_PAYLOAD_H
