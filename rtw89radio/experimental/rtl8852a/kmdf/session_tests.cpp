// SPDX-License-Identifier: GPL-2.0-only
#include "session.h"
#include "../channel.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>

using namespace axlab;
using namespace axlab::channel;
using namespace axlab::transport;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#x); \
  std::exit(1); } } while (false)

namespace {
int alice, bob;
void parity() {
  constexpr std::array windows{Window{2,0x10000,0x1320,true}};
  const Resources good{lenovo,17,windows,{Origin::device_logical,0xffff0000,65536}};
  Lab lab;
  Owner owner(lab,good);
  Endpoint endpoint(owner,17);
  AxSession s{};
  const auto gen = AxBind(&s,&alice,65536);
  CHECK(gen && gen == endpoint.generation());
  Client c(gen);
  auto send = [&](Op op, Status status, unsigned offset = 0, unsigned length = 0) {
    auto io = c.request(op,offset,length).value();
    const auto original = io;
    const auto before = s;
    CHECK(AxDispatch(&s,&alice,gen,AX_CONTROL,1,io.data(),32,io.data(),32) == AxCancelled);
    CHECK(io == original && s.previous == before.previous && s.owner == before.owner &&
          s.pending == before.pending && s.ready == before.ready && s.capacity == before.capacity);
    const auto reply = endpoint.dispatch(io).value();
    CHECK(AxDispatch(&s,&alice,gen,AX_CONTROL,0,io.data(),32,io.data(),32) == AxAccepted);
    CHECK(io == reply && c.accept(io) == status);
    CHECK(std::all_of(io.begin()+24,io.end(),[](auto b){ return !b; }));
  };
  send(Op::receive,Status::rejected,65535,2);
  send(Op::receive,Status::pending,65535,1);
  send(Op::poll,Status::pending);
  CHECK(!AxArrival(&s,gen,1) && !AxArrival(&s,gen+1,2));
  CHECK(endpoint.arrive(gen,2) && AxArrival(&s,gen,2) && !AxArrival(&s,gen,2));
  send(Op::poll,Status::ok);
  send(Op::receive,Status::pending,0,65535);
  send(Op::close,Status::ok);
  CHECK(!s.owner && !s.pending && !s.capacity && !s.ready && !s.previous);
  CHECK(!AxArrival(&s,gen,5) && !AxCleanup(&s,&alice,gen));
}

void denied() {
  AxSession s{};
  CHECK(!AxBind(&s,nullptr,32) && !AxBind(&s,&alice,0));
  const auto gen = AxBind(&s,&alice,32);
  CHECK(gen && !AxBind(&s,&bob,32) && !AxBind(&s,&alice,32));
  Client c(gen);
  auto q = c.request(Op::receive,0,32).value();
  Frame guard{};
  guard.fill(0xa5);
  auto out = guard;
  auto invoke = [&](const void* file, uint64_t g, uint32_t code, int cancel,
                    size_t n, size_t m) {
    return AxDispatch(&s,file,g,code,cancel,q.data(),n,out.data(),m);
  };
  for (unsigned i = 0; i < 32; ++i)
    CHECK(invoke(&alice,gen,AX_CONTROL ^ (1u<<i),0,32,32) == AxDenied);
  for (auto file : {&bob,static_cast<int*>(nullptr)})
    CHECK(invoke(file,gen,AX_CONTROL,0,32,32) == AxDenied);
  CHECK(invoke(&alice,gen+1,AX_CONTROL,0,32,32) == AxDenied);
  for (size_t n = 0; n <= 33; ++n) {
    if (n == 32) continue;
    CHECK(invoke(&alice,gen,AX_CONTROL,0,n,32) == AxInvalid);
    CHECK(invoke(&alice,gen,AX_CONTROL,0,32,n) == AxInvalid);
  }
  CHECK(AxDispatch(&s,&alice,gen,AX_CONTROL,0,nullptr,32,out.data(),32) == AxInvalid);
  CHECK(AxDispatch(&s,&alice,gen,AX_CONTROL,0,q.data(),32,nullptr,32) == AxInvalid);
  CHECK(invoke(&alice,gen,AX_CONTROL,1,32,32) == AxCancelled);
  CHECK(out == guard && !s.previous && !s.pending);
  CHECK(invoke(&alice,gen,AX_CONTROL,0,32,32) == AxAccepted);
  out = guard;
  CHECK(invoke(&alice,gen,AX_CONTROL,0,32,32) == AxInvalid && out == guard);
  CHECK(!AxCleanup(&s,&bob,gen) && AxCleanup(&s,&alice,gen));
  auto next = AxBind(&s,&alice,32); // reuse file identity, never reuse the generation
  CHECK(next != gen && !AxCleanup(&s,&alice,gen));
  CHECK(invoke(&alice,next,AX_CONTROL,0,32,32) == AxInvalid);
  CHECK(!s.previous && !s.pending && s.owner == &alice);
  AxRevoke(&s);
  CHECK(!AxBind(&s,&bob,32));
  AxSession exhausted{};
  exhausted.generation = UINT64_MAX;
  CHECK(!AxBind(&exhausted,&alice,32));
}

// All serialized orders at the lock boundary. No kernel scheduling assumptions.
void permutations() {
  std::array<int,4> order{0,1,2,3};
  do {
    AxSession s{};
    auto gen = AxBind(&s,&alice,32);
    Client c(gen);
    auto io = c.request(Op::receive,0,1).value();
    CHECK(AxDispatch(&s,&alice,gen,AX_CONTROL,0,io.data(),32,io.data(),32) == AxAccepted);
    CHECK(c.accept(io) == Status::pending);
    auto poll = c.request(Op::poll).value();
    bool live = true, arrived = false;
    for (auto event : order) {
      switch (event) {
      case 0:
        CHECK(bool(AxArrival(&s,gen,1)) == live);
        arrived = live;
        break;
      case 1:
        CHECK(bool(AxCleanup(&s,&alice,gen)) == live);
        live = false;
        break;
      case 2:
        AxRevoke(&s);
        live = false;
        break;
      case 3:
        CHECK(AxDispatch(&s,&alice,gen,AX_CONTROL,0,poll.data(),32,io.data(),32)
              == (live ? AxAccepted : AxDenied));
        if (live) CHECK(c.accept(io) == (arrived ? Status::ok : Status::pending));
        break;
      }
    }
    CHECK(s.revoked && !s.owner && !s.pending && !s.ready && !AxBind(&s,&bob,32));
  } while (std::next_permutation(order.begin(),order.end()));
}
} // namespace

int main() {
  parity();
  denied();
  permutations();
}
