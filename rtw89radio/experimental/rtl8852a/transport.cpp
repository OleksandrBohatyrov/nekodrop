// SPDX-License-Identifier: GPL-2.0-only
#include "transport.h"

namespace axlab::transport {
Owner::Owner(Lab& lab, const Resources& r, Faults faults) : lab_(lab), buffer_(r.buffer) {
  if (r.id != lenovo || !r.instance || buffer_.origin != Origin::device_logical ||
      !buffer_.bytes || buffer_.base >= rtl8852a::address_limit ||
      buffer_.bytes > rtl8852a::address_limit - buffer_.base) return;

  const Window* selected = nullptr;
  for (const auto& w : r.windows) {
    if (w.bar != 2) continue;
    if (selected || !w.memory || w.bytes > UINT32_MAX || !w.bytes ||
        w.bytes - 1 > UINT64_MAX - w.translated || w.translated % 4) return;
    selected = &w;
  }
  if (!selected) return;
  for (auto step : stop_a) {
    if (uint64_t(step.reg) + sizeof(uint32_t) > selected->bytes) return;
  }
  for (const auto& w : r.windows) {
    if (&w == selected || !w.memory) continue;
    if (!w.bytes || w.bytes - 1 > UINT64_MAX - w.translated ||
        (w.translated <= selected->translated + (selected->bytes - 1) &&
         selected->translated <= w.translated + (w.bytes - 1))) return;
  }

  bus_.bytes = static_cast<uint32_t>(selected->bytes);
  bus_.instance = r.instance;
  bus_.words[Reg::busy1] = faults.busy;
  bus_.fail_on = faults.lost_at;
  power_.result = faults.finish;
  lease_.instance = r.instance;
  phase_ = Phase::available;
}

std::optional<Lease> Owner::open(uint64_t expected) {
  if (phase_ != Phase::available || expected != lease_.instance ||
      lab_.generation_ == UINT64_MAX ||
      !lab_.held_.emplace(expected, lab_.generation_ + 1).second) return {};
  lease_.generation = ++lab_.generation_;
  dma_.emplace(bus_, power_, firmware_);
  primary_ = dma_->adopt();
  if (primary_ != Error::none) {
    lab_.held_.erase(expected);
    phase_ = Phase::rejected;
    return {};
  }
  phase_ = Phase::active;
  primary_ = dma_->preflight();
  if (primary_ != Error::none) {
    if (primary_ == Error::device_lost) revoke();
    else stop(Phase::retired);
    return {};
  }
  return lease_;
}

std::optional<Pending> Owner::rx(Lease l, uint64_t offset, unsigned bytes) {
  if (!current(l) || pending_ || sequence_ == UINT64_MAX ||
      offset >= buffer_.bytes || bytes > buffer_.bytes - offset) return {};
  const auto bd = rings::encode_bd(rings::Queue::rxq, bytes, buffer_.base + offset);
  const auto* encoded = std::get_if<rings::Descriptor>(&bd);
  if (!encoded) return {};
  pending_ = true;
  return Pending{l, ++sequence_, *encoded};
}

bool Owner::complete(Lease l, uint64_t sequence) {
  if (!current(l) || !pending_ || sequence != sequence_) return false;
  pending_ = false;
  return true;
}

bool Owner::stop(Phase next) {
  pending_ = false;
  phase_ = Phase::quarantined;
  cleanup_ = dma_->shutdown();
  if (cleanup_ != Error::none) return false;
  lab_.held_.erase(lease_.instance);
  phase_ = next;
  return true;
}

bool Owner::close(Lease l) {
  return current(l) && stop(Phase::available);
}

void Owner::d0_exit() {
  if (phase_ == Phase::active) stop(Phase::retired);
  else if (phase_ == Phase::available) phase_ = Phase::retired;
}

void Owner::revoke() {
  if (phase_ == Phase::active) {
    pending_ = false;
    primary_ = Error::device_lost;
    phase_ = Phase::quarantined; // Never poll revoked resources.
  } else if (phase_ == Phase::available) phase_ = Phase::retired;
}
} // namespace axlab::transport
