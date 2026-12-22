// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace axlab {

// Numeric test vectors only. No host pointers, rings or address translation.
struct Tx {
  uint32_t length, mac_id, sequence, rate, page;
  uint64_t address;
};
using Page = std::array<uint8_t, 64>; // AX body + info + WP + address
std::optional<Page> encode(const Tx& tx);

struct Rx {
  size_t offset;
  uint32_t length, rate, bandwidth;
  bool long_form, address_match, crc_error, icv_error;
  bool operator==(const Rx&) const = default;
};
// The supplied span starts at the RX descriptor and includes the entire payload.
std::optional<Rx> decode(std::span<const uint8_t> bytes);

} // namespace axlab
