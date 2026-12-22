// SPDX-License-Identifier: GPL-2.0-only
#include "mailbox.h"
#include "fixtures.h"
#include <iostream>

namespace {
using namespace axlab::mailbox;
using axlab::Error;
using Raw = std::array<uint8_t,12>;
constexpr Command command{3,0x52,false,true};
constexpr Raw received{1,0,0,0,12,0,0,0,13,0x52,0,0};
constexpr Raw done{1,1,0,0,12,0,0,0,13,0x52,0,0};
constexpr axlab::buffers::Scenario ready{true,true,0,0,{},{}};

struct Rig {
  axlab::MockPcie bus;
  axlab::power::Model model{bus, []{
    axlab::power::Scenario s;
    s.cv = 0;
    s.pcie_ready = s.probe_done = s.shutdown_confirmed = true;
    s.reply_us = {0,0,0};
    return s;
  }()};
  axlab::buffers::Simulation buffers{model};
  Session fw{bus,model,buffers};
  void prepare() {
    CHECK(model.start() == Error::none);
    CHECK(buffers.apply(axlab::buffers::download(),ready) == axlab::buffers::Result::ok);
  }
  void start(unsigned depth = 4) {
    prepare();
    CHECK(fw.poll({3,2}) == Result::ok);
    CHECK(fw.poll({5,4}) == Result::ok);
    CHECK(fw.poll({7,0xe0}) == Result::ok);
    CHECK(fw.phase() == Phase::ready && fw.time_us() == 5015);
    CHECK(fw.activate(depth) == Result::dependency);
    CHECK(buffers.apply(axlab::buffers::single_channel(),ready) == axlab::buffers::Result::ok);
    CHECK(fw.activate(depth) == Result::ok && fw.held());
  }
};

void formats() {
  CHECK((encode(command,0,3) == Header{13,82,0,0,11,192,0,0}));
  CHECK((encode(command,1,0) == Header{13,82,0,1,8,128,0,0}));
  CHECK((encode({63,255,true,false},255,16375) == Header{253,255,0,255,255,127,0,0}));
  CHECK(!encode(command,0,16376) && !encode(command,0,SIZE_MAX));
  CHECK(!encode({64,0,false,false},0,0) && !encode({0,256,false,false},0,0));
  for (unsigned i=0; i<256; ++i) {
    const auto h = encode(command,static_cast<uint8_t>(i),0);
    CHECK(h && (*h)[5] == (i%4 ? 128 : 192) && (*h)[3] == i);
  }
  auto rec = received;
  rec[10] = 77;
  rec[11] = 33;
  CHECK(decode(rec)->seq == 77 && !decode(rec)->result);
  rec[1] = 1;
  CHECK(decode(rec)->seq == 33 && decode(rec)->result == 77);
  for (size_t i=0; i<12; ++i) CHECK(!decode(std::span(done).first(i)));
  CHECK(!decode(std::array<uint8_t,13>{}));
  for (auto index : {0,1,4,5,8}) {
    auto bad = done;
    bad[index] ^= 2;
    CHECK(!decode(bad));
  }
}

void startup() {
  Rig cold;
  CHECK(cold.fw.poll({0,2}) == Result::dependency);
  Rig wrong_path;
  wrong_path.prepare();
  CHECK(wrong_path.fw.poll({0,4}) == Result::timeout);
  Rig wrong_download;
  wrong_download.prepare();
  CHECK(wrong_download.fw.poll({0,2}) == Result::ok);
  CHECK(wrong_download.fw.poll({0,2}) == Result::timeout);
  for (unsigned stage=0; stage<3; ++stage) {
    for (bool cancel : {false,true}) {
      Rig r;
      r.prepare();
      auto& f = r.fw;
      CHECK(f.activate(2) == Result::bad_state);
      CHECK(std::get<Result>(f.send(command,{},1)) == Result::bad_state);
      if (stage>0) CHECK(f.poll({400000,2}) == Result::ok);
      if (stage>1) CHECK(f.poll({400000,4}) == Result::ok);
      if (cancel) CHECK(f.cancel_boot() == Result::cancelled);
      else CHECK(f.poll({400001,0xe6}) == Result::timeout);
      CHECK(f.phase() == Phase::fault && !f.held());
      CHECK(f.poll({0,0xe6}) == Result::bad_state);
      CHECK(f.shutdown() == Result::bad_state);
    }
  }
  constexpr Result statuses[]{Result::timeout,Result::timeout,Result::checksum,
    Result::security,Result::wrong_cv,Result::timeout,Result::timeout,Result::ok};
  for (unsigned i=0; i<8; ++i) {
    Rig r;
    r.prepare();
    CHECK(r.fw.poll({0,2}) == Result::ok && r.fw.poll({0,4}) == Result::ok);
    CHECK(r.fw.poll({400000,static_cast<uint8_t>((i<<5)|7)}) == statuses[i]);
    CHECK(r.fw.trace().back().result == statuses[i] && r.fw.time_us() == 405000);
  }
  Rig a,b;
  a.start();
  b.start();
  CHECK(a.fw.trace() == b.fw.trace());
  CHECK(a.fw.shutdown() == Result::ok && b.fw.shutdown() == Result::ok);
}

void exchange() {
  Rig r;
  r.start(3);
  auto& f = r.fw;
  CHECK(std::get<Result>(f.send(command,std::array<uint8_t,97>{},1)) == Result::malformed);
  CHECK(std::get<Result>(f.send(command,{},0)) == Result::malformed);
  const auto a = std::get<Packet>(f.send(command,std::array<uint8_t,3>{1,2,3},10));
  CHECK(a.request.seq == 0 && a.bd[0] == 35 && a.payload[2] == 3);
  CHECK(a.request.ticket.queue == axlab::rings::Queue::fwcmd);
  const auto b = std::get<Packet>(f.send(command,std::array<uint8_t,96>{},10));
  CHECK(b.bd[0] == 128 && b.request.seq == 1);
  CHECK(std::get<Result>(f.send(command,{},1)) == Result::busy);
  CHECK(f.reclaim(b.request) == Result::stale);
  CHECK(f.accept(received) == Result::ok && f.pending(0)->received);
  CHECK(f.accept(received) == Result::unexpected && !f.pending(0)->terminal);
  auto wrong = done;
  wrong[9]++;
  CHECK(f.accept(wrong) == Result::unexpected);
  wrong = done;
  wrong[8] += 4;
  CHECK(f.accept(wrong) == Result::unexpected);
  CHECK(f.accept(std::span(done).first(11)) == Result::malformed);
  auto failed = done;
  failed[10] = 9;
  failed[11] = 1;
  CHECK(f.accept(failed) == Result::rejected && f.pending(1)->firmware_code == 9);
  CHECK(f.accept(failed) == Result::stale);
  CHECK(f.reclaim(a.request) == Result::ok && f.reclaim(b.request) == Result::ok);
  CHECK(!f.pending(1) && f.pending(0)->reclaimed);
  CHECK(f.advance(10) == Result::ok && f.accept(done) == Result::ok);
  CHECK(!f.pending(0) && f.accept(done) == Result::stale);
  CHECK(f.counts().completed == 1 && f.counts().rejected == 1);
  auto c = std::get<Packet>(f.send({3,82,true,false},{},1));
  CHECK(c.request.seq == 2);
  auto rec = received;
  rec[10] = 2;
  CHECK(f.accept(rec) == Result::ok && f.reclaim(c.request) == Result::ok);
  auto d = std::get<Packet>(f.send({3,82,false,false},{},1));
  CHECK(f.reclaim(d.request) == Result::ok && !f.pending(3));
  CHECK(f.shutdown() == Result::ok && f.shutdown() == Result::ok);
}

void wrap() {
  Rig r;
  r.start(2);
  auto& f = r.fw;
  const auto old = std::get<Packet>(f.send(command,{},50)).request;
  CHECK(f.reclaim(old) == Result::ok);
  for (unsigned i=1; i<256; ++i) {
    auto key = std::get<Packet>(f.send(command,{},50)).request;
    CHECK(key.seq == i && f.reclaim(key) == Result::ok);
    CHECK(f.cancel(key) == Result::cancelled);
  }
  CHECK(std::get<Result>(f.send(command,{},1)) == Result::busy);
  CHECK(f.advance(51) == Result::timeout && f.accept(done) == Result::stale);
  auto key = std::get<Packet>(f.send(command,{},50)).request;
  CHECK(key.seq == 0 && key != old);
  CHECK(f.accept(done) == Result::stale && f.accept(done,old) == Result::stale);
  CHECK(f.reclaim(old) == Result::stale && f.cancel(old) == Result::stale);
  CHECK(f.accept(done,key) == Result::ok && f.reclaim(key) == Result::ok);
  CHECK(f.counts().cancelled == 255 && f.counts().expired == 1);
  CHECK(f.shutdown() == Result::ok);
}

void failures() {
  Rig r;
  r.start(2);
  auto& f = r.fw;
  auto key = std::get<Packet>(f.send(command,{},5)).request;
  CHECK(f.cancel(key) == Result::cancelled && f.pending(0));
  CHECK(f.accept(done) == Result::stale && f.reclaim(key) == Result::ok);
  auto slow = std::get<Packet>(f.send(command,{},5)).request;
  CHECK(f.advance(6) == Result::timeout && f.pending(1)->terminal == Result::timeout);
  auto late = done;
  late[11] = 1;
  CHECK(f.accept(late) == Result::stale);
  CHECK(std::get<Result>(f.send(command,{},5)) == Result::busy);
  CHECK(f.reclaim(slow) == Result::ok && !f.pending(1));
  CHECK(std::holds_alternative<Packet>(f.send(command,{},5)));
  CHECK(f.shutdown() == Result::ok && f.counts().abandoned == 1);
  CHECK(!f.held() && f.accept(done) == Result::bad_state);
  for (bool lost : {false,true}) {
    Rig x;
    x.start();
    CHECK(std::holds_alternative<Packet>(x.fw.send(command,{},1)));
    if (lost) {
      x.bus.id.device = 0xb852;
      CHECK(x.fw.accept(done) == Result::lost);
    } else x.bus.words[axlab::Reg::busy2] = 1;
    CHECK(x.fw.shutdown() == Result::shutdown_failed && x.fw.held());
    CHECK(x.fw.phase() == Phase::quarantined && x.fw.pending(0));
    CHECK(x.fw.shutdown() == Result::shutdown_failed);
  }
}
} // namespace

int main() {
  try {
    formats();
    startup();
    exchange();
    wrap();
    failures();
    std::cout << "PASS AX H2C/C2H and WCPU simulation\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
