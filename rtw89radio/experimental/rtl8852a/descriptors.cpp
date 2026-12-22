// SPDX-License-Identifier: GPL-2.0-only
// AX layouts derived from Realtek Corporation's Linux rtw89 (2019-2021).
// See docs/rtl8852ae/AX_PROTOTYPE.md for revisions, licenses and field scope.
#include "descriptors.h"
#include "chip.h"

namespace axlab {
namespace {
void put32(Page& bytes, size_t offset, uint32_t value) {
  for (unsigned i = 0; i < 4; ++i)
    bytes[offset + i] = static_cast<uint8_t>(value >> (8 * i));
}

uint32_t get32(std::span<const uint8_t> bytes, size_t offset) {
  uint32_t value = 0;
  for (unsigned i = 0; i < 4; ++i)
    value |= uint32_t{bytes[offset + i]} << (8 * i);
  return value;
}
} // namespace

std::optional<Page> encode(const Tx& tx) {
  if (!tx.length || tx.length > 0x3fff || tx.mac_id > 0x7f ||
      tx.sequence > 0xfff || tx.rate > 0x1ff || tx.page >= rtl8852a::page_count)
    return std::nullopt;
  // Bound the last byte without wrapping at either 32 or 64 bits.
  if (tx.address >= rtl8852a::address_limit || tx.length > rtl8852a::address_limit - tx.address)
    return std::nullopt;

  // Linux core.c: rtw89_core_fill_txdesc, unicast ACH0/QSEL0, no aggregation.
  // Non-v1 AX leaves body DW1 untouched on a zero-initialized page.
  Page bytes{};
  put32(bytes, 0, (1u << 22) | (1u << 7)); // WD_INFO_EN, WD_PAGE
  put32(bytes, 8, (tx.mac_id << 24) | tx.length);
  put32(bytes, 12, tx.sequence);
  put32(bytes, 24, (1u << 30) | (tx.rate << 16) | (1u << 10));
  put32(bytes, 40, (1u << 31) | (1u << 27)); // HW_RTS_EN, RTS_EN

  // pci.c: rtw89_pci_txwd_submit and rtw89_pci_fill_txaddr_info.
  put32(bytes, 48, 0x8000u | tx.page);
  put32(bytes, 56, (0x8001u << 16) | tx.length);
  put32(bytes, 60, static_cast<uint32_t>(tx.address));
  return bytes;
}

std::optional<Rx> decode(std::span<const uint8_t> bytes) {
  if (bytes.size() < 16) return std::nullopt;
  const auto d0 = get32(bytes, 0);
  const auto length = d0 & 0x3fff;
  // Only ordinary Wi-Fi. Reject unresolved AX shift and MAC-info semantics
  // instead of borrowing the B USB parser's payload displacement.
  if (!length || (d0 & ((3u << 14) | (1u << 23) | (15u << 24))))
    return std::nullopt;
  const bool long_form = (d0 >> 31) != 0;
  const size_t offset = (long_form ? 32u : 16u) + ((d0 >> 28) & 7u) * 8u;
  if (offset > bytes.size() || length > bytes.size() - offset)
    return std::nullopt;

  const auto d1 = get32(bytes, 4);
  const auto d3 = get32(bytes, 12);
  return Rx{offset, length, (d1 >> 16) & 0x1ff, d1 >> 30, long_form,
            (d3 & 1u) != 0, (d3 & (1u << 9)) != 0, (d3 & (1u << 10)) != 0};
}
} // namespace axlab
