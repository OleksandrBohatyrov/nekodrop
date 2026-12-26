// SPDX-License-Identifier: GPL-2.0-only
#include "queue_bridge.h"
#include <algorithm>

namespace axlab::rings {
bool QueueBridge::active() const {
  return epoch_ && pool_.state == AxRingOwned && pool_.epoch == epoch_ &&
         pool_.life.session.generation == session_;
}

QueueBridge::~QueueBridge() {
  if (active()) fail(); // never imply clean stop from destruction
}

Status QueueBridge::fail() {
  AxRingStop(&pool_,0,0);
  return Status::inactive;
}

Status QueueBridge::open(const void* file, uint64_t generation, unsigned depth) {
  if (epoch_) return Status::inactive;
  const auto bytes = AxRingBytes(depth);
  if (!bytes) return Status::bad_depth;
  if (pool_.state != AxAvailable) return Status::inactive;
  if (bytes > pool_.mapping.length || pool_.mapping.logical % 128) return Status::address;
  shadow_.resize(bytes);
  if (!AxRingBind(&pool_,file,generation,depth)) return Status::dependency;
  epoch_ = pool_.epoch;
  session_ = generation;
  const auto result = bank_.open(depth,pool_.mapping.logical,dual());
  if (result != Status::ok) fail();
  return result;
}

Result<Receipt> QueueBridge::record(Result<Item> item) {
  if (auto error = std::get_if<Status>(&item))
    return *error == Status::inactive ? fail() : *error;
  const auto& slot = std::get<Item>(item);
  const auto& bd = slot.descriptor;
  uint32_t offset{};
  if (!AxRingCheck(&pool_,static_cast<unsigned>(slot.ticket.queue),slot.ticket.index,
                   bd.data(),bd.size(),&offset) || offset + bd.size() > shadow_.size())
    return fail();
  std::copy(bd.begin(),bd.end(),shadow_.data()+offset);
  ++pending_;
  return Receipt{&pool_,epoch_,session_,slot.ticket,offset};
}

Result<Receipt> QueueBridge::tx(unsigned channel, unsigned bytes) {
  if (!active()) return Status::inactive;
  return record(bank_.submit(channel,bytes));
}

Result<Receipt> QueueBridge::rx(Queue queue, uint32_t info) {
  if (!active()) return Status::inactive;
  return record(bank_.arrive(queue,info));
}

Status QueueBridge::consume(Receipt receipt) {
  if (!active()) return Status::inactive;
  if (receipt.pool != &pool_ || receipt.epoch != epoch_ || receipt.session != session_)
    return Status::stale;
  uint32_t offset{};
  if (receipt.offset > shadow_.size() - 8 ||
      !AxRingCheck(&pool_,static_cast<unsigned>(receipt.ticket.queue),receipt.ticket.index,
                   shadow_.data()+receipt.offset,8,&offset) || offset != receipt.offset)
    return Status::stale;
  const auto result = bank_.consume(receipt.ticket);
  if (result == Status::inactive) return fail();
  if (result == Status::ok) {
    std::fill_n(shadow_.data()+offset,8,uint8_t{0});
    --pending_;
  }
  return result;
}

bool QueueBridge::stop() {
  if (!active()) return false;
  const bool stopped = bank_.shutdown() == Error::none;
  return AxRingStop(&pool_,pending_ == 0,stopped);
}
} // namespace axlab::rings
