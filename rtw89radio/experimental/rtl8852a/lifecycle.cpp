// SPDX-License-Identifier: GPL-2.0-only
#include "lifecycle.h"

namespace axlab {
namespace {
Error wait_idle(PcieTransport& bus, Step step) {
  // Inclusive endpoint. The budget counts simulated time, independent of host load.
  for (unsigned elapsed = 0; ; elapsed += 10) {
    uint32_t value{};
    const auto error = bus.registers().read(step.reg, value);
    if (error != Error::none) return error;
    if ((value & step.mask) == 0) return Error::none;
    if (elapsed == 100) return Error::timeout;
    bus.advance_us(10);
  }
}
} // namespace

Error DmaModel::adopt() {
  if (state_ != State::initial) return Error::invalid_state;
  if (bus_.identity() != lenovo) return Error::wrong_device;
  for (const auto& step : stop_a)
    if (static_cast<uint32_t>(step.reg) + sizeof(uint32_t) > bus_.window_size())
      return Error::small_window;
  if (!firmware_.supports_fixture(lenovo)) return Error::unsupported;
  if (auto err = power_.bind_dma(bus_); err != Error::none) return err;
  holds_token_ = true;
  state_ = State::modeled_active;
  return Error::none;
}

Error DmaModel::shutdown() {
  if (state_ == State::closed) return Error::none;
  if (state_ == State::quarantined) return failure_;
  if (state_ != State::modeled_active) return Error::invalid_state;
  state_ = State::stopping;

  if (bus_.identity() != lenovo) {
    failure_ = Error::wrong_device;
  } else {
    for (const auto step : stop_a) {
      failure_ = step.action == Action::poll ? wait_idle(bus_, step)
                                             : bus_.registers().update(step);
      if (failure_ != Error::none) break;
    }
  }
  if (failure_ == Error::none) failure_ = power_.after_idle();
  else power_.dma_failed(failure_);
  if (failure_ != Error::none) {
    // Preserve the first failure and simulated ownership. No implicit retries.
    state_ = State::quarantined;
    return failure_;
  }
  holds_token_ = false;
  state_ = State::closed;
  return Error::none;
}
} // namespace axlab
