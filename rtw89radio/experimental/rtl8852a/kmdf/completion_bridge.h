// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "completion.h"
#include "../txwd.h"

namespace axlab::rings {
struct Work {
  const AxPool* pool;
  uint64_t epoch, session;
  Ticket ticket;
  unsigned page;
  uint32_t offset;
};

class CompletionBridge {
public:
  CompletionBridge(AxPool& p, MockPcie& bus, power::Model& power,
                   const buffers::Simulation& config) : pool_(p), pages_(bus,power,config) {}
  ~CompletionBridge();
  Status open(const void* file, uint64_t generation, unsigned depth, unsigned pages);
  Result<Work> submit(unsigned qsel, Tx tx);
  std::optional<std::vector<uint8_t>> loopback(unsigned source, std::span<const uint8_t>,
                                               std::optional<Outcome> outcome = Outcome::done);
  bool notify(const Work&, unsigned kind, std::span<const uint8_t> report = {});
  unsigned service(unsigned budget);
  Status timeout(const Work&);
  bool stop();
  const auto& counts() const { return pages_.counts(); }
  const auto& irq() const { return irq_; }
  unsigned rejected() const { return rejected_; }
  std::span<const uint8_t> shadow() const { return shadow_; }
private:
  friend class DuplexDevice;
  std::optional<Work> stage_frame(unsigned source, std::span<const uint8_t>);
  std::optional<std::vector<uint8_t>> finish_frame(const Work&, std::optional<Outcome>);
  bool active() const;
  bool current(const Work&) const;
  void fault();
  AxPool& pool_;
  TxPages pages_;
  AxIrq irq_{};
  std::vector<uint8_t> shadow_;
  uint64_t epoch_ = 0, session_ = 0, submitted_ = 0;
  unsigned pageCount_ = 0, rejected_ = 0;
};
} // namespace axlab::rings
