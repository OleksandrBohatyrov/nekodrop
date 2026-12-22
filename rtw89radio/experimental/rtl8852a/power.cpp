// SPDX-License-Identifier: GPL-2.0-only
// Copyright(c) 2019-2020 Realtek Corporation
// PCIe subset adapted from Linux v6.18 rtw89/rtw8852a.c:166-394,
// mac.c:1229-1307,1461-1515 and reg.h:155-161,313-315.
#include "power.h"
#include <span>

namespace axlab::power {
namespace {
struct Command {
  unsigned address, mask, value;
  unsigned cuts = 0xff;
  int poll = -1;
};
constexpr Command up[] = {
  {0xc6,0x40,0x40,2}, // CBV only
  {5,0x18,0}, {5,0x80,0}, {5,4,0}, {6,2,2,255,0},
  {6,1,1}, {5,1,1}, {5,1,0,255,1},
  {0x88,1,1}, {0x88,1,0}, {0x88,1,1}, {0x88,1,0}, {0x88,1,1},
  {0x83,0x40,0}, {0x80,0x20,0x20}, {0x24,0x1f,0},
  {0x2a0,2,2}, {0x2a2,0xe0,0}, {0x71,0x10,0},
  {0x10,4,4,1}, {0x2a0,0xc0,0,1} // CAV only
};
constexpr Command down[] = {
  {0x2f0,255,0}, {0x2f1,255,0}, {6,1,1}, {2,3,0}, {0x82,3,0},
  {5,2,2}, {5,2,0,255,2}, {0x91,1,0}, {0x92,16,16}, {5,4,4}
};
} // namespace

Error Model::validate(Op op, unsigned a, unsigned width, unsigned window) {
  if ((op == Op::status) != (a == 0x3f0) || width != (op == Op::status ? 4u : 1u))
    return Error::bad_width;
  if (a > window || width > window - a || a > 0x3f3 || width > 0x3f4 - a)
    return Error::small_window;
  return Error::none;
}

Error Model::seed(unsigned address, uint8_t value) {
  if (phase_ != Phase::cold) return Error::invalid_state;
  if (address >= bytes_.size()) return Error::small_window;
  bytes_[address] = value;
  return Error::none;
}

Error Model::access(Op op, unsigned a, unsigned mask, unsigned target, bool reply) {
  const unsigned width = op == Op::status ? 4 : 1;
  Error error = validate(op, a, width, bus_.bytes);
  if (bus_.identity() != lenovo) error = Error::wrong_device;
  if (config_.interrupt_at == trace_.size()+1 && config_.interrupt != Error::none)
    error = config_.interrupt;
  unsigned before = 0, after = 0;
  if (error == Error::none) {
    for (unsigned i = 0; i < width; ++i)
      before |= unsigned(bytes_[a+i]) << (8*i);
    after = before;
    // A reply is an external fixture event, never a write by the polling code.
    if (reply || op == Op::write || op == Op::notify) {
      after = (before & ~mask) | (target & mask);
      bytes_[a] = static_cast<uint8_t>(after);
    }
    if (op == Op::status && phase_ == Phase::starting && (before & mask) == target)
      error = Error::invalid_state;
  }
  trace_.push_back({bus_.now, phase_, op, a, width, mask, target, before, after, error});
  return error;
}

Error Model::run(bool on) {
  auto err = access(Op::status, 0x3f0, 0x300, 0x100);
  if (err != Error::none) return err;
  const auto commands = on ? std::span<const Command>(up) : std::span<const Command>(down);
  for (const auto& c : commands) {
    if (!(c.cuts & (1u << *config_.cv))) continue;
    if (c.poll < 0) {
      for (auto op : {Op::read, Op::write}) {
        err = access(op, c.address, c.mask, c.value);
        if (err != Error::none) return err;
      }
      continue;
    }
    const auto reply = config_.reply_us[c.poll];
    for (unsigned elapsed = 0; ; elapsed += 1000) {
      err = access(Op::poll, c.address, c.mask, c.value, reply && elapsed >= *reply);
      if (err != Error::none) return err;
      if ((trace_.back().after & c.mask) == c.value) break;
      if (elapsed == 2000000) {
        trace_.back().result = Error::timeout;
        return Error::timeout;
      }
      bus_.advance_us(1000);
    }
  }
  return access(Op::notify, 0xaf, 255, on ? 0x81 : 0x80);
}

Error Model::fail(Error error) {
  failure_ = error;
  phase_ = phase_ == Phase::starting ? Phase::fault : Phase::quarantined;
  return error;
}

Error Model::start() {
  if (phase_ != Phase::cold) return Error::invalid_state;
  phase_ = Phase::starting;
  if (bus_.identity() != lenovo) return fail(Error::wrong_device);
  if (!config_.cv) return fail(Error::unknown_cv);
  if (*config_.cv >= 6 || config_.firmware_ready) return fail(Error::unsupported);
  if (!config_.pcie_ready || !config_.probe_done) return fail(Error::missing_dependency);
  const auto snapshot = bytes_;
  if (auto err = run(true); err != Error::none) {
    bytes_ = snapshot; // Discard partial fixture changes, never claim a physical rollback.
    return fail(err);
  }
  phase_ = Phase::on;
  return Error::none;
}

Error Model::bind_dma(PcieTransport& bus) {
  if (&bus != &bus_ || phase_ != Phase::on) return Error::invalid_state;
  phase_ = Phase::bound;
  return Error::none;
}

void Model::dma_failed(Error error) { fail(error); }

Error Model::after_idle() {
  if (phase_ != Phase::bound) return fail(Error::invalid_state);
  phase_ = Phase::on;
  return finish_model();
}

Error Model::finish_model() {
  if (phase_ == Phase::closed) return Error::none;
  if (phase_ == Phase::fault || phase_ == Phase::quarantined) return failure_;
  if (phase_ != Phase::on) return Error::invalid_state;
  phase_ = Phase::stopping;
  if (auto err = run(false); err != Error::none) return fail(err);
  if (!config_.shutdown_confirmed) return fail(Error::missing_dependency);
  phase_ = Phase::closed;
  return Error::none;
}
} // namespace axlab::power
