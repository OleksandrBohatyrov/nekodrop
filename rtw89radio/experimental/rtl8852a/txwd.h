// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "rings.h"
#include "descriptors.h"

namespace axlab::rings {
enum class Outcome { done, retry_limit, lifetime, macid_drop };
struct Submission {
  Item bd;
  unsigned page;
  Page wd;
};
struct Pending {
  Ticket ticket;
  unsigned qsel, macid;
  bool reclaimed = false;
  std::optional<Outcome> outcome;
  bool overdue = false;
};
struct Counts {
  std::array<uint64_t,4> reports{};
  uint64_t released = 0, discarded = 0, overdue = 0;
};

class TxPages {
public:
  TxPages(MockPcie& bus, power::Model& power, const buffers::Simulation& config)
      : bank_(bus,power,config) {}
  Status open(unsigned depth, unsigned pages = rtl8852a::page_count);
  // The allocator supplies the WP page; the caller's Tx::page is ignored.
  Result<Submission> submit(unsigned qsel, Tx tx);
  Status reclaim(unsigned page, Ticket ticket);
  // Fixture declares its waiting budget spent. Never frees a page.
  Status timeout(unsigned page, Ticket ticket);
  // A generation is fixture provenance, never encoded in the four RPP bytes.
  Result<Outcome> report(std::span<const uint8_t> bytes,
                         std::optional<Ticket> provenance = {});
  std::optional<Pending> pending(unsigned channel, unsigned page) const;
  unsigned available(unsigned channel) const;
  const Counts& counts() const { return counts_; }
  Error shutdown();
  bool held() const { return bank_.held(); }
private:
  friend class mailbox::Session;
  friend class CompletionBridge;
  Status open_at(unsigned depth, unsigned pages, uint64_t base);
  uint64_t mapped_pages_ = 0;
  struct Slot {
    std::array<uint8_t,128> bytes{};
    std::optional<Pending> owner;
    bool reused = false;
  };
  struct Pool {
    std::vector<Slot> slots;
    std::vector<unsigned> free_ids;
    unsigned head = 0, count = 0;
  };
  void release_if_done(Pool&, unsigned page);
  Bank bank_;
  std::array<Pool,12> pools_{};
  Counts counts_;
};
} // namespace axlab::rings
