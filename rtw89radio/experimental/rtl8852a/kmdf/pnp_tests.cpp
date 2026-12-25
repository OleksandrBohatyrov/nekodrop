// SPDX-License-Identifier: GPL-2.0-only
#include "pnp.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#x); \
  std::exit(1); } } while (false)

namespace {
int file;
constexpr AxWindow raw[]{{0x10000,0x8000,0},{0x20000,0x1320,2}};
constexpr AxWindow translated[]{{0x100000000,0x8000,0},{0x200000000,0x1320,2}};
constexpr AxResources good{raw,translated,2,2,64};

void resources() {
  auto reject = [](const AxResources* r) {
    AxLifecycle d{};
    CHECK(!AxPrepare(&d,r) && d.phase == AxPrepareFailed);
    CHECK(!d.capacity && !d.windowBytes && !AxOpenD0(&d,&file));
    CHECK(AxRelease(&d) && AxRelease(&d) && d.phase == AxEmpty);
    CHECK(AxPrepare(&d,&good) && AxRelease(&d));
  };
  reject(nullptr);
  for (const AxResources r : {AxResources{nullptr,translated,2,2,64},
       AxResources{raw,nullptr,2,2,64}, AxResources{raw,translated,1,1,64},
       AxResources{raw,translated,2,1,64}, AxResources{raw,translated,7,7,64},
       AxResources{raw,translated,0,0,64}, AxResources{raw,translated,2,2,0}})
    reject(&r);
  for (AxWindow bad : {AxWindow{0,0x131f,2}, AxWindow{0,0x1320,6},
       AxWindow{0,0x1320,0}, AxWindow{0x17ffc,0x1320,2}, AxWindow{3,0x1320,2},
       AxWindow{UINT64_MAX-3,0x1320,2}, AxWindow{0x20000,UINT64_C(1)<<32,2}}) {
    const AxWindow list[]{raw[0],bad};
    const AxResources r{list,list,2,2,64};
    reject(&r);
  }
  for (AxWindow mismatch : {AxWindow{0,0x1324,2}, AxWindow{0,0x1320,3},
                            AxWindow{1,0x1320,2}}) {
    const AxWindow list[]{translated[0],mismatch};
    const AxResources r{raw,list,2,2,64};
    reject(&r);
  }
}

uint64_t receive(AxLifecycle& d) {
  auto gen = AxOpenD0(&d,&file);
  CHECK(gen && gen < 256);
  uint8_t io[32]{65,88,52,72,1,1,0,0,static_cast<uint8_t>(gen),0,0,0,0,0,0,0,
                 1,0,0,0,0,0,0,0,0,0,0,0,64,0,0,0};
  CHECK(AxDispatch(&d.session,&file,gen,AX_CONTROL,0,io,32,io,32) == AxAccepted);
  CHECK(io[6] == 2 && d.session.pending == 1);
  return gen;
}

void sleepAndRebalance() {
  AxLifecycle d{};
  CHECK(!AxOpenD0(&d,&file) && AxPrepare(&d,&good));
  CHECK(!AxOpenD0(&d,&file) && d.windowBytes == 0x1320);
  CHECK(AxEnterD0(&d));
  auto first = receive(d);
  CHECK(AxArrival(&d.session,first,1));
  CHECK(AxLeaveD0(&d,0) && d.phase == AxSuspended);
  CHECK(!d.session.owner && !d.session.ready && !d.session.pending);
  CHECK(d.capacity == 64 && !AxOpenD0(&d,&file));
  CHECK(AxEnterD0(&d));
  auto next = receive(d);
  CHECK(next > first && !AxCleanup(&d.session,&file,first));
  CHECK(!AxArrival(&d.session,first,1));
  CHECK(AxLeaveD0(&d,1) && d.phase == AxFinalExit && d.windowBytes);
  CHECK(!AxOpenD0(&d,&file) && AxRelease(&d) && !d.windowBytes && !d.capacity);
  AxResources changed = good;
  changed.capacity = 128;
  CHECK(AxPrepare(&d,&changed) && AxEnterD0(&d));
  CHECK(receive(d) > next && d.session.capacity == 128);
}

void faults() {
  AxLifecycle early{};
  CHECK(!AxEnterD0(&early) && !AxPrepare(&early,&good));
  for (int action = 0; action < 4; ++action) {
    AxLifecycle d{};
    CHECK(AxPrepare(&d,&good) && AxEnterD0(&d));
    auto gen = receive(d);
    if (action == 0) CHECK(!AxRelease(&d));
    if (action == 1) CHECK(!AxPrepare(&d,&good));
    if (action == 2) CHECK(!AxEnterD0(&d));
    if (action == 3) CHECK(AxLeaveD0(&d,1) && !AxEnterD0(&d));
    CHECK(d.phase == AxFaulted && !d.capacity && !d.windowBytes);
    CHECK(!AxRelease(&d) && !AxOpenD0(&d,&file) && !AxArrival(&d.session,gen,1));
  }
}

void removal() {
  std::array<int,5> order{0,1,2,3,4};
  do {
    AxLifecycle d{};
    CHECK(AxPrepare(&d,&good) && AxEnterD0(&d));
    const auto gen = receive(d);
    bool live = true;
    for (auto event : order) {
      switch (event) {
      case 0: CHECK(bool(AxArrival(&d.session,gen,1)) == live); break;
      case 1: CHECK(bool(AxCleanup(&d.session,&file,gen)) == live); live = false; break;
      case 2: AxRemove(&d); live = false; break;
      case 3: AxLeaveD0(&d,1); live = false; break;
      case 4: AxRelease(&d); live = false; break;
      }
      if (!live) CHECK(!d.session.owner && !d.session.pending && !d.session.ready);
    }
    AxRemove(&d);
    CHECK(AxLeaveD0(&d,1) && AxRelease(&d) && d.phase == AxRemoved);
    CHECK(!AxPrepare(&d,&good) && !AxEnterD0(&d) && !AxOpenD0(&d,&file));
    CHECK(d.phase == AxRemoved && !d.windowBytes && !d.capacity && d.session.revoked);
  } while (std::next_permutation(order.begin(),order.end()));
}
} // namespace

int main() {
  resources();
  sleepAndRebalance();
  faults();
  removal();
}
