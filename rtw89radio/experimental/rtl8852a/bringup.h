// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "compatibility.h"
#include "mailbox.h"
#include "rfk.h"
#include <functional>

namespace axlab::link { class Offline; }
namespace axlab::bringup {
enum class Phase { cold, starting, simulated_ready, closed, quarantined };
enum class Pass { discovery, full };
enum class Stage {
  acquire, identity, power_on, firmware, arm_stop, download, idle, prepare,
  bdram, fwcmd_only, h2c_path, fwdl_path,
  sections, wcpu, efuse, board, discovery_off, scc, queues, command,
  tx_page, reply, completion, rx, phy_rfk, ready
};
struct Point {
  Pass pass;
  Stage stage;
  bool operator==(const Point&) const = default;
};
struct Interrupt {
  Point after;
  Error reason; // access_failed, cancelled or device_lost
};
struct Boot {
  power::Scenario power;
  buffers::Scenario download;
  std::array<mailbox::Sample,3> samples;
  std::optional<unsigned> bdram_us = {};
};
struct Scenario {
  Boot discovery, full;
  Identity firmware_target; // synthetic provenance, not inferred from MFW bytes
  fw::Bytes image;
  bool autoload;
  efuse::Bytes physical, phycap;
  buffers::Scenario scc;
  unsigned depth;
  fw::Bytes ack, report, rx;
  tables::Sources sources;
  rfk::Scenario calibration;
  std::span<const rfk::Sample> readings;
  compat::Selection selection;
  compat::Source source;
  unsigned ack_delay_us = 0;
  std::optional<Interrupt> interrupt = {};
  std::function<void(Point)> observe = {}; // synchronous test interleaving
};
using Cause = std::variant<compat::Reject,Ownership,Error,fw::Error,buffers::Result,mailbox::Result,
                           efuse::Failure,rings::Status,rings::Outcome,tables::Error,rfk::Status>;
struct Failure { Point point; Cause cause; };

class Cycle {
public:
  explicit Cycle(MockPcie& bus) : bus_(bus) {}
  ~Cycle();
  Cycle(const Cycle&) = delete;
  Cycle& operator=(const Cycle&) = delete;
  bool start(const Scenario&);
  Error shutdown();
  Phase phase() const { return phase_; }
  const auto& trace() const { return trace_; }
  const auto& failure() const { return failure_; }
  Error stop_error() const { return stop_error_; }
  bool held() const { return active_ && active_->session.held(); }
  bool pending_command() const;
  bool pending_page() const;
  std::size_t chunks() const { return chunks_; }
  static constexpr bool tx_allowed = false;

private:
  friend class link::Offline;
  bool same_device() const { return bus_.instance == instance_ && bus_.identity() == lenovo; }
  rings::Bank* rx_bank() {
    return phase_ == Phase::simulated_ready && active_ && same_device()
        ? &active_->session.bank() : nullptr;
  }
  rings::Status consume_rx(size_t size);
  struct Context {
    Context(MockPcie& bus, const power::Scenario& s)
        : power(bus,s), buffers(power), session(bus,power,buffers) {}
    power::Model power;
    buffers::Simulation buffers;
    mailbox::Session session;
  };
  bool boot(const Scenario&, const Boot&);
  bool run(const Scenario&);
  bool fail(Stage, Cause);
  bool checkpoint(Stage);
  Error close_pass();
  Error finish();
  void quarantine() noexcept;
  std::function<void(Point)> observe_;
  bool owns_ = false;
  uint64_t instance_ = 0;

  MockPcie& bus_;
  std::optional<Context> active_;
  Phase phase_ = Phase::cold;
  Pass pass_ = Pass::discovery;
  std::optional<Interrupt> interrupt_;
  std::vector<Point> trace_;
  std::optional<Failure> failure_;
  Error stop_error_ = Error::none;
  std::size_t chunks_ = 0;
};
} // namespace axlab::bringup
