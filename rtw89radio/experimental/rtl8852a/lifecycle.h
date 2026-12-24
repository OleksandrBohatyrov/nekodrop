// SPDX-License-Identifier: GPL-2.0-only
// RTL8852A PCIe fields derived from Realtek Corporation's Linux rtw89 (2020-2021).
#pragma once

#include "chip.h"
#include <array>

namespace axlab {

enum class Action { set, clear, poll };
struct Step {
  Action action;
  Reg reg;
  uint32_t mask;
  bool operator==(const Step&) const = default;
};

// Synthetic composition of v6.18 pci.c helpers, not a hardware power-off script.
inline constexpr std::array stop_a{
    Step{Action::set, Reg::stop1, 1u << 19}, // WP
    Step{Action::set, Reg::stop1, 1u << 20}, // PCIe I/O
    Step{Action::clear, Reg::init, (1u << 13) | (1u << 11)},
    Step{Action::set, Reg::stop1, rtl8852a::tx_group1},
    Step{Action::set, Reg::stop2, rtl8852a::tx_group2},
    Step{Action::poll, Reg::busy1, rtl8852a::tx_group1},
    Step{Action::poll, Reg::busy2, rtl8852a::tx_group2},
    Step{Action::poll, Reg::busy1, rtl8852a::rx_queues},
};

enum class Error { none, wrong_device, small_window, unsupported, invalid_state,
                   device_lost, access_failed, timeout, power_failed,
                   cancelled, bad_width, missing_dependency, unknown_cv };
enum class State { initial, modeled_active, stopping, closed, quarantined };

struct Registers {
  virtual ~Registers() = default;
  virtual Error update(Step change) = 0;
  virtual Error read(Reg reg, uint32_t& value) = 0;
};

struct PcieTransport {
  virtual ~PcieTransport() = default;
  virtual Identity identity() const = 0;
  virtual uint32_t window_size() const = 0;
  virtual Registers& registers() = 0;
  virtual void advance_us(unsigned delta) = 0;
};

struct Power {
  virtual ~Power() = default;
  virtual Error finish_model() = 0;
private:
  friend class DmaModel;
  virtual Error bind_dma(PcieTransport&) { return Error::none; }
  virtual Error after_idle() { return finish_model(); }
  virtual void dma_failed(Error) {}
};
struct Firmware {
  virtual ~Firmware() = default;
  // Metadata only. No path, bytes, upload or activation interface.
  virtual bool supports_fixture(Identity id) const = 0;
};

class DmaModel {
public:
  DmaModel(PcieTransport& bus, Power& power, const Firmware& firmware)
      : bus_(bus), power_(power), firmware_(firmware) {}
  DmaModel(const DmaModel&) = delete;
  DmaModel& operator=(const DmaModel&) = delete;

  // Adopt a synthetic "already running" fixture, never start a radio.
  Error adopt();
  Error preflight();
  Error shutdown();
  State state() const { return state_; }
  bool holds_token() const { return holds_token_; }

private:
  PcieTransport& bus_;
  Power& power_;
  const Firmware& firmware_;
  State state_ = State::initial;
  bool holds_token_ = false;
  Error failure_ = Error::none;
};

} // namespace axlab
