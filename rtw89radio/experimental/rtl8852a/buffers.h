// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "power.h"

namespace axlab::mailbox { class Session; }
namespace axlab::buffers {
enum class Mode { dlfw, scc };
struct Pool {
  uint16_t page_bytes, linked, unlinked;
  bool operator==(const Pool&) const = default;
};
struct Channel {
  uint16_t minimum, maximum, group;
  bool operator==(const Channel&) const = default;
};
struct Public {
  std::array<Channel, 13> channels;
  uint16_t group0, group1, maximum, wp_threshold;
  bool operator==(const Public&) const = default;
};
struct Profile {
  Mode mode;
  Pool wde, ple;
  // Effective quotas in core.h field order, not consecutive register indices.
  std::array<uint16_t, 4> wde_min, wde_max;
  std::array<uint16_t, 11> ple_min, ple_max;
  std::array<uint16_t, 8> preallocation;
  std::optional<Public> data; // absent for H2C-only DLFW
  bool operator==(const Profile&) const = default;
};
Profile download();
Profile single_channel();
enum class Result { ok, bad_mode, bad_layout, bad_quota, bad_flow, bad_state,
                    power_unavailable, missing_dependency, timeout, cancelled, lost };
Result validate(const Profile& profile);

enum class Step { disable, clock, layout, quotas, enable, wait_wde, wait_ple,
                  stop_flow, h2c_only, channels, public_pool, mixed,
                  enable_flow, settle, check_flow };
struct Event {
  Step step;
  unsigned start_us, end_us;
  Result result;
  bool operator==(const Event&) const = default;
};
struct Scenario {
  bool dmac_pre_enabled = false;
  bool scc_prerequisites = false; // synthetic MAC readiness, no firmware I/O
  std::optional<unsigned> wde_us, ple_us;
  std::optional<Step> cancel_at, loss_at;
};
enum class State { initial, download_ready, scc_ready, fault, discarded };

// Snapshot of a simulated transition. No transport, firmware or device access.
class Simulation {
public:
  explicit Simulation(const power::Model& power) : power_(power) {}
  State state() const { return state_; }
  bool ready_for(const power::Model& model, State required = State::scc_ready) const {
    return &power_ == &model && state_ == required;
  }
  const auto& trace() const { return trace_; }
  Result apply(const Profile&, const Scenario&);
  void discard(); // Only discard the plan, never signal hardware shutdown.
private:
  friend class mailbox::Session;
  Result apply_in_phase(const Profile&, const Scenario&, power::Phase);
  const power::Model& power_;
  State state_ = State::initial;
  unsigned now_ = 0;
  std::vector<Event> trace_;
};
} // namespace axlab::buffers
