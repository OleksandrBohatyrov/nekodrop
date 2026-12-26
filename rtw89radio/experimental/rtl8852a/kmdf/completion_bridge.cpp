// SPDX-License-Identifier: GPL-2.0-only
#include "completion_bridge.h"
#include <algorithm>

namespace axlab::rings {
namespace {
AxNotice notice(const Work& w, unsigned kind) {
  return {w.epoch,w.session,w.ticket.generation,static_cast<unsigned>(w.ticket.queue),
          w.ticket.index,w.page,kind,{}};
}
}

bool CompletionBridge::active() const {
  return epoch_ && pool_.state == AxRingOwned && pool_.epoch == epoch_ &&
         pool_.life.session.generation == session_;
}

bool CompletionBridge::current(const Work& w) const {
  if (!active() || w.pool != &pool_ || w.epoch != epoch_ || w.session != session_) return false;
  auto pending = pages_.pending(static_cast<unsigned>(w.ticket.queue),w.page);
  return pending && pending->ticket == w.ticket;
}

void CompletionBridge::fault() {
  if (active()) AxRingStop(&pool_,0,0);
}

CompletionBridge::~CompletionBridge() { fault(); }

Status CompletionBridge::open(const void* file, uint64_t generation, unsigned depth, unsigned pages) {
  if (epoch_ || pool_.state != AxAvailable) return Status::inactive;
  const auto bytes = AxWdBytes(depth,pages);
  if (!bytes) return Status::bad_depth;
  if (bytes > pool_.mapping.length || pool_.mapping.logical % 128) return Status::address;
  shadow_.resize(bytes);
  if (!AxRingBind(&pool_,file,generation,depth)) return Status::dependency;
  epoch_ = pool_.epoch;
  session_ = generation;
  pageCount_ = pages;
  pages_.mapped_pages_ = pool_.mapping.logical + AxRingBytes(depth);
  const auto result = pages_.open_at(depth,pages,pool_.mapping.logical);
  if (result != Status::ok) fault();
  return result;
}

Result<Work> CompletionBridge::submit(unsigned qsel, Tx tx) {
  if (!active()) return Status::inactive;
  auto result = pages_.submit(qsel,tx);
  if (auto error = std::get_if<Status>(&result)) {
    if (*error == Status::inactive) fault();
    return *error;
  }
  auto& s = std::get<Submission>(result);
  Work w{&pool_,epoch_,session_,s.bd.ticket,s.page,0};
  auto n = notice(w,AxReturnBd);
  auto slot = AxRingSlot(pool_.ringDepth,n.channel,n.index);
  if (!slot || !AxWdCheck(&pool_,pageCount_,&n,s.bd.descriptor.data(),s.wd.data(),&w.offset)) {
    fault();
    return Status::address;
  }
  std::copy(s.bd.descriptor.begin(),s.bd.descriptor.end(),shadow_.data()+slot);
  std::copy(s.wd.begin(),s.wd.end(),shadow_.data()+w.offset);
  ++submitted_;
  return w;
}

bool CompletionBridge::notify(const Work& w, unsigned kind, std::span<const uint8_t> report) {
  if (!current(w) || (kind == AxReport ? report.size() != 4 : !report.empty())) return false;
  auto n = notice(w,kind);
  if (kind == AxReport) std::copy(report.begin(),report.end(),n.report);
  if (AxIrqPost(&irq_,&pool_,&n)) return true;
  if (irq_.overflow) fault();
  return false;
}

unsigned CompletionBridge::service(unsigned budget) {
  unsigned handled = 0;
  AxNotice n{};
  while (active() && handled < budget && AxIrqTake(&irq_,&pool_,&n)) {
    ++handled;
    Ticket ticket{static_cast<Queue>(n.channel),n.index,n.sequence};
    Status status;
    if (n.kind == AxReturnBd) {
      status = pages_.reclaim(n.page,ticket);
      if (status == Status::ok) {
        auto slot = AxRingSlot(pool_.ringDepth,n.channel,n.index);
        std::fill_n(shadow_.data()+slot,8,uint8_t{0});
      }
    } else {
      auto report = pages_.report(n.report,ticket);
      status = std::holds_alternative<Outcome>(report) ? Status::ok : std::get<Status>(report);
    }
    if (status != Status::ok) {
      ++rejected_;
      if (status == Status::inactive) fault();
    } else if (!pages_.pending(n.channel,n.page)) {
      auto offset = AxRingBytes(pool_.ringDepth) + (n.channel*pageCount_ + n.page)*2176u;
      std::fill_n(shadow_.data()+offset,2176,uint8_t{0});
    }
  }
  return handled;
}

Status CompletionBridge::timeout(const Work& w) {
  if (!current(w)) return Status::stale;
  return pages_.timeout(w.page,w.ticket);
}

bool CompletionBridge::stop() {
  if (!active()) return false;
  const bool drained = !irq_.count && submitted_ == counts().released;
  if (!drained) {
    fault();
    return false;
  }
  return AxRingStop(&pool_,1,pages_.shutdown() == Error::none);
}
} // namespace axlab::rings
