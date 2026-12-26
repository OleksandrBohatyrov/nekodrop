// SPDX-License-Identifier: GPL-2.0-only
#include "duplex_device.h"
#include <algorithm>

namespace axlab::rings {
uint64_t DuplexDevice::start(unsigned source) {
  std::lock_guard guard(lock_);
  if (bank_ || (source != 1 && source != 7 && source != 8)) return 0;
  auto bank = std::make_unique<tx_fixture::Sender>(2);
  if (!AxDuplexBind(&gate_,&bank->pool)) return 0;
  bank_ = std::move(bank);
  source_ = source;
  rx_ = {};
  return gate_.generation;
}

std::optional<AxLease> DuplexDevice::begin(uint64_t generation, AxFlow flow,
                                           std::span<const uint8_t> bytes) {
  std::lock_guard guard(lock_);
  AxLease lease{};
  if (!AxDuplexBegin(&gate_,generation,flow,&lease)) return {};
  auto& bridge = bank_->bridge;
  if (flow == AxSending) {
    tx_ = bridge.stage_frame(source_,bytes);
    if (tx_) return lease;
  } else if (bytes.size() >= 16 && bytes.size() <= 11494) {
    const auto depth = bank_->pool.ringDepth;
    const auto index = static_cast<unsigned>(rx_.copied % depth);
    const auto address = bank_->pool.mapping.logical + 13u*depth*128u + index*11520u;
    auto descriptor = encode_bd(Queue::rxq,11498,address);
    auto bd = std::get_if<Descriptor>(&descriptor);
    AxRxTicket t{gate_.pool,gate_.epoch,gate_.session,lease.serial,13,index,
                 0xc000u | static_cast<uint32_t>(bytes.size()+4)};
    if (bd && AxRxStage(&rx_,gate_.pool,t,bd->data(),bd->size(),bytes.data(),bytes.size(),
                        bridge.shadow_.data(),AxRingBytes(depth))) return lease;
    bridge.fault();
  }
  gate_.pending[flow] = 0;
  return {};
}

std::optional<DuplexDevice::Bytes> DuplexDevice::complete(AxLease lease, Outcome outcome) {
  std::lock_guard guard(lock_);
  const auto status = static_cast<unsigned>(outcome);
  if (!AxDuplexCurrent(&gate_,lease) || status > static_cast<unsigned>(Outcome::macid_drop) ||
      (lease.flow == AxReceiving && outcome != Outcome::done)) return {};
  auto& bridge = bank_->bridge;
  std::optional<Bytes> output;
  if (lease.flow == AxSending) {
    const auto before = bridge.counts();
    output = bridge.finish_frame(*tx_,outcome);
    tx_.reset();
    // A negative RPP retires only its own TX. An incomplete pair of events is fatal.
    if (bridge.counts().released != before.released+1 ||
        bridge.counts().reports[status] != before.reports[status]+1) {
      bridge.fault();
      return {};
    }
  } else {
    auto t = rx_.pending;
    output.emplace((t.info & 0x3fffu)-4);
    if (!AxRxTake(&rx_,gate_.pool,t,bridge.shadow_.data(),AxRingBytes(bank_->pool.ringDepth),
                  output->data(),output->size())) output.reset();
  }
  if (!output && outcome == Outcome::done) {
    bridge.fault();
    return {};
  }
  gate_.pending[lease.flow] = 0;
  if (gate_.draining) {
    release();
    return {};
  }
  return output;
}

bool DuplexDevice::release() {
  if (gate_.pending[AxSending] || gate_.pending[AxReceiving]) return false;
  auto& bridge = bank_->bridge;
  auto shadow = bridge.shadow();
  if (tx_ || rx_.pending.sequence || std::any_of(shadow.begin(),shadow.end(),[](auto b){return b != 0;})) {
    bridge.fault();
    return false;
  }
  if (!bridge.stop() || !AxPoolRelease(&bank_->pool) || !AxDuplexDetach(&gate_)) return false;
  bank_.reset();
  return true;
}

bool DuplexDevice::stop(uint64_t generation) {
  std::lock_guard guard(lock_);
  return AxDuplexDrain(&gate_,generation) && release();
}

bool DuplexDevice::expire(uint64_t generation) {
  std::lock_guard guard(lock_);
  if (!gate_.draining || !AxDuplexDrain(&gate_,generation)) return false;
  if (tx_) bank_->bridge.timeout(*tx_);
  bank_->bridge.fault();
  return true;
}

bool DuplexDevice::remove(uint64_t generation) {
  std::lock_guard guard(lock_);
  if (!AxDuplexDrain(&gate_,generation)) return false;
  AxPoolRemove(&bank_->pool);
  return true;
}

AxBufferState DuplexDevice::state() const {
  std::lock_guard guard(lock_);
  return bank_ ? bank_->pool.state : AxVacant;
}
} // namespace axlab::rings
