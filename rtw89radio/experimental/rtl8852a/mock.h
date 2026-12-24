// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "lifecycle.h"

#include <cstddef>
#include <atomic>
#include <map>
#include <vector>

namespace axlab {

namespace bringup { class Cycle; }
enum class Ownership { free, occupied, quarantined };

struct MockPcie final : PcieTransport, Registers {
  Identity id = lenovo;
  uint64_t instance = 0; // absent unless explicitly attached by a Cycle fixture
  uint32_t bytes = 0x1320; // just enough for the finite register model
  std::map<Reg, uint32_t> words;
  std::map<Reg, unsigned> clear_at_us;
  unsigned now = 0;
  struct Event {
    unsigned time;
    Step step;
    uint32_t value;
    Error result;
  };
  std::vector<Event> log;
  std::size_t fail_on = 0; // one-based, zero disables injection
  Error fault = Error::device_lost;

  Identity identity() const override { return id; }
  uint32_t window_size() const override { return bytes; }
  Registers& registers() override { return *this; }
  void advance_us(unsigned delta) override { now += delta; }

  Error update(Step change) override {
    if (change.action == Action::poll) return Error::unsupported;
    uint32_t ignored{};
    return apply(change, ignored);
  }

  Error read(Reg reg, uint32_t& value) override {
    return apply({Action::poll, reg, 0}, value);
  }

  Ownership ownership() const { return owner_.load(); }

private:
  friend class bringup::Cycle;
  // The object, not its mutable PCI tuple, identifies one synthetic device.
  std::atomic<Ownership> owner_{Ownership::free};
  Error apply(Step step, uint32_t& value) {
    Error status = Error::none;
    if (static_cast<uint32_t>(step.reg) + sizeof(uint32_t) > bytes)
      status = Error::small_window;
    else if (log.size() + 1 == fail_on)
      status = fault;
    if (status == Error::none) {
      auto& word = words[step.reg];
      if (step.action == Action::set) word |= step.mask;
      if (step.action == Action::clear) word &= ~step.mask;
      const auto it = clear_at_us.find(step.reg);
      if (it != clear_at_us.end() && now >= it->second) word = 0;
      value = word;
    }
    log.push_back({now, step, value, status});
    return status;
  }
};

struct MockPower final : Power {
  unsigned calls = 0;
  Error result = Error::none;
  Error finish_model() override {
    ++calls;
    return result;
  }
};
struct MockFirmware final : Firmware {
  bool supported = true;
  bool supports_fixture(Identity id) const override { return supported && id == lenovo; }
};
} // namespace axlab
