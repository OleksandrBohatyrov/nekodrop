// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "buffers.h"
#include <span>
#include <variant>

namespace axlab::rings {
using Descriptor = std::array<uint8_t,8>;
using Layout = std::array<uint32_t,13>;
Layout dual();
enum class Queue : unsigned { ach0 = 0, fwcmd = 12, rxq = 13, rpq = 14 };
enum class Status { ok, inactive, bad_layout, bad_depth, address, dependency,
                    bad_queue, full, empty, stale, malformed, exhausted };
template<class T> using Result = std::variant<T,Status>;
Result<Descriptor> encode_bd(Queue q, unsigned size, uint64_t address);

struct Report {
  unsigned sequence, status, qsel, macid;
  bool polluted;
};
std::optional<Report> parse_report(std::span<const uint8_t> record);

struct Ticket {
  Queue queue;
  unsigned index;
  uint64_t generation;
  bool operator==(const Ticket&) const = default;
};
struct Item {
  Ticket ticket;
  Descriptor descriptor;
  unsigned written, tag; // RXBD info for a complete synthetic buffer
};
struct Indices {
  unsigned host, device, pending;
  bool operator==(const Indices&) const = default;
};

// Owns only a symbolic DMA lifecycle. RX publish models a device arrival,
// TX publish a host submission. A ticket identifies a slot in this bank.
enum class Gate { cold, idle, prepared, ram_ready, fwcmd_only, data };
class Bank {
public:
  Bank(MockPcie& bus, power::Model& power, const buffers::Simulation& config)
      : bus_(bus), power_(power), config_(config), dma_(bus,power,fw_) {}
  Status open(unsigned depth, uint64_t base, const Layout& layout);
  Result<Item> submit(unsigned channel, unsigned bytes);
  Result<Item> arrive(Queue q, uint32_t rxbd_info);
  Status consume(Ticket ticket);
  std::optional<Indices> indices(Queue q) const;
  Error shutdown();
  bool held() const { return dma_.holds_token(); }
private:
  friend class bringup::Cycle;
  friend class TxPages;
  Gate gate_ = Gate::cold;
  Error preflight();
  Status prepare(unsigned depth);
  Error reset_ram(std::optional<unsigned> delay);
  Error enable_fwcmd();
  friend class mailbox::Session;
  // Early symbolic ownership for partial MAC init. No queue is usable yet.
  Error arm() { return dma_.adopt(); }
  struct Ring {
    unsigned producer = 0, consumer = 0;
    std::vector<std::optional<Item>> slots;
  };
  bool active() const;
  Result<Item> publish(Queue q, unsigned size, unsigned written, unsigned tag,
                       std::optional<uint64_t> page_address = {});
  MockPcie& bus_;
  power::Model& power_;
  const buffers::Simulation& config_;
  MockFirmware fw_;
  DmaModel dma_;
  std::array<Ring,15> rings_{};
  unsigned depth_ = 0;
  uint64_t base_ = 0, generation_ = 0;
};
} // namespace axlab::rings
