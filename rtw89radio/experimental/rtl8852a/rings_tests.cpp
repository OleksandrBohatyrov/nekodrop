// SPDX-License-Identifier: GPL-2.0-only
#include "rings.h"
#include "fixtures.h"
#include <iostream>

namespace {
using namespace axlab;
using namespace axlab::rings;
constexpr auto tx = Queue::ach0, rq = Queue::rxq, rp = Queue::rpq;
constexpr Layout expected{
  0x20500,0x20505,0x2050a,0x2050f,0x20514,0x20519,0x2051e,0x20523,
  0x10528,0x1052d,0x10532,0x10537,0x1043c};
struct Rig {
  MockPcie bus;
  power::Model power_model{bus, []{
    power::Scenario s;
    s.cv = 0;
    s.probe_done = s.pcie_ready = s.shutdown_confirmed = true;
    s.reply_us = {0,0,0};
    return s;
  }()};
  buffers::Simulation config{power_model};
  Bank bank{bus,power_model,config};
  void prepare() {
    CHECK(power_model.start() == Error::none);
    buffers::Scenario ready{true,true,0,0,{},{}};
    CHECK(config.apply(buffers::download(),ready) == buffers::Result::ok);
    CHECK(bank.open(4,0,expected) == Status::dependency);
    CHECK(config.apply(buffers::single_channel(),ready) == buffers::Result::ok);
  }
};

void formats() {
  CHECK(dual() == expected);
  const Descriptor a{64,0,0,64,0x78,0x56,0x34,0x12};
  const Descriptor b{0xea,0x2c,0,0,0,1,2,3};
  CHECK(std::get<Descriptor>(encode_bd(tx,64,0x12345678)) == a);
  CHECK(std::get<Descriptor>(encode_bd(rp,11498,0x03020100)) == b);
  CHECK(std::get<Status>(encode_bd(tx,2,UINT32_MAX)) == Status::address);
  CHECK(std::get<Status>(encode_bd(tx,1,UINT64_MAX)) == Status::address);
  CHECK(std::get<Status>(encode_bd(tx,65536,0)) == Status::malformed);
  CHECK(std::holds_alternative<Descriptor>(encode_bd(tx,1,UINT32_MAX)));
  const std::array<uint8_t,4> report{0xab,0x65,0x34,0x92};
  const auto parsed = parse_report(report);
  CHECK(parsed && parsed->polluted && parsed->sequence == 0x1234);
  CHECK(parsed->status == 3 && parsed->qsel == 5 && parsed->macid == 0xab);
  CHECK(!parse_report(std::span(report).first(3)) && !parse_report(b));
}

void bounds() {
  Rig r;
  auto& bank = r.bank;
  CHECK(bank.open(2,0,expected) == Status::dependency);
  r.prepare();
  auto bad = expected;
  bad[1] = bad[0];
  CHECK(bank.open(2,0,bad) == Status::bad_layout);
  for (auto n : {0u,1u,257u,UINT32_MAX})
    CHECK(bank.open(n,0,expected) == Status::bad_depth);
  constexpr uint64_t last = (1ull << 32) - 49408;
  CHECK(bank.open(2,last+128,expected) == Status::address);
  CHECK(bank.open(2,1,expected) == Status::address);
  CHECK(bank.open(2,UINT64_MAX-127,expected) == Status::address);
  CHECK(!bank.held() && bank.open(2,last,expected) == Status::ok);
  CHECK(bank.open(2,last,expected) == Status::inactive);
  for (unsigned i=0; i<10; ++i) {
    auto item = std::get<Item>(bank.arrive(rp,0xc000 | 11498));
    CHECK(item.ticket.index == i%2);
    CHECK(std::get<Status>(bank.arrive(rp,0xc020)) == Status::full);
    CHECK(bank.consume(item.ticket) == Status::ok);
  }
  CHECK(bank.shutdown() == Error::none && !bank.held());
  CHECK(bank.shutdown() == Error::none && !bank.indices(tx));
}

void wrap() {
  Rig r;
  r.prepare();
  auto& bank = r.bank;
  CHECK(bank.open(256,0,expected) == Status::ok);
  for (unsigned ch=0; ch<15; ++ch) {
    const auto q = static_cast<Queue>(ch);
    auto push = [&]{ return ch<13 ? bank.submit(ch,64) : bank.arrive(q,0x1234c040); };
    auto first = std::get<Item>(push());
    if (ch>=13) CHECK(first.tag == 0x1234 && first.written == 64);
    std::vector<Ticket> tickets{first.ticket};
    for (unsigned i=1; i<255; ++i) tickets.push_back(std::get<Item>(push()).ticket);
    CHECK(std::get<Status>(push()) == Status::full);
    const auto full = ch<13 ? Indices{255,0,255} : Indices{0,255,255};
    CHECK(bank.indices(q) == full);
    CHECK(bank.consume(tickets.back()) == Status::stale && bank.indices(q) == full);
    for (auto t : tickets) CHECK(bank.consume(t) == Status::ok);
    CHECK(bank.consume(first.ticket) == Status::empty);
    CHECK(bank.consume(std::get<Item>(push()).ticket) == Status::ok);
    CHECK(bank.indices(q) == Indices{});
    const auto reused = std::get<Item>(push());
    CHECK(reused.descriptor == first.descriptor && reused.ticket != first.ticket);
    CHECK(bank.consume(first.ticket) == Status::stale);
    CHECK(bank.consume(reused.ticket) == Status::ok);
  }
  CHECK(bank.shutdown() == Error::none);
}

void faults() {
  Rig r;
  r.prepare();
  Rig other;
  other.prepare();
  Bank mixed(other.bus,other.power_model,r.config);
  CHECK(mixed.open(3,128,expected) == Status::dependency);
  CHECK(other.bank.open(3,128,expected) == Status::ok);
  CHECK(std::holds_alternative<Item>(other.bank.submit(1,64)));
  other.config.discard();
  CHECK(std::get<Status>(other.bank.submit(1,64)) == Status::inactive);
  CHECK(other.bank.shutdown() == Error::none && !other.bank.held());
  CHECK(!other.bank.indices(Queue::ach0));
  auto& bank = r.bank;
  CHECK(bank.open(3,128,expected) == Status::ok);
  CHECK(std::get<Status>(bank.submit(13,64)) == Status::bad_queue);
  CHECK(std::get<Status>(bank.submit(0,129)) == Status::malformed);
  CHECK(std::get<Status>(bank.arrive(tx,0xc020)) == Status::bad_queue);
  for (auto info : {0x8020u,0x4020u,0xc004u,0xffffu})
    CHECK(std::get<Status>(bank.arrive(rq,info)) == Status::malformed);
  CHECK(bank.indices(rq) == Indices{});
  auto t = std::get<Item>(bank.arrive(rp,0xc020)).ticket;
  CHECK(bank.indices(rq) == Indices{} && bank.indices(tx) == Indices{});
  r.bus.words[Reg::busy2] = 1;
  CHECK(bank.shutdown() == Error::timeout && bank.held());
  CHECK(bank.shutdown() == Error::timeout && bank.indices(rp)->pending == 1);
  CHECK(bank.consume(t) == Status::inactive);
  CHECK(std::get<Status>(bank.submit(0,64)) == Status::inactive);
  Rig lost;
  lost.prepare();
  CHECK(lost.bank.open(3,128,expected) == Status::ok);
  lost.bus.id.device = 0xb852;
  CHECK(std::get<Status>(lost.bank.submit(0,64)) == Status::inactive);
  CHECK(lost.bank.shutdown() == Error::wrong_device && lost.bank.held());
}
} // namespace

int main() {
  try {
    formats();
    bounds();
    wrap();
    faults();
    std::cout << "PASS AX BD RAM and descriptor rings\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
