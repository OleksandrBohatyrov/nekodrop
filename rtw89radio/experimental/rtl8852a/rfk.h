// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "tables.h"

namespace axlab::rfk {
enum class Phase { init, channel };
enum class Step {
  rck, addck, msbk_i, msbk_q, dadck_i, dadck_q, wait_rx, rx_dck,
  lok, tx_iq, rx_narrow, rx_group, tssi, pre_tx_omitted, dpk_bypass,
  dpk_rx_dck, dpk_sync, dpk_idl
};
enum class Status {
  ok, unsupported_lck, dependency, unknown_pa, incomplete_trim, channel,
  missing_sample, malformed, timeout, failed, cancelled, lost, sync_failed
};
enum class Signal { ready, failed, cancelled, lost };
enum class Snapshot { unused, held, restored, quarantined };
struct Sample {
  unsigned delay_us = 0;
  Signal signal = Signal::ready;
};
struct Sync {
  unsigned dc_i, dc_q, correlation; // raw 12, 12 and 8 bits
};
struct Scenario {
  unsigned channel;
  std::optional<unsigned> cv, nctl_us;
  bool request_lck = false;
  bool synthetic_internal_pa = false; // only for an unclassified FEM
  std::array<std::optional<Sync>,2> sync{};
};
struct Correction {
  int cck, ofdm;
  unsigned trim_group;
  bool interpolated, trim_default;
  bool operator==(const Correction&) const = default;
};
std::optional<Correction> correction(const efuse::Path&, unsigned channel);
struct Event {
  Phase phase;
  Step step;
  unsigned path; // A=0, B=1, both=2
  unsigned attempt;
  uint64_t time_us;
  Status status;
  bool operator==(const Event&) const = default;
};
struct Result {
  Status status = Status::ok;
  std::optional<tables::Error> dependency;
  std::vector<Event> trace;
  uint64_t elapsed_us = 0;
  std::size_t consumed = 0;
  std::array<Snapshot,2> iqk{};
  Snapshot dpk = Snapshot::unused;
  std::optional<std::array<Correction,2>> corrections;
  static constexpr bool tx_allowed = false;
};
Result simulate(const efuse::Report&, const tables::Sources&, const Scenario&,
                std::span<const Sample>);
} // namespace axlab::rfk
