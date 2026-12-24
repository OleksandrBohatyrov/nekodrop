// SPDX-License-Identifier: GPL-2.0-only
// Copyright(c) 2020 Realtek Corporation
// Layouts adapted from Linux v6.18 rtw89/pci.c:61-84,1212-1221,1684-1699
// and pci.h:654-656,1105-1111,1447-1453,1487-1528.
#include "rings.h"

namespace axlab::rings {
namespace {
constexpr unsigned tx_stride = 128, rx_size = 11498, rx_stride = 11520;
constexpr unsigned per_depth = 13 * tx_stride + 2 * rx_stride;
unsigned id(Queue q) { return static_cast<unsigned>(q); }
bool rx(Queue q) { return q == Queue::rxq || q == Queue::rpq; }
}

Layout dual() {
  Layout out{};
  for (unsigned i=0; i<out.size(); ++i)
    out[i] = 5*i | ((i == 12 ? 4u : 5u) << 8) | ((i < 8 ? 2u : 1u) << 16);
  return out;
}

Result<Descriptor> encode_bd(Queue q, unsigned size, uint64_t address) {
  if (id(q) >= 15) return Status::bad_queue;
  if (!size || size > 65535) return Status::malformed;
  if (address >= rtl8852a::address_limit || size > rtl8852a::address_limit - address)
    return Status::address;
  Descriptor bd{};
  bd[0] = static_cast<uint8_t>(size);
  bd[1] = static_cast<uint8_t>(size >> 8);
  if (!rx(q)) bd[3] = 0x40; // LS, no high address bits
  for (unsigned i=0; i<4; ++i) bd[4+i] = static_cast<uint8_t>(address >> (8*i));
  return bd;
}

std::optional<Report> parse_report(std::span<const uint8_t> b) {
  if (b.size() != 4) return std::nullopt;
  return Report{b[2] | ((b[3] & 127u) << 8), unsigned(b[1]) >> 5,
                b[1] & 31u, b[0], (b[3] & 128) != 0};
}

// Integrated AX pre-init order from Linux v6.18 pci.c:3035-3109.
// All indices and readiness samples are local to the fixture.
Error Bank::preflight() {
  if (gate_ != Gate::cold) return Error::invalid_state;
  auto e = dma_.preflight();
  if (e == Error::none) gate_ = Gate::idle;
  return e;
}

Status Bank::prepare(unsigned depth) {
  if (gate_ != Gate::idle) return Status::inactive;
  if (depth < 2 || depth > 256) return Status::bad_depth;
  for (auto& ring : rings_) ring.slots.resize(depth);
  depth_ = depth;
  gate_ = Gate::prepared;
  return Status::ok;
}

Error Bank::reset_ram(std::optional<unsigned> delay) {
  if (gate_ != Gate::prepared) return Error::invalid_state;
  // pci.h RTW89_PCI_POLL_BDRAM_RST_CNT, 1 us resolution.
  constexpr unsigned limit = 100;
  const bool ready = delay && *delay <= limit;
  bus_.advance_us(ready ? *delay : limit);
  if (!ready) return Error::timeout;
  gate_ = Gate::ram_ready;
  return Error::none;
}

Error Bank::enable_fwcmd() {
  if (gate_ != Gate::ram_ready || !config_.ready_for(power_,buffers::State::download_ready))
    return Error::invalid_state;
  gate_ = Gate::fwcmd_only;
  return Error::none;
}

Status Bank::open(unsigned depth, uint64_t base, const Layout& layout) {
  const bool armed = dma_.state() == State::modeled_active && gate_ == Gate::fwcmd_only;
  if (!armed && dma_.state() != State::initial) return Status::inactive;
  if (layout != dual()) return Status::bad_layout;
  if (depth < 2 || depth > 256) return Status::bad_depth;
  if (base % 128 || base >= rtl8852a::address_limit ||
      depth * per_depth > rtl8852a::address_limit - base) return Status::address;
  if (!config_.ready_for(power_) ||
      power_.phase() != (armed ? power::Phase::bound : power::Phase::on))
    return Status::dependency;
  if (armed) {
    if (depth != depth_ || base != base_) return Status::dependency;
    gate_ = Gate::data;
    return Status::ok;
  }
  // Standalone fixture. Allocate before binding.
  std::array<Ring,15> prepared{};
  for (auto& ring : prepared) ring.slots.resize(depth);
  if (dma_.adopt() != Error::none) return Status::dependency;
  rings_.swap(prepared);
  depth_ = depth;
  base_ = base;
  gate_ = Gate::data;
  return Status::ok;
}

bool Bank::active() const {
  return gate_ == Gate::data && depth_ && dma_.state() == State::modeled_active && bus_.identity() == lenovo &&
         config_.ready_for(power_) && power_.phase() == power::Phase::bound;
}

std::optional<Indices> Bank::indices(Queue q) const {
  if (!depth_ || id(q) >= rings_.size()) return std::nullopt;
  const auto& r = rings_[id(q)];
  const unsigned count = (r.producer + depth_ - r.consumer) % depth_;
  return rx(q) ? Indices{r.consumer,r.producer,count} : Indices{r.producer,r.consumer,count};
}

Result<Item> Bank::submit(unsigned ch, unsigned bytes) {
  if (ch >= 13) return Status::bad_queue;
  if (!bytes || bytes > tx_stride) return Status::malformed;
  return publish(static_cast<Queue>(ch),bytes,0,0);
}

Result<Item> Bank::arrive(Queue q, uint32_t info) {
  if (!rx(q)) return Status::bad_queue;
  const unsigned length = info & 0x3fff;
  if ((info & 0xc000) != 0xc000 || length <= 4 || length > rx_size)
    return Status::malformed;
  return publish(q,rx_size,length,(info >> 16) & 0x1fff);
}

Result<Item> Bank::publish(Queue q, unsigned size, unsigned written, unsigned tag,
                           std::optional<uint64_t> page_address) {
  if (!active()) return Status::inactive;
  auto& r = rings_[id(q)];
  const unsigned next = (r.producer + 1) % depth_;
  if (next == r.consumer) return Status::full;
  if (generation_ == UINT64_MAX) return Status::exhausted;
  const auto offset = rx(q)
    ? 13 * depth_ * tx_stride + ((id(q)-13)*depth_ + r.producer)*rx_stride
    : (id(q)*depth_ + r.producer)*tx_stride;
  const auto bd = encode_bd(q,size,page_address.value_or(base_ + offset));
  if (auto error = std::get_if<Status>(&bd)) return *error;
  Item item{{q,r.producer,++generation_},std::get<Descriptor>(bd),written,tag};
  r.slots[r.producer] = item;
  r.producer = next;
  return item;
}

Status Bank::consume(Ticket t) {
  if (!active()) return Status::inactive;
  if (id(t.queue) >= rings_.size()) return Status::bad_queue;
  auto& r = rings_[id(t.queue)];
  if (r.consumer == r.producer) return Status::empty;
  auto& slot = r.slots[r.consumer];
  if (!slot || slot->ticket != t) return Status::stale;
  slot.reset();
  r.consumer = (r.consumer + 1) % depth_;
  return Status::ok;
}

Error Bank::shutdown() {
  const auto result = dma_.shutdown();
  if (result == Error::none) {
    for (auto& r : rings_) r = {};
    depth_ = 0;
  }
  return result;
}
} // namespace axlab::rings
