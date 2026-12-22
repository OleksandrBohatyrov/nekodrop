// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "descriptors.h"

#include <stdexcept>
#include <string>

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error( \
    std::string(__FILE__) + ":" + std::to_string(__LINE__) + ": " #expr); } while (false)

namespace axlab::fixtures {
inline constexpr Tx unicast{0x123, 0x35, 0xabc, 0x104, 0x17a, 0x89abcdef};

// Independently specified little-endian AX page. 24-byte body, 24-byte info,
// 8-byte WP, 8-byte addr_info_32. No calls to the encoder to form expectations.
inline constexpr Page expected{
    0x80,0,0x40,0, 0,0,0,0, 0x23,1,0,0x35, 0xbc,0x0a,0,0,
    0,0,0,0, 0,0,0,0, 0,4,4,0x41, 0,0,0,0,
    0,0,0,0, 0,0,0,0, 0,0,0,0x88, 0,0,0,0,
    0x7a,0x81,0,0, 0,0,0,0, 0x23,1,1,0x80, 0xef,0xcd,0xab,0x89};

inline constexpr std::array<uint8_t, 19> short_rx{
    3,0,0,0, 0,0,4,0x81, 0,0,0,0, 1,0,0,0, 0xaa,0xbb,0xcc};
inline constexpr std::array<uint8_t, 42> long_rx{
    2,0,0,0x90, 0,0,0x87,0x40, 0,0,0,0, 0,6,0,0,
    0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0,
    1,2,3,4,5,6,7,8, 0xde,0xad};
} // namespace axlab::fixtures
