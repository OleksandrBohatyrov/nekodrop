// SPDX-License-Identifier: GPL-2.0-only
// Copyright(c) 2019-2021 Realtek Corporation
// Adapted from Linux v6.18 rtw89/pci.c:460-619,3508-3541,
// pci.h:1688-1718 and core.c:702-738. Synthetic addresses only.
#include "txwd.h"
#include <algorithm>
#include <numeric>

namespace axlab::rings {
namespace {
std::optional<unsigned> channel(unsigned qsel) {
  if (qsel < 16) return qsel % 4;
  switch (qsel) {
    case 0x11: return 9;
    case 0x12: return 8;
    case 0x19: return 11;
    case 0x1a: return 10;
    default: return std::nullopt;
  }
}
}

Status TxPages::open(unsigned depth, unsigned pages) {
  return open_at(depth,pages,0);
}

Status TxPages::open_at(unsigned depth, unsigned pages, uint64_t base) {
  if (!pages || pages > rtl8852a::page_count) return Status::bad_depth;
  std::array<Pool,12> next{};
  for (auto& pool : next) {
    pool.slots.resize(pages);
    pool.free_ids.resize(pages);
    std::iota(pool.free_ids.begin(),pool.free_ids.end(),0u);
    pool.count = pages;
  }
  auto status = bank_.open(depth,base,dual());
  if (status == Status::ok) pools_.swap(next);
  return status;
}

unsigned TxPages::available(unsigned ch) const {
  return bank_.active() && ch < pools_.size() ? pools_[ch].count : 0;
}

std::optional<Pending> TxPages::pending(unsigned ch, unsigned page) const {
  if (ch >= pools_.size() || page >= pools_[ch].slots.size()) return {};
  return pools_[ch].slots[page].owner;
}

Result<Submission> TxPages::submit(unsigned qsel, Tx tx) {
  if (!bank_.active()) return Status::inactive;
  const auto ch = channel(qsel);
  if (!ch) return Status::bad_queue;
  auto& pool = pools_[*ch];
  if (!pool.count) return Status::exhausted;
  tx.page = pool.free_ids[pool.head];
  // The mapped fixture reserves a 128-byte WD and 2048-byte payload per page.
  const auto mapped = mapped_pages_ + (*ch * pool.slots.size() + tx.page) * 2176;
  if (mapped_pages_) {
    if (tx.length > 2048) return Status::malformed;
    tx.address = mapped + 128;
  }
  auto wd = encode(tx);
  if (!wd) return Status::malformed;
  // AX body0 bits 19:16 and body2 bits 22:17. Stage 2 encoder leaves both zero.
  (*wd)[2] |= static_cast<uint8_t>(*ch);
  (*wd)[10] |= static_cast<uint8_t>(qsel << 1);
  // Reserve 64 KiB per channel beyond the largest Stage 3D fixture.
  const auto address = mapped_pages_ ? mapped : 0x1000000u + *ch * 65536u + tx.page * 128u;
  auto item = bank_.publish(static_cast<Queue>(*ch),64,0,0,address);
  if (auto error = std::get_if<Status>(&item)) return *error;
  const auto& bd = std::get<Item>(item);
  auto& slot = pool.slots[tx.page];
  std::copy(wd->begin(),wd->end(),slot.bytes.begin());
  slot.owner = Pending{bd.ticket,qsel,tx.mac_id,false,{}};
  pool.head = (pool.head + 1) % static_cast<unsigned>(pool.slots.size());
  --pool.count;
  return Submission{bd,tx.page,*wd};
}

void TxPages::release_if_done(Pool& pool, unsigned page) {
  auto& slot = pool.slots[page];
  if (!slot.owner->reclaimed || !slot.owner->outcome) return;
  slot.bytes.fill(0);
  slot.owner.reset();
  slot.reused = true;
  pool.free_ids[(pool.head + pool.count) % pool.slots.size()] = page;
  ++pool.count;
  ++counts_.released;
}

Status TxPages::reclaim(unsigned page, Ticket t) {
  if (!bank_.active()) return Status::inactive;
  const auto ch = static_cast<unsigned>(t.queue);
  auto owner = pending(ch,page);
  if (!owner || owner->ticket != t || owner->reclaimed) return Status::stale;
  const auto status = bank_.consume(t);
  if (status != Status::ok) return status;
  auto& pool = pools_[ch];
  pool.slots[page].owner->reclaimed = true;
  release_if_done(pool,page);
  return Status::ok;
}

Status TxPages::timeout(unsigned page, Ticket t) {
  if (!bank_.active()) return Status::inactive;
  const auto ch = static_cast<unsigned>(t.queue);
  auto owner = pending(ch,page);
  if (!owner || owner->ticket != t || owner->overdue || owner->outcome)
    return Status::stale;
  pools_[ch].slots[page].owner->overdue = true;
  ++counts_.overdue;
  return Status::ok;
}

Result<Outcome> TxPages::report(std::span<const uint8_t> bytes,
                                std::optional<Ticket> provenance) {
  if (!bank_.active()) return Status::inactive;
  auto r = parse_report(bytes);
  if (!r || r->polluted || r->status > 3) return Status::malformed;
  auto ch = channel(r->qsel);
  if (!ch) return Status::bad_queue;
  auto& pool = pools_[*ch];
  if (r->sequence >= pool.slots.size()) return Status::malformed;
  auto& slot = pool.slots[r->sequence];
  auto& owner = slot.owner;
  if (!owner || owner->outcome || owner->qsel != r->qsel || owner->macid != r->macid ||
      (slot.reused && !provenance) || (provenance && *provenance != owner->ticket))
    return Status::stale;

  // One unfragmented synthetic RPQ buffer: 4 info + 16 RX header + 4 RPP.
  auto rp = bank_.arrive(Queue::rpq,0xc018);
  if (auto error = std::get_if<Status>(&rp)) return *error;
  auto status = bank_.consume(std::get<Item>(rp).ticket);
  if (status != Status::ok) return status;
  const auto outcome = static_cast<Outcome>(r->status);
  owner->outcome = outcome;
  ++counts_.reports[r->status];
  release_if_done(pool,r->sequence);
  return outcome;
}

Error TxPages::shutdown() {
  const auto result = bank_.shutdown();
  if (result == Error::none) {
    for (auto& pool : pools_) {
      counts_.discarded += pool.slots.size() - pool.count;
      pool = {};
    }
  }
  return result;
}
} // namespace axlab::rings
