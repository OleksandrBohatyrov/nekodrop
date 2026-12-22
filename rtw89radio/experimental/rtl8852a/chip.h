// SPDX-License-Identifier: GPL-2.0-only
// Field definitions derived from Linux rtw89 pci.h and rtw8852ae.c.
// Copyright(c) 2020-2021 Realtek Corporation
#pragma once

#include <cstdint>

namespace axlab {
struct Identity {
  uint16_t vendor, device;
  uint32_t subsystem;
  uint8_t revision;
  bool operator==(const Identity&) const = default;
};
inline constexpr Identity lenovo{0x10ec, 0x8852, 0x485217aa, 0x00};

namespace rtl8852a {
inline constexpr uint32_t page_count = 512;
inline constexpr uint64_t address_limit = 1ull << 32; // exclusive model policy
inline constexpr uint32_t tx_group1 = 0x7ff00; // ACH0..7, CH8, CH9, CH12
inline constexpr uint32_t tx_group2 = 3;       // CH10, CH11
inline constexpr uint32_t rx_queues = 3;       // RXQ, RPQ on BUSY1
} // namespace rtl8852a

enum class Reg : uint16_t {
  init = 0x1000, stop1 = 0x1010, busy1 = 0x101c, stop2 = 0x1310, busy2 = 0x131c
};
} // namespace axlab
