// SPDX-License-Identifier: GPL-2.0-only
#include "queue_bridge.h"
#include "../fixtures.h"
#include <algorithm>

namespace {
using namespace axlab;
using namespace axlab::rings;
constexpr AxWindow raw{0x10000,0x1320,2}, translated{0x100000000,0x1320,2};
int file;

struct Rig {
  MockPcie bus;
  power::Model powerModel{bus, []{
    power::Scenario s;
    s.cv = 0;
    s.probe_done = s.pcie_ready = s.shutdown_confirmed = true;
    s.reply_us = {0,0,0};
    return s;
  }()};
  buffers::Simulation config{powerModel};
  QueueBridge bridge;

  explicit Rig(AxPool& p) : bridge(p,bus,powerModel,config) {
    CHECK(powerModel.start() == Error::none);
    buffers::Scenario ready{true,true,0,0,{},{}};
    CHECK(config.apply(buffers::download(),ready) == buffers::Result::ok);
    CHECK(config.apply(buffers::single_channel(),ready) == buffers::Result::ok);
  }
};

uint64_t prepare(AxPool& p, uint32_t bytes, uint64_t base = 0x10000) {
  const AxResources resources{&raw,&translated,1,1,bytes};
  const AxMapping m{AxLogical,base,bytes,UINT64_MAX,1};
  CHECK(AxPoolPrepare(&p,&resources,&m) && AxPoolEnter(&p));
  CHECK(AxPoolIdle(&p,p.epoch,1));
  return AxPoolOpen(&p,&file);
}

// The 4H control path and the 4Q ring path are mutually exclusive.
// Check valid, owner-authorized requests so malformed input cannot mask a regression.
void control_boundary() {
  for (uint8_t op : std::array<uint8_t,3>{1,2,3}) {
    AxPool p{};
    Rig r(p);
    auto gen = prepare(p,AxRingBytes(3));
    CHECK(gen == 1);
    std::array<uint8_t,AX_BYTES> request{'A','X','4','H',1,op,0,0,1};
    request[16] = 1;
    if (op == 1) request[28] = 32;
    AxCommand decoded{};
    CHECK(AxDecodeRequest(request.data(),request.size(),gen,0,&decoded) && decoded.opcode == op);
    AxPool control{};
    CHECK(prepare(control,AxRingBytes(3),0x80000) == gen);
    auto dispatch = [&](AxPool& pool, auto& io) {
      return AxPoolDispatch(&pool,&file,gen,AX_CONTROL,0,io.data(),io.size(),io.data(),io.size());
    };
    auto io = request;
    CHECK(dispatch(control,io) == AxAccepted);
    if (op == 1) CHECK(AxPoolComplete(&control,control.current));
    CHECK(AxPoolExit(&control,0) && AxPoolRelease(&control));

    CHECK(r.bridge.open(&file,gen,3) == Status::ok);
    io = request;
    CHECK(dispatch(p,io) == AxDenied && io == request);
    CHECK(p.state == AxRingOwned && p.life.session.owner == &file &&
          !p.life.session.previous && !p.life.session.pending);
    CHECK(r.bridge.stop() && AxPoolRelease(&p));
  }
}

void layout() {
  CHECK(!AxRingBytes(1) && !AxRingBytes(257) && !AxRingBytes(UINT32_MAX));
  CHECK(AxRingBytes(2) == 49408 + 15*128);
  for (auto depth : {2u,3u,17u,256u}) {
    AxPool p{};
    Rig r(p);
    auto bytes = AxRingBytes(depth);
    const auto base = (UINT64_C(1)<<32)-bytes;
    auto gen = prepare(p,bytes,base);
    auto& b = r.bridge;
    CHECK(b.open(&file,gen+1,depth) == Status::dependency);
    CHECK(b.open(&file,gen,depth) == Status::ok);
    CHECK(!AxRingBind(&p,&file,gen,depth));
    CHECK(AxPoolDispatch(&p,&file,gen,AX_CONTROL,0,nullptr,0,nullptr,0) == AxDenied);
    const unsigned stride = ((depth*8 + 127)/128)*128;
    std::vector<Receipt> held;
    for (unsigned q=0; q<15; ++q) {
      auto publish = [&] {
        return q < 13 ? b.tx(q,128) : b.rx(static_cast<Queue>(q),0xc000 | 11498);
      };
      for (unsigned i=0; i<depth-1; ++i) {
        auto slot = std::get<Receipt>(publish());
        CHECK(slot.offset == depth*24704 + q*stride + i*8);
        const auto address = base + (q < 13 ? (q*depth+i)*128 :
          13*depth*128 + ((q-13)*depth+i)*11520);
        const auto expected = std::get<Descriptor>(
            encode_bd(static_cast<Queue>(q),q<13 ? 128 : 11498,address));
        CHECK(std::equal(expected.begin(),expected.end(),b.shadow().data()+slot.offset));
        held.push_back(slot);
      }
      CHECK(std::get<Status>(publish()) == Status::full);
    }
    for (const auto& slot : held) CHECK(b.consume(slot) == Status::ok);
    CHECK(std::all_of(b.shadow().begin(),b.shadow().end(),[](auto n){ return n==0; }));
    CHECK(b.stop() && p.state == AxParked && !b.stop());
    CHECK(AxPoolRelease(&p) && !p.mapping.cpuToken);
  }
}

void stale() {
  AxPool p{};
  Rig first(p);
  auto& b = first.bridge;
  auto gen = prepare(p,AxRingBytes(3));
  CHECK(b.open(&file,gen,3) == Status::ok);
  CHECK(std::get<Status>(b.tx(13,1)) == Status::bad_queue);
  CHECK(std::get<Status>(b.tx(0,129)) == Status::malformed);
  CHECK(std::get<Status>(b.rx(Queue::rxq,0x4020)) == Status::malformed);
  auto a = std::get<Receipt>(b.tx(0,64));
  auto next = std::get<Receipt>(b.tx(0,64));
  CHECK(b.consume(next) == Status::stale);
  auto bad = a;
  bad.offset = UINT32_MAX;
  CHECK(b.consume(bad) == Status::stale);
  AxPool other{};
  bad = a;
  bad.pool = &other;
  CHECK(b.consume(bad) == Status::stale);
  bad = a;
  ++bad.session;
  CHECK(b.consume(bad) == Status::stale);
  CHECK(b.consume(a) == Status::ok && b.consume(a) == Status::stale);
  CHECK(b.consume(next) == Status::ok);
  for (unsigned i=0; i<10; ++i) {
    auto item = std::get<Receipt>(b.tx(0,64));
    CHECK(b.consume(a) == Status::stale && b.consume(item) == Status::ok);
  }
  CHECK(b.stop() && AxPoolEnter(&p) && AxPoolIdle(&p,p.epoch,1));
  Rig resumed(p);
  auto fresh = AxPoolOpen(&p,&file);
  CHECK(fresh != gen && resumed.bridge.open(&file,fresh,3) == Status::ok);
  auto t = std::get<Receipt>(resumed.bridge.tx(0,64));
  CHECK(resumed.bridge.consume(a) == Status::stale);
  CHECK(resumed.bridge.consume(t) == Status::ok && resumed.bridge.stop());
  CHECK(AxPoolRelease(&p));
}

void bounds() {
  for (unsigned n : {0u,1u}) {
    AxPool p{};
    Rig r(p);
    auto gen = prepare(p,AxRingBytes(2)-n,n ? 0x10000 : 0x10040);
    CHECK(r.bridge.open(&file,gen,2) == Status::address);
    CHECK(p.state == AxAvailable);
  }
  AxPool p{};
  Rig r(p);
  auto gen = prepare(p,AxRingBytes(2));
  CHECK(r.bridge.open(&file,gen,2) == Status::ok);
  Descriptor bd{128,0,0,64,0,0,1,0};
  uint32_t offset{};
  CHECK(AxRingCheck(&p,0,0,bd.data(),8,&offset));
  CHECK(!AxRingCheck(&p,0,0,bd.data(),7,&offset));
  CHECK(!AxRingCheck(&p,0,2,bd.data(),8,&offset));
  CHECK(!AxRingCheck(&p,15,0,bd.data(),8,&offset));
  for (auto i : {1,2,3,4,5,6,7}) {
    auto invalid = bd;
    invalid[i] ^= 1;
    CHECK(!AxRingCheck(&p,0,0,invalid.data(),8,&offset));
  }
  CHECK(r.bridge.stop() && AxPoolRelease(&p));
}

void faults() {
  for (unsigned fault=0; fault<7; ++fault) {
    AxPool p{};
    {
      Rig r(p);
      auto gen = prepare(p,AxRingBytes(2));
      auto& b = r.bridge;
      CHECK(b.open(&file,gen,2) == Status::ok);
      auto t = std::get<Receipt>(b.rx(Queue::rpq,0xc020));
      const auto count = r.bus.log.size();
      if (fault == 0) CHECK(!AxPoolCleanup(&p,&file,gen));
      if (fault == 1) CHECK(!AxPoolExit(&p,0));
      if (fault == 2) AxPoolRemove(&p);
      if (fault == 3) CHECK(!AxPoolRelease(&p));
      if (fault == 4) CHECK(!b.stop()); // unconsumed receipt
      if (fault == 5) {
        CHECK(b.consume(t) == Status::ok);
        r.bus.words[Reg::busy2] = 1;
        CHECK(!b.stop());
      }
      if (fault < 6) {
        CHECK(!b.stop() && b.consume(t) == Status::inactive);
        CHECK(std::get<Status>(b.tx(0,1)) == Status::inactive);
      }
      if (fault < 4) CHECK(r.bus.log.size() == count);
    } // fault 6 abandons the bridge
    CHECK(p.state == AxQuarantine && p.mapping.cpuToken && p.ringDepth == 2);
    CHECK(!AxPoolRelease(&p) && !AxPoolOpen(&p,&file));
  }
}
} // namespace

int main() {
  control_boundary();
  layout();
  stale();
  bounds();
  faults();
}
