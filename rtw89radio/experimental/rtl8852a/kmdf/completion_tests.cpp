// SPDX-License-Identifier: GPL-2.0-only
#include "completion_bridge.h"
#include "../fixtures.h"
#include <algorithm>

namespace {
using namespace axlab;
using namespace axlab::rings;
using fixtures::unicast;
using Rpp = std::array<uint8_t,4>;
constexpr Rpp done{0x35,0,0,0};
constexpr AxWindow raw{0x10000,0x1320,2}, translated{0x100000000,0x1320,2};
int file;

struct Rig {
  MockPcie bus;
  power::Model model{bus, []{
    power::Scenario s;
    s.cv = 0;
    s.pcie_ready = s.probe_done = s.shutdown_confirmed = true;
    s.reply_us = {0,0,0};
    return s;
  }()};
  buffers::Simulation config{model};
  AxPool pool{};
  CompletionBridge bridge{pool,bus,model,config};
  explicit Rig(unsigned pages=1, unsigned shortage=0) {
    CHECK(model.start() == Error::none);
    buffers::Scenario ready{true,true,0,0,{},{}};
    CHECK(config.apply(buffers::download(),ready) == buffers::Result::ok);
    CHECK(config.apply(buffers::single_channel(),ready) == buffers::Result::ok);
    auto bytes = AxWdBytes(3,pages);
    const AxResources resources{&raw,&translated,1,1,bytes-shortage};
    const AxMapping m{AxLogical,(UINT64_C(1)<<32)-bytes,bytes-shortage,99,1};
    CHECK(AxPoolPrepare(&pool,&resources,&m) && AxPoolEnter(&pool));
    CHECK(AxPoolIdle(&pool,pool.epoch,1));
    CHECK(bridge.open(&file,AxPoolOpen(&pool,&file),3,pages) ==
          (shortage ? Status::address : Status::ok));
  }
  Work send(unsigned qsel = 0) { return std::get<Work>(bridge.submit(qsel,unicast)); }
};

void order() {
  Rig r(2);
  auto& b = r.bridge;
  auto a = r.send(), second = r.send();
  CHECK(a.offset == AxRingBytes(3) && second.offset == a.offset+2176);
  CHECK(std::get<Status>(b.submit(0,unicast)) == Status::exhausted);
  CHECK(b.notify(second,AxReturnBd)); // out of FIFO order
  CHECK(b.notify(second,AxReport,Rpp{0x35,0x20,1,0}));
  CHECK(b.notify(a,AxReturnBd) && b.notify(a,AxReport,done));
  CHECK(b.irq().masked && b.irq().wakeups == 1 && b.service(0) == 0);
  CHECK(b.service(2) == 2 && b.rejected() == 1 && b.irq().masked);
  CHECK(!b.counts().released && b.counts().reports[1] == 1);
  CHECK(b.service(1) == 1 && !b.counts().released && b.shadow()[a.offset]);
  CHECK(b.service(4) == 1 && !b.irq().masked && b.counts().released == 1);
  CHECK(!b.shadow()[a.offset] && b.shadow()[second.offset]);
  CHECK(b.notify(second,AxReturnBd) && b.service(1) == 1 && b.irq().wakeups == 2);
  CHECK(b.counts().released == 2 && !b.notify(second,AxReport,done));
  CHECK(b.stop() && AxPoolRelease(&r.pool));
}

void reuse() {
  Rig r;
  auto& b = r.bridge;
  for (unsigned i=0; i<30; ++i) {
    auto a = r.send();
    CHECK(b.timeout(a) == Status::ok && b.timeout(a) == Status::stale);
    CHECK(b.notify(a,AxReturnBd) && b.service(1) == 1);
    CHECK(std::get<Status>(b.submit(0,unicast)) == Status::exhausted);
    CHECK(b.notify(a,AxReport,done) && b.notify(a,AxReport,done));
    CHECK(b.service(1) == 1);
    auto fresh = r.send();
    CHECK(!b.notify(a,AxReturnBd) && b.service(1) == 1);
    CHECK(b.rejected() == i+1 && b.shadow()[fresh.offset]);
    CHECK(b.notify(fresh,AxReport,done) && b.notify(fresh,AxReturnBd));
    CHECK(b.service(2) == 2);
  }
  CHECK(b.counts().overdue == 30 && b.counts().released == 60 && b.stop());
}

void bounds() {
  CHECK(!AxWdBytes(0,1) && !AxWdBytes(2,0) && !AxWdBytes(2,513));
  Rig small(1,1);
  CHECK(small.pool.state == AxAvailable);
  Rig r;
  auto& b = r.bridge;
  auto tx = unicast;
  tx.length = 2049;
  CHECK(std::get<Status>(b.submit(0,tx)) == Status::malformed);
  tx.length = 2048;
  tx.address = UINT64_MAX; // ignored, replaced by pool-owned address
  auto w = std::get<Work>(b.submit(0x19,tx));
  CHECK(w.offset + 2176 == b.shadow().size());
  auto wd = b.shadow().subspan(w.offset,64);
  CHECK(wd[60] == 0 && wd[61] == 0xf8 && wd[62] == 255 && wd[63] == 255);
  CHECK(!b.notify(w,AxReport,std::span(done).first(3)) && !b.notify(w,3));
  auto stale = w;
  ++stale.epoch;
  CHECK(!b.notify(stale,AxReturnBd));
  stale = w;
  ++stale.session;
  CHECK(!b.notify(stale,AxReturnBd));
  CHECK(b.notify(w,AxReport,Rpp{0x35,0x19,0,0x80}));
  CHECK(b.notify(w,AxReport,Rpp{0x34,0x19,0,0}));
  CHECK(b.notify(w,AxReport,Rpp{0x35,0x19,1,0}));
  CHECK(b.service(3) == 3 && b.rejected() == 3 && !b.counts().released);
  CHECK(b.notify(w,AxReport,Rpp{0x35,0x79,0,0}) && b.notify(w,AxReturnBd));
  CHECK(b.service(2) == 2 && b.counts().reports[3] == 1 && b.stop());
}

void failures() {
  for (unsigned fault=0; fault<6; ++fault) {
    Rig r;
    auto& b = r.bridge;
    auto a = r.send();
    CHECK(b.notify(a,AxReturnBd));
    if (fault == 0) {
      for (unsigned i=1;i<AxIrqLimit;++i) CHECK(b.notify(a,AxReturnBd));
      CHECK(!b.notify(a,AxReturnBd) && b.irq().overflow);
    }
    if (fault == 1) AxPoolRemove(&r.pool);
    if (fault == 2) CHECK(!AxPoolCleanup(&r.pool,&file,a.session));
    if (fault == 3) CHECK(!b.stop()); // undrained interrupt
    if (fault == 4) CHECK(b.service(1) == 1 && !b.stop()); // missing report
    if (fault == 5) {
      CHECK(b.notify(a,AxReport,done) && b.service(2) == 2);
      r.bus.words[Reg::busy2] = 1;
      CHECK(!b.stop());
    }
    auto count = r.bus.log.size();
    CHECK(!b.stop() && !b.service(2) && !b.notify(a,AxReport,done));
    CHECK(r.pool.state == AxQuarantine && !AxPoolRelease(&r.pool));
    CHECK(r.bus.log.size() == count);
  }
}
} // namespace

int main() {
  order();
  reuse();
  bounds();
  failures();
}
