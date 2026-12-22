// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "efuse.h"
#include <cstddef>
#include <vector>

namespace axlab::tables {
enum class Kind { bb, radio_a, radio_b, nctl };
enum class Match { flat, exact, any_cv, max_cv, any_rfe };
enum class Op { record, delay_us, bypass };
enum class Error { board, cut, wrong_table, size, no_target, syntax, unmatched,
                   range, rf_capacity, empty, nctl_timeout };
struct Pair { uint32_t addr, data; };
struct Table { Kind kind; std::span<const Pair> rows; };
struct Source {
  Table builtin;
  std::optional<Table> firmware = {}; // injected decoded rows only
};
struct Event {
  Op op;
  uint32_t addr, value;
  bool operator==(const Event&) const = default;
};
struct Trace {
  Kind kind;
  bool override_used;
  Match match = Match::flat;
  uint32_t target = 0;
  std::vector<Event> events;
  std::size_t records = 0;
  uint64_t elapsed_us = 0;
};
struct Plan {
  std::array<Trace,4> traces;
  unsigned nctl_wait_us;
  static constexpr bool tx_allowed = false;
};
using Sources = std::array<Source,4>;
using Result = std::variant<Plan,Error>;
// Time at which a simulated NCTL poll can first observe ready.
Result simulate(const efuse::Report&, std::optional<unsigned> cv, const Sources&,
                std::optional<unsigned> nctl_ready_us);
} // namespace axlab::tables
