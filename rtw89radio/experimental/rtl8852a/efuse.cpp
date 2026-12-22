// SPDX-License-Identifier: GPL-2.0-only
// Copyright(c) 2019-2020 Realtek Corporation
// Adapted from Linux v6.18 rtw89/efuse.c and rtw8852a.{h,c}.
// See docs/rtl8852ae/EFUSE_ARCHITECTURE.md for offsets and stricter policies.
#include "efuse.h"
#include <algorithm>
#include <cstddef>

namespace axlab::efuse {
std::variant<Logical,Failure> expand(Bytes physical) {
  if (physical.size() != Physical{}.size()) return Failure::physical_size;
  Logical map;
  map.fill(0xff);
  constexpr size_t reserved = 4;
  const auto end = physical.size() - reserved;
  // All increments are two bytes, including the final possible header.
  for (size_t pos = reserved; pos < end;) {
    const auto first = physical[pos++];
    const auto second = physical[pos++];
    if (first == 0xff && second == 0xff) break;
    if (first == 0xff || second == 0xff) return Failure::partial_header;
    const size_t base = ((first & 15u) * 16 + (second >> 4)) * 8;
    if (base >= map.size()) return Failure::block_range;
    for (unsigned word = 0; word < 4; ++word) {
      if (second & (1u << word)) continue;
      if (end - pos < 2) return Failure::truncated_word;
      map[base + word*2] = physical[pos++];
      map[base + word*2 + 1] = physical[pos++];
    }
  }
  return map;
}

namespace {
void classify(Board& b) {
  if (b.rfe == 0xff) return;
  b.btc = b.rfe && !(b.rfe & 1) ? Antennas::dedicated_three : Antennas::shared_two;
  switch (b.rfe) {
  case 11: case 12: case 17: case 18: case 51: case 53:
    b.fem = Fem::external_both;
    break;
  case 9: case 10: case 15: case 16:
    b.fem = Fem::external_5g;
    break;
  default:
    break; // No explicit external PA/LNA rule. Keep FEM unknown.
  }
}

bool erased(Bytes b) {
  return std::find(b.begin(),b.end(),0xff) != b.end();
}

void calibration(Board& b, Bytes map, Bytes cap) {
  constexpr size_t offsets[]{0x210,0x23a};
  constexpr size_t trim[]{0x5d6,0x5ab};
  constexpr size_t thermal[]{0x5df,0x5dc};
  constexpr size_t bias[]{0x5de,0x5db};
  constexpr size_t start = 0x580;
  b.trim_zero_fallback = true;
  for (size_t i = 0; i < b.paths.size(); ++i) {
    auto& p = b.paths[i];
    const auto src = map.data() + offsets[i];
    std::copy_n(src,6,p.cck.begin());
    std::copy_n(src+6,5,p.mcs.begin());
    std::copy_n(src+18,14,p.mcs.begin()+5);
    p.thermal = map[0x2d0+i];
    for (size_t j = 0; j < p.trim.size(); ++j) {
      p.trim[j] = cap[trim[i]-start-j];
      if (p.trim[j] != 0xff) b.trim_zero_fallback = false;
    }
    const auto th = cap[thermal[i]-start];
    const auto pa = cap[bias[i]-start];
    if (th != 0xff)
      p.thermal_setting = static_cast<uint8_t>(((th & 1) << 3) | ((th & 31) >> 1));
    if (pa != 0xff) {
      p.bias_2g = static_cast<uint8_t>(pa & 15);
      p.bias_5g = static_cast<uint8_t>(pa >> 4);
    }
    p.has_erased_byte = erased(p.cck) || erased(p.mcs) || erased(p.trim) ||
                        p.thermal == 0xff || th == 0xff || pa == 0xff;
  }
  if (b.trim_zero_fallback)
    for (auto& p : b.paths) p.trim.fill(0);
}
} // namespace

Report parse(Identity id, bool autoload, Bytes map, Bytes cap) {
  if (id != lenovo) return Failure::identity;
  if (!autoload) return Failure::autoload;
  if (map.size() != Logical{}.size()) return Failure::logical_size;
  if (cap.size() != PhyCap{}.size()) return Failure::phycap_size;
  Board b{};
  std::copy_n(map.data()+0x400,6,b.mac.begin());
  if ((b.mac[0] & 1) || b.mac == std::array<uint8_t,6>{}) return Failure::invalid_mac;
  b.channel_plan = map[0x2b8];
  b.xtal = map[0x2b9];
  b.rfe = map[0x2ca];
  b.country = {map[0x2cb],map[0x2cc]};
  b.country_syntax = std::all_of(b.country.begin(),b.country.end(),
                                [](uint8_t c){ return c >= 'A' && c <= 'Z'; });
  classify(b);
  calibration(b,map,cap);
  return b;
}

Report inspect(Identity id, bool autoload, Bytes physical, Bytes cap) {
  if (id != lenovo) return Failure::identity;
  if (!autoload) return Failure::autoload;
  auto decoded = expand(physical);
  if (auto failure = std::get_if<Failure>(&decoded)) return *failure;
  return parse(id,autoload,std::get<Logical>(decoded),cap);
}
} // namespace axlab::efuse
