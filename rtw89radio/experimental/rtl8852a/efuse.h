// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "chip.h"
#include <array>
#include <optional>
#include <span>
#include <variant>

namespace axlab::efuse {
using Physical = std::array<uint8_t,1216>;
using Logical = std::array<uint8_t,1536>;
using PhyCap = std::array<uint8_t,128>;
using Bytes = std::span<const uint8_t>;

enum class Failure { identity, autoload, physical_size, logical_size, phycap_size,
                     partial_header, block_range, truncated_word, invalid_mac };
enum class Fem { unknown, external_5g, external_both };
enum class Antennas { unknown, shared_two, dedicated_three };

struct Path {
  std::array<uint8_t,6> cck;
  std::array<uint8_t,19> mcs;
  uint8_t thermal;
  std::array<uint8_t,8> trim;
  std::optional<uint8_t> thermal_setting, bias_2g, bias_5g;
  bool has_erased_byte;
  bool operator==(const Path&) const = default;
};

struct Board {
  std::array<uint8_t,6> mac;
  std::array<uint8_t,2> country;
  bool country_syntax;
  uint8_t channel_plan, xtal, rfe;
  Fem fem = Fem::unknown;
  Antennas btc = Antennas::unknown;
  std::array<Path,2> paths;
  bool trim_zero_fallback;
  static constexpr bool tx_allowed = false;
  bool operator==(const Board&) const = default;
};

using Report = std::variant<Board,Failure>;
std::variant<Logical,Failure> expand(Bytes physical);
Report parse(Identity id, bool autoload, Bytes logical, Bytes phycap);
Report inspect(Identity id, bool autoload, Bytes physical, Bytes phycap);
} // namespace axlab::efuse
