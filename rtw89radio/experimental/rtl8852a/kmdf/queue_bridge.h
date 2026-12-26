// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "queue_plan.h"
#include "../rings.h"

namespace axlab::rings {
// Single-use bridge. The pool and model dependencies outlive the bridge.
// Only plain descriptor bytes are placed in the host-side shadow allocation.
struct Receipt {
  const AxPool* pool; // local identity only, never serialized
  uint64_t epoch, session;
  Ticket ticket;
  uint32_t offset;
};

class QueueBridge {
public:
  QueueBridge(AxPool& pool, MockPcie& bus, power::Model& power,
              const buffers::Simulation& config)
      : pool_(pool), bank_(bus,power,config) {}
  ~QueueBridge();
  Status open(const void* file, uint64_t generation, unsigned depth);
  Result<Receipt> tx(unsigned channel, unsigned bytes);
  Result<Receipt> rx(Queue queue, uint32_t info);
  Status consume(Receipt receipt);
  bool stop();
  std::span<const uint8_t> shadow() const { return shadow_; }
private:
  bool active() const;
  Status fail();
  Result<Receipt> record(Result<Item> item);
  AxPool& pool_;
  Bank bank_;
  std::vector<uint8_t> shadow_;
  uint64_t epoch_ = 0, session_ = 0;
  unsigned pending_ = 0;
};
} // namespace axlab::rings
