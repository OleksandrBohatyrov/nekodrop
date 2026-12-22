// SPDX-License-Identifier: GPL-2.0-only
// Copyright(c) 2019-2020 Realtek Corporation
// Adapted from Linux v6.18 rtw89/rtw8852a.c and rtw8852a_rfk.c.
// See docs/rtl8852ae/RFK_ARCHITECTURE.md for model boundaries.
#include "rfk.h"

namespace axlab::rfk {
namespace {
int signed_byte(uint8_t v) { return v < 128 ? int(v) : int(v)-256; }

Status quality(const std::optional<Sync>& s) {
  if (!s) return Status::missing_sample;
  if (s->dc_i > 4095 || s->dc_q > 4095 || s->correlation > 255)
    return Status::malformed;
  auto magnitude = [](unsigned v) { return v < 2048 ? v : 4096-v; };
  if (magnitude(s->dc_i) > 200 || magnitude(s->dc_q) > 200 || s->correlation < 170)
    return Status::sync_failed;
  return Status::ok;
}

struct Run {
  const Scenario& cfg;
  std::span<const Sample> samples;
  Result result{};
  Phase phase = Phase::init;

  bool record(Step step, unsigned path, Status status = Status::ok,
              unsigned attempt = 1) {
    result.trace.push_back({phase,step,path,attempt,result.elapsed_us,status});
    result.status = status;
    return status == Status::ok;
  }

  bool poll(Step step, unsigned path, unsigned budget, unsigned tick = 1,
            unsigned attempt = 1) {
    Status status = Status::missing_sample;
    if (result.consumed < samples.size()) {
      const auto s = samples[result.consumed++];
      if (s.delay_us > budget) {
        result.elapsed_us += budget;
        status = Status::timeout;
      } else {
        result.elapsed_us += ((s.delay_us+tick-1)/tick)*tick;
        switch (s.signal) {
        case Signal::ready:
          status = step == Step::dpk_sync ? quality(cfg.sync[path]) : Status::ok;
          break;
        case Signal::failed: status = Status::failed; break;
        case Signal::cancelled: status = Status::cancelled; break;
        case Signal::lost: status = Status::lost; break;
        default: status = Status::malformed; break;
        }
      }
    }
    return record(step,path,status,attempt);
  }

  bool wait_rx() {
    return poll(Step::wait_rx,0,5000,2) && poll(Step::wait_rx,1,5000,2);
  }

  void dck(Step step, unsigned path) {
    result.elapsed_us += 600;
    record(step,path);
  }

  bool rx_dck() {
    if (!wait_rx()) return false;
    dck(Step::rx_dck,0);
    dck(Step::rx_dck,1);
    return true;
  }

  bool init() {
    for (unsigned p=0; p<2; ++p)
      if (!poll(Step::rck,p,20,2)) return false;
    for (unsigned p=0; p<2; ++p)
      if (!poll(Step::addck,p,10000)) return false;
    for (unsigned p=0; p<2; ++p)
      for (auto s : {Step::msbk_i,Step::msbk_q,Step::dadck_i,Step::dadck_q})
        if (!poll(s,p,10000)) return false;
    return rx_dck();
  }

  // Only ownership is simulated. Never claim restoration after device loss.
  struct Backup {
    Snapshot& state;
    const Status& status;
    Backup(Snapshot& slot, const Status& current) : state(slot), status(current) {
      state = Snapshot::held;
    }
    ~Backup() {
      state = status == Status::lost ? Snapshot::quarantined : Snapshot::restored;
    }
  };

  bool iqk() {
    if (!wait_rx()) return false;
    for (unsigned p=0; p<2; ++p) {
      Backup backup(result.iqk[p],result.status);
      for (unsigned n=1; n<=3; ++n) {
        if (poll(Step::lok,p,8200,1,n)) break;
        if (result.status != Status::failed || n == 3) return false;
      }
      if (!poll(Step::tx_iq,p,8200) ||
          !poll(cfg.channel <= 14 ? Step::rx_narrow : Step::rx_group,p,8200))
        return false;
    }
    return true;
  }

  bool channel(bool external) {
    phase = Phase::channel;
    if (!rx_dck() || !iqk()) return false;
    record(Step::tssi,0);
    record(Step::tssi,1);
    record(Step::pre_tx_omitted,2);
    if (!wait_rx()) return false;
    if (external) {
      record(Step::dpk_bypass,0);
      return record(Step::dpk_bypass,1);
    }
    Backup backup(result.dpk,result.status);
    for (unsigned p=0; p<2; ++p) {
      dck(Step::dpk_rx_dck,p);
      if (!poll(Step::dpk_sync,p,20000,10) || !poll(Step::dpk_idl,p,20000,10))
        return false;
    }
    return true;
  }
};
} // namespace

std::optional<Correction> correction(const efuse::Path& path, unsigned ch) {
  if (path.has_erased_byte) return {};
  unsigned cck = 0, mcs = 0, trim = 0;
  bool average = false;
  if (ch >= 1 && ch <= 14) {
    cck = ch <= 2 ? 0 : ch <= 5 ? 1 : ch <= 8 ? 2 : ch <= 11 ? 3 : ch <= 13 ? 4 : 5;
    mcs = ch == 14 ? 4 : cck;
    trim = ch <= 8 ? 0 : 1;
  } else {
    unsigned start;
    if (ch >= 36 && ch <= 64) start = 36;
    else if (ch >= 100 && ch <= 144) start = 100;
    else if (ch >= 149 && ch <= 177) start = 149;
    else return {};
    const auto offset = ch-start;
    mcs = (start == 36 ? 5u : start == 100 ? 9u : 15u) + offset/8;
    average = offset%8 >= 5;
    // Linux defaults to trim group zero in gaps between its 5 GHz ranges.
    if (start == 149) trim = 7;
    else if (offset%16 <= 12) trim = (start == 36 ? 2u : 4u) + offset/16;
  }
  int de = signed_byte(path.mcs[mcs]);
  if (average) de = (de + signed_byte(path.mcs[mcs+1])) / 2;
  const auto delta = signed_byte(path.trim[trim]);
  return Correction{signed_byte(path.cck[cck])+delta,de+delta,trim,average,
                    ch > 14 && trim == 0};
}

Result simulate(const efuse::Report& report, const tables::Sources& sources,
                const Scenario& cfg, std::span<const Sample> samples) {
  Run run{cfg,samples};
  auto& r = run.result;
  if (cfg.request_lck) {
    r.status = Status::unsupported_lck;
    return r;
  }
  const auto plan = tables::simulate(report,cfg.cv,sources,cfg.nctl_us);
  if (auto e = std::get_if<tables::Error>(&plan)) {
    r.dependency = *e;
    r.status = Status::dependency;
    return r;
  }
  const auto& board = std::get<efuse::Board>(report);
  if (board.fem == efuse::Fem::unknown && !cfg.synthetic_internal_pa) {
    r.status = Status::unknown_pa;
    return r;
  }
  const bool external = board.fem == efuse::Fem::external_both ||
      (board.fem == efuse::Fem::external_5g && cfg.channel > 14);
  std::array<Correction,2> de{};
  for (unsigned p=0; p<2; ++p) {
    if (board.paths[p].has_erased_byte || board.trim_zero_fallback) {
      r.status = Status::incomplete_trim;
      return r;
    }
    auto value = correction(board.paths[p],cfg.channel);
    if (!value) {
      r.status = Status::channel;
      return r;
    }
    de[p] = *value;
  }
  if (run.init() && run.channel(external)) r.corrections = de;
  return r;
}
} // namespace axlab::rfk
