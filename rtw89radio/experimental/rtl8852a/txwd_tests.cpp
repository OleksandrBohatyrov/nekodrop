// SPDX-License-Identifier: GPL-2.0-only
#include "txwd.h"
#include "fixtures.h"
#include <iostream>

namespace {
using namespace axlab;
using namespace axlab::rings;
using fixtures::unicast;
using Rpp = std::array<uint8_t,4>;
constexpr Rpp done{0x35,0,0,0};
struct Rig {
  MockPcie bus;
  power::Model model{bus, []{
    power::Scenario s;
    s.cv = 1;
    s.pcie_ready = s.probe_done = s.shutdown_confirmed = true;
    s.reply_us = {0,0,0};
    return s;
  }()};
  buffers::Simulation config{model};
  TxPages pages{bus,model,config};
  Rig() {
    CHECK(model.start() == Error::none);
    buffers::Scenario ready{true,true,0,0,{},{}};
    CHECK(config.apply(buffers::download(),ready) == buffers::Result::ok);
    CHECK(config.apply(buffers::single_channel(),ready) == buffers::Result::ok);
  }
  Submission send(unsigned qsel = 0) {
    return std::get<Submission>(pages.submit(qsel,unicast));
  }
};

void order() {
  Rig r;
  auto& p = r.pages;
  CHECK(p.open(3,3) == Status::ok);
  auto a = r.send(), b = r.send();
  CHECK(a.page == 0 && b.page == 1 && p.available(0) == 1);
  CHECK((a.bd.descriptor == Descriptor{64,0,0,64,0,0,0,1}));
  CHECK((b.bd.descriptor == Descriptor{64,0,0,64,128,0,0,1}));
  auto expected = fixtures::expected;
  expected[48] = 0;
  expected[49] = 0x80;
  CHECK(a.wd == expected);
  CHECK(std::get<Status>(p.submit(0,unicast)) == Status::full && p.available(0) == 1);
  CHECK(p.reclaim(1,b.bd.ticket) == Status::stale);
  const Rpp retry{0x35,0x20,1,0};
  CHECK(std::get<Outcome>(p.report(retry)) == Outcome::retry_limit);
  CHECK(std::get<Status>(p.report(retry)) == Status::stale);
  CHECK(p.available(0) == 1 && !p.pending(0,1)->reclaimed);
  CHECK(p.reclaim(0,a.bd.ticket) == Status::ok);
  CHECK(p.reclaim(0,a.bd.ticket) == Status::stale);
  CHECK(p.available(0) == 1 && p.pending(0,0)->reclaimed);
  CHECK(p.reclaim(1,b.bd.ticket) == Status::ok && p.available(0) == 2);
  CHECK(std::get<Outcome>(p.report(done)) == Outcome::done);
  CHECK(p.available(0) == 3 && p.counts().released == 2);
  CHECK(r.send().page == 2 && r.send().page == 1);
  CHECK(p.shutdown() == Error::none && p.shutdown() == Error::none);
  CHECK(p.counts().discarded == 2 && !p.held());
}

void reuse() {
  Rig r;
  auto& p = r.pages;
  CHECK(p.open(2,1) == Status::ok);
  auto old = r.send().bd.ticket;
  CHECK(p.reclaim(0,old) == Status::ok);
  CHECK(p.timeout(0,old) == Status::ok && p.timeout(0,old) == Status::stale);
  CHECK(p.pending(0,0)->overdue && p.counts().overdue == 1);
  CHECK(std::get<Status>(p.submit(0,unicast)) == Status::exhausted);
  CHECK(std::get<Outcome>(p.report(done)) == Outcome::done);
  CHECK(std::get<Status>(p.report(done)) == Status::stale);
  for (unsigned i=0; i<1024; ++i) {
    auto t = r.send().bd.ticket;
    CHECK(p.reclaim(0,old) == Status::stale);
    CHECK(std::get<Status>(p.report(done,old)) == Status::stale);
    CHECK(std::get<Status>(p.report(done)) == Status::stale);
    CHECK(p.reclaim(0,t) == Status::ok);
    CHECK(std::get<Outcome>(p.report(done,t)) == Outcome::done);
    old = t;
  }
  CHECK(p.counts().reports[0] == 1025 && p.counts().released == 1025);
  CHECK(p.shutdown() == Error::none && p.counts().discarded == 0);
}

void routes() {
  Rig r;
  auto& p = r.pages;
  CHECK(p.open(4,0) == Status::bad_depth && p.open(4,513) == Status::bad_depth);
  CHECK(p.open(4,2) == Status::ok);
  auto bad = unicast;
  bad.length = 0;
  CHECK(std::get<Status>(p.submit(0,bad)) == Status::malformed && p.available(0)==2);
  CHECK(std::get<Status>(p.submit(0x10,unicast)) == Status::bad_queue);
  const unsigned channels[]{0,1,2,3,8,9,10,11};
  const unsigned qs[]{0,5,10,15,18,17,26,25};
  for (unsigned i=0; i<8; ++i) {
    const auto item = r.send(qs[i]);
    CHECK(item.page == 0 && item.wd[2] == (64 | channels[i]));
    CHECK(item.wd[10] == 2*qs[i] && item.bd.descriptor[6] == channels[i]);
    CHECK(p.reclaim(0,item.bd.ticket) == Status::ok);
  }
  CHECK(std::get<Status>(p.report(std::span(done).first(3))) == Status::malformed);
  for (auto raw : {Rpp{53,128,0,0},Rpp{53,0,0,128},Rpp{53,0,2,0}})
    CHECK(std::get<Status>(p.report(raw)) == Status::malformed);
  CHECK(std::get<Status>(p.report(Rpp{53,16,0,0})) == Status::bad_queue);
  CHECK(std::get<Status>(p.report(Rpp{52,0,0,0})) == Status::stale);
  CHECK(std::get<Status>(p.report(Rpp{53,4,0,0})) == Status::stale);
  CHECK(p.counts().released == 0);
  for (unsigned i=0; i<8; ++i) {
    const Rpp raw{53,static_cast<uint8_t>(qs[i] | ((i%4)<<5)),0,0};
    CHECK(std::get<Outcome>(p.report(raw)) == static_cast<Outcome>(i%4));
    CHECK(p.available(channels[i]) == 2);
  }
  for (auto n : p.counts().reports) CHECK(n == 2);
  CHECK(p.shutdown() == Error::none);
}

void loss() {
  Rig r;
  auto& p = r.pages;
  CHECK(p.open(2) == Status::ok);
  for (unsigned i=0; i<512; ++i) {
    auto item = r.send();
    CHECK(item.page == i && p.reclaim(i,item.bd.ticket) == Status::ok);
    if (i==511) CHECK(item.wd[48] == 255 && item.wd[49] == 129);
  }
  CHECK(std::get<Status>(p.submit(0,unicast)) == Status::exhausted);
  CHECK(std::get<Outcome>(p.report(Rpp{53,0,255,1})) == Outcome::done);
  CHECK(r.send().page == 511);
  r.bus.words[Reg::busy2] = 1;
  CHECK(p.shutdown() == Error::timeout && p.shutdown() == Error::timeout);
  CHECK(p.held() && p.pending(0,0) && p.pending(0,511) && !p.counts().discarded);
  CHECK(std::get<Status>(p.report(done)) == Status::inactive);
  Rig lost;
  CHECK(lost.pages.open(2) == Status::ok);
  auto t = lost.send().bd.ticket;
  lost.bus.id.device = 0xb852;
  CHECK(lost.pages.reclaim(0,t) == Status::inactive);
  CHECK(lost.pages.shutdown() == Error::wrong_device && lost.pages.held());
}
} // namespace

int main() {
  try {
    order();
    reuse();
    routes();
    loss();
    std::cout << "PASS AX TXWD ownership and RPP ordering\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
