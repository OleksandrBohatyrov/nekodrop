// SPDX-License-Identifier: GPL-2.0-only
// Copyright(c) 2019-2020 Realtek Corporation
// RTL8852A PCIe profiles adapted from Linux v6.18 rtw89/rtw8852a.c:20-65,
// mac.c:1647-1748,2020-2055,2116-2184,2345-2365,3997-4016.
#include "buffers.h"
#include <numeric>
#include <span>

namespace axlab::buffers {
namespace {
constexpr std::array<uint16_t, 8> prec{2,40,0,0,1,0,0,0};
constexpr std::array<uint16_t, 4> scc_wde{3792,196,0,107};
constexpr std::array<uint16_t, 11> boot_ple{0,0,16,48};
uint64_t bytes(Pool p) {
  return uint64_t{p.page_bytes} * (uint64_t{p.linked} + p.unlinked);
}
} // namespace

Profile download() {
  // wde_quota_cfg_ax substitutes only the WCPU minimum from the external mode.
  return {Mode::dlfw, {64,0,4096}, {128,64,1472},
          {0,scc_wde[1],0,0}, {}, boot_ple, boot_ple, prec, std::nullopt};
}

Profile single_channel() {
  Public pub{{},1896,1896,3792,0};
  for (unsigned i = 0; i < 12; ++i) {
    const bool management = i == 8 || i == 10;
    const bool second = (i >= 4 && i < 8) || i >= 10;
    pub.channels[i] = Channel{uint16_t(management ? 32 : 128),1896,uint16_t(second)};
  }
  pub.channels[12] = {40,0,0};
  return {Mode::scc, {64,4095,1}, {128,1520,16}, scc_wde, scc_wde,
          {264,0,16,20,26,13,356,0,32,40,8},
          {264,0,32,20,64,13,1101,0,64,128,120}, prec, pub};
}

Result validate(const Profile& p) {
  if (p.mode != Mode::dlfw && p.mode != Mode::scc) return Result::bad_mode;
  const auto ref = p.mode == Mode::dlfw ? download() : single_channel();
  if (bytes(p.wde) + bytes(p.ple) != 458752 || p.wde != ref.wde || p.ple != ref.ple)
    return Result::bad_layout;
  if (std::accumulate(p.ple_min.begin(), p.ple_min.end(), 0u) > p.ple.linked ||
      p.ple_min != ref.ple_min || p.ple_max != ref.ple_max ||
      p.wde_min != ref.wde_min || p.wde_max != ref.wde_max)
    return Result::bad_quota;
  if (p.data) {
    const auto& pub = *p.data;
    if (pub.group0 + pub.group1 != pub.maximum) return Result::bad_flow;
    for (unsigned i = 0; i < 12; ++i) {
      auto ch = pub.channels[i];
      if ((ch.minimum && ch.minimum < p.preallocation[0]) ||
          ch.maximum > pub.maximum || ch.group > 1) return Result::bad_flow;
    }
  }
  // This prototype accepts only the pinned profiles, not arbitrary tuning.
  if (p.data != ref.data || p.preallocation != ref.preallocation) return Result::bad_flow;
  return Result::ok;
}

Result Simulation::apply(const Profile& p, const Scenario& s) {
  return apply_in_phase(p,s,power::Phase::on);
}

Result Simulation::apply_in_phase(const Profile& p, const Scenario& s, power::Phase required) {
  using enum Step;
  constexpr Step boot[]{disable,clock,layout,quotas,enable,wait_wde,wait_ple,
                        stop_flow,h2c_only};
  constexpr Step normal[]{disable,clock,layout,quotas,enable,wait_wde,wait_ple,
                          stop_flow,channels,public_pool,mixed,enable_flow,
                          settle,check_flow};
  if (auto result = validate(p); result != Result::ok) return result;
  const bool first = p.mode == Mode::dlfw;
  if (state_ != (first ? State::initial : State::download_ready)) return Result::bad_state;
  if (power_.phase() != required) return Result::power_unavailable;
  if (!s.dmac_pre_enabled || (!first && !s.scc_prerequisites))
    return Result::missing_dependency;

  const auto plan = first ? std::span<const Step>(boot) : std::span<const Step>(normal);
  for (auto step : plan) {
    const auto start = now_;
    auto result = Result::ok;
    if (s.loss_at == step) result = Result::lost;
    else if (s.cancel_at == step) result = Result::cancelled;
    else if (step == wait_wde || step == wait_ple) {
      // Equivalent to sampling a monotonic synthetic ready flag every microsecond.
      const auto delay = step == wait_wde ? s.wde_us : s.ple_us;
      if (!delay || *delay > 2000) {
        now_ += 2000;
        result = Result::timeout;
      } else {
        now_ += *delay;
      }
    } else if (step == settle) {
      now_ += 10;
    }
    trace_.push_back({step,start,now_,result});
    if (result != Result::ok) {
      state_ = State::fault;
      return result;
    }
  }
  state_ = first ? State::download_ready : State::scc_ready;
  return Result::ok;
}

void Simulation::discard() { state_ = State::discarded; }
} // namespace axlab::buffers
