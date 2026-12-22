// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "mock.h"
#include <optional>

namespace axlab::power {
enum class Phase { cold, starting, on, bound, stopping, closed, fault, quarantined };
enum class Op { status, read, write, poll, notify };
struct Event {
  unsigned us;
  Phase phase;
  Op op;
  unsigned address, width, mask, target, before, after;
  Error result;
  bool operator==(const Event&) const = default;
};

// Synthetic inputs only. Missing acknowledgments never imply readiness.
struct Scenario {
  std::optional<unsigned> cv;
  bool pcie_ready = false, probe_done = false, firmware_ready = false;
  bool shutdown_confirmed = false;
  std::array<std::optional<unsigned>, 3> reply_us{}; // ready, ON clear, OFF clear
  size_t interrupt_at = 0; // one-based access, including each polling read
  Error interrupt = Error::access_failed;
};

class Model final : public Power {
public:
  explicit Model(MockPcie& bus, Scenario scenario)
      : bus_(bus), config_(scenario) {}
  Model(const Model&) = delete;
  Model& operator=(const Model&) = delete;

  Error start();
  Error finish_model() override;
  Phase phase() const { return phase_; }
  const auto& trace() const { return trace_; }
  const auto& bytes() const { return bytes_; }
  static Error validate(Op op, unsigned address, unsigned width, unsigned window);
  // Seed the synthetic bank before starting. Never accepts a physical pointer.
  Error seed(unsigned address, uint8_t value);

private:
  Error bind_dma(PcieTransport& bus) override;
  Error after_idle() override;
  void dma_failed(Error error) override;
  Error run(bool on);
  Error fail(Error error);
  Error access(Op op, unsigned address, unsigned mask, unsigned target,
               bool reply = false);
  MockPcie& bus_;
  const Scenario config_;
  Phase phase_ = Phase::cold;
  Error failure_ = Error::none;
  std::array<uint8_t, 0x3f4> bytes_{};
  std::vector<Event> trace_;
};
} // namespace axlab::power
