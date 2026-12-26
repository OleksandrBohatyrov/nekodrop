// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "duplex.h"
#include "rx_path.h"
#include "tx_fixture.h"
#include <memory>
#include <mutex>

namespace axlab::rings {
// User-mode fixture. In-flight ownership spans calls, memory access never spans locks.
class DuplexDevice {
public:
  using Bytes = std::vector<uint8_t>;
  uint64_t start(unsigned source = 1);
  std::optional<AxLease> begin(uint64_t generation, AxFlow flow, std::span<const uint8_t> bytes);
  std::optional<Bytes> complete(AxLease lease, Outcome outcome = Outcome::done);
  bool stop(uint64_t generation);
  bool expire(uint64_t generation);
  bool remove(uint64_t generation);
  AxBufferState state() const;
private:
  mutable std::mutex lock_;
  AxDuplex gate_{};
  unsigned source_ = 0;
  std::unique_ptr<tx_fixture::Sender> bank_;
  std::optional<Work> tx_;
  AxRxPath rx_{};
  bool release();
};
} // namespace axlab::rings
