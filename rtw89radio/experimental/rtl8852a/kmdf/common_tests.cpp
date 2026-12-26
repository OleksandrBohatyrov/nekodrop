// SPDX-License-Identifier: GPL-2.0-only
#include "common.h"
#include <array>
#include <cstdio>
#include <cstdlib>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#x); \
  std::exit(1); } } while (false)

namespace {
int file;
constexpr AxWindow raw{0x10000,0x1320,2}, translated{0x100000000,0x1320,2};
constexpr AxResources resources{&raw,&translated,1,1,64};
constexpr AxMapping good{AxLogical,0xffffffc0,64,UINT64_MAX,1};

void mappings() {
  auto reject = [](const AxMapping* m) {
    AxPool p{};
    CHECK(!AxPoolPrepare(&p,&resources,m));
    CHECK(!p.mapping.cpuToken && p.state == AxVacant && !p.life.windowBytes);
    CHECK(!AxPoolOpen(&p,&file) && AxPoolRelease(&p));
    CHECK(AxPoolPrepare(&p,&resources,&good) && AxPoolRelease(&p));
  };
  reject(nullptr);
  for (auto origin : {AxUnknownAddress,AxPfn,AxCpuVirtual}) {
    auto m = good;
    m.origin = origin;
    reject(&m);
  }
  for (uint64_t base : std::array<uint64_t,3>{1,UINT64_C(1)<<32,UINT64_MAX-63}) {
    auto m = good;
    m.logical = base;
    reject(&m);
  }
  auto m = good;
  m.cpuToken = 0;
  reject(&m);
  m = good;
  m.contiguous = 0;
  reject(&m);
  m = good;
  m.length = 63;
  reject(&m);
  AxPool p{};
  auto r = resources;
  r.capacity = 65;
  m.length = 65;
  CHECK(!AxPoolPrepare(&p,&r,&m)); // last byte at 4 GiB
  CHECK(!AxPoolPrepare(&p,nullptr,&good) && AxPoolRelease(&p));
  CHECK(AxPoolPrepare(&p,&resources,&good));
  p.epoch = UINT64_MAX;
  CHECK(!AxPoolEnter(&p) && p.state == AxQuarantine);
}

void start(AxPool& p) {
  auto evidence = good;
  CHECK(AxPoolPrepare(&p,&resources,&evidence));
  evidence.logical = 0;
  CHECK(p.mapping.logical == good.logical && !AxPoolOpen(&p,&file));
  CHECK(AxPoolEnter(&p) && !AxPoolOpen(&p,&file));
  CHECK(!AxPoolIdle(&p,p.epoch-1,1) && p.state == AxAwaitIdle);
  CHECK(AxPoolIdle(&p,p.epoch,1) && !AxPoolIdle(&p,p.epoch,1));
}

unsigned send(AxPool& p, uint64_t gen, unsigned id, unsigned op, unsigned bytes = 0) {
  CHECK(gen && gen < 256);
  uint8_t io[32]{65,88,52,72,1,static_cast<uint8_t>(op),0,0,static_cast<uint8_t>(gen)};
  io[16] = static_cast<uint8_t>(id);
  io[28] = static_cast<uint8_t>(bytes);
  CHECK(AxPoolDispatch(&p,&file,gen,AX_CONTROL,0,io,32,io,32) == AxAccepted);
  for (unsigned i=24; i<32; ++i) CHECK(!io[i]);
  return io[6];
}

void cycles() {
  AxPool p{};
  start(p);
  auto gen = AxPoolOpen(&p,&file);
  CHECK(send(p,gen,1,1,65) == 3 && p.state == AxAvailable);
  CHECK(send(p,gen,2,1,64) == 2 && p.state == AxInFlight);
  auto t = p.current;
  CHECK(!AxPoolCleanup(&p,&file,gen+1));
  CHECK(send(p,gen,3,2) == 2);
  CHECK(!AxPoolComplete(&p,{t.epoch,t.generation,t.request+1}));
  CHECK(!AxPoolComplete(&p,{t.epoch,t.generation+1,t.request}));
  CHECK(AxPoolComplete(&p,t) && !AxPoolComplete(&p,t));
  CHECK(send(p,gen,4,2) == 1 && p.state == AxAvailable);
  CHECK(AxPoolExit(&p,0) && p.mapping.cpuToken == good.cpuToken);
  CHECK(AxPoolEnter(&p) && !AxPoolIdle(&p,t.epoch,1) && !AxPoolOpen(&p,&file));
  CHECK(AxPoolIdle(&p,p.epoch,1));
  auto next = AxPoolOpen(&p,&file);
  CHECK(next > gen && send(p,next,1,1,64) == 2);
  CHECK(!AxPoolComplete(&p,{t.epoch,next,1}));
  CHECK(AxPoolComplete(&p,p.current) && send(p,next,2,3) == 1);
  CHECK(AxPoolExit(&p,1) && AxPoolRelease(&p) && AxPoolRelease(&p));
  CHECK(!p.mapping.cpuToken && !p.mapping.length && p.state == AxVacant);
  start(p);
  CHECK(p.epoch == 3 && AxPoolOpen(&p,&file) > next);
}

void failures() {
  for (unsigned fault=0; fault<8; ++fault) {
    AxPool p{};
    if (fault < 2) {
      CHECK(AxPoolPrepare(&p,&resources,&good) && AxPoolEnter(&p));
      if (!fault) CHECK(!AxPoolIdle(&p,p.epoch,0));
      else CHECK(!AxPoolExit(&p,0));
    } else {
      start(p);
      auto g = AxPoolOpen(&p,&file);
      CHECK(send(p,g,1,1,64) == 2);
      switch (fault) {
      case 2: CHECK(!AxPoolCleanup(&p,&file,g)); break;
      case 3: CHECK(send(p,g,2,3) == 4); break;
      case 4: CHECK(!AxPoolExit(&p,0)); break;
      case 5: CHECK(!AxPoolRelease(&p)); break;
      case 6: AxPoolRemove(&p); break;
      case 7: CHECK(!AxPoolPrepare(&p,&resources,&good)); break;
      }
      CHECK(p.current.request == 1 && !AxPoolComplete(&p,p.current));
    }
    CHECK(p.state == AxQuarantine && p.life.session.revoked);
    CHECK(!AxPoolOpen(&p,&file) && !AxPoolIdle(&p,p.epoch,1));
    AxPoolRemove(&p);
    CHECK(!AxPoolRelease(&p) && !AxPoolPrepare(&p,&resources,&good));
    CHECK(p.state == AxQuarantine && p.mapping.cpuToken == good.cpuToken);
  }
}
} // namespace

int main() {
  mappings();
  cycles();
  failures();
}
