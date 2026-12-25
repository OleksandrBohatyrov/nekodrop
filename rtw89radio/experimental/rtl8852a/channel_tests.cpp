// SPDX-License-Identifier: GPL-2.0-only
#include "channel.h"
#include <cstdio>
#include <cstdlib>

using namespace axlab;
using namespace axlab::channel;
using namespace axlab::transport;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#x); \
  std::exit(1); } } while (false)

namespace {
constexpr std::array windows{Window{2,0x10000,0x1320,true}};
constexpr Resources good{lenovo,17,windows,{Origin::device_logical,0xffff0000,65536}};
constexpr Frame request{65,88,52,72,1,1,0,0, 1,0,0,0,0,0,0,0,
                        1,0,0,0,0,0,0,0, 0x34,0x12,0,0,0x78,0x56,0,0};
constexpr Frame pending{65,88,52,72,1,1,2,0, 1,0,0,0,0,0,0,0,
                        1,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0};

Status send(Client& c, Endpoint& e, Op op, uint32_t offset = 0, uint32_t size = 0) {
  const auto q = c.request(op,offset,size).value();
  const auto r = e.dispatch(q).value();
  return c.accept(r).value();
}

void malformed() {
  Lab lab;
  Owner owner(lab,good);
  Endpoint e(owner,17);
  const auto count = owner.operations();
  for (std::size_t n = 0; n < request.size(); ++n) {
    CHECK(!e.dispatch(Bytes(request).first(n)));
    Client c(1);
    CHECK(c.request(Op::receive,0,1));
    CHECK(!c.accept(Bytes(pending).first(n)) && c.closed());
  }
  std::array<uint8_t,33> extra{};
  for (std::size_t i = 0; i < request.size(); ++i) extra[i] = request[i];
  CHECK(!e.dispatch(extra));
  for (unsigned i = 0; i < 24; ++i) {
    auto bad = request;
    bad[i] ^= 0x80;
    CHECK(!e.dispatch(bad));
  }
  for (unsigned i = 0; i < 32; ++i) {
    Client c(1);
    CHECK(c.request(Op::receive,0,1));
    auto bad = pending;
    bad[i] ^= 0x80;
    CHECK(!c.accept(bad) && c.closed() && !c.request(Op::close));
  }
  auto bad = request;
  bad[5] = 3; // close with nonzero payload
  CHECK(!e.dispatch(bad));
  bad = request;
  bad[30] = 1;
  CHECK(!e.dispatch(bad));
  bad = request;
  bad[28] = bad[29] = 0;
  CHECK(!e.dispatch(bad));
  bad = request;
  bad[24] = bad[25] = bad[26] = bad[27] = 255;
  CHECK(!e.dispatch(bad));
  CHECK(owner.operations() == count && e.dispatch(request) == pending);
  CHECK(!e.dispatch(request));
  Client confused(1);
  CHECK(confused.request(Op::receive,0,1));
  bad = pending;
  bad[6] = 1; // only the producer may complete RX
  CHECK(!confused.accept(bad) && confused.closed());
}

void replay() {
  Lab lab;
  Owner owner(lab,good);
  Endpoint e(owner,17);
  Client c(e.generation());
  CHECK(send(c,e,Op::receive,0,1) == Status::pending);
  auto poll = c.request(Op::poll).value();
  auto first = e.dispatch(poll).value();
  CHECK(c.accept(first) == Status::pending);
  CHECK(!c.accept(first) && !e.dispatch(poll));
  CHECK(e.arrive(1,1));
  CHECK(c.request(Op::poll));
  CHECK(!c.accept(first) && c.closed());
  CHECK(e.disconnect());

  Endpoint next(owner,17);
  Client other(next.generation());
  CHECK(other.request(Op::receive,0,1));
  CHECK(!other.accept(pending) && other.closed());
  CHECK(!next.dispatch(poll));
  Client overlong(next.generation());
  CHECK(overlong.request(Op::receive,0,1));
  std::array<uint8_t,33> large{};
  for (std::size_t i = 0; i < pending.size(); ++i) large[i] = pending[i];
  large[8] = 2;
  CHECK(!overlong.accept(large) && overlong.closed());
}

void exchange() {
  Lab lab;
  Owner owner(lab,good);
  Endpoint wrong(owner,18);
  CHECK(!wrong.generation() && !wrong.dispatch(request) && !owner.operations());
  Endpoint e(owner,17);
  Endpoint competitor(owner,17);
  CHECK(!competitor.generation() && !competitor.dispatch(request));
  Client c(e.generation());
  CHECK(!c.request(Op::poll) && !c.request(Op::receive,0,0));
  CHECK(!c.request(Op::receive,UINT32_MAX,2));
  CHECK(c.request(Op::receive,0x1234,0x5678) == request);
  CHECK(!c.request(Op::close) && !c.accept({}) && c.closed());
  CHECK(e.dispatch(request) == pending);
  CHECK(e.disconnect() && !owner.retained()); // lost reply
  Endpoint next(owner,17);
  CHECK(!next.dispatch(request) && !next.arrive(1,1));
  Client active(next.generation());
  CHECK(send(active,next,Op::receive,65535,2) == Status::rejected);
  CHECK(send(active,next,Op::receive,65535,1) == Status::pending);
  CHECK(!active.request(Op::receive,0,1));
  CHECK(send(active,next,Op::poll) == Status::pending);
  CHECK(!next.arrive(1,2) && !next.arrive(2,1));
  CHECK(next.arrive(2,2) && !next.arrive(2,2));
  CHECK(send(active,next,Op::poll) == Status::ok);
  CHECK(!active.request(Op::poll));
  CHECK(send(active,next,Op::receive,0,1) == Status::pending);
  CHECK(!next.arrive(2,2));
  CHECK(send(active,next,Op::close) == Status::ok);
  CHECK(active.closed() && !owner.retained() && !next.arrive(2,5));
}

void faults() {
  Lab lab;
  Owner owner(lab,good);
  {
    Endpoint e(owner,17);
    Client c(e.generation());
    CHECK(send(c,e,Op::receive,0,1) == Status::pending);
  }
  CHECK(!owner.retained());
  Endpoint e(owner,17);
  Client c(e.generation());
  CHECK(send(c,e,Op::receive,0,1) == Status::pending);
  auto n = owner.operations();
  owner.revoke();
  CHECK(!e.arrive(e.generation(),1));
  CHECK(send(c,e,Op::poll) == Status::failed && c.closed());
  CHECK(!e.disconnect() && owner.operations() == n && owner.retained());
  Endpoint blocked(owner,17);
  CHECK(!blocked.generation());
  Lab separate;
  Owner failed(separate,good,{0,0,Error::power_failed});
  Endpoint f(failed,17);
  Client client(f.generation());
  CHECK(send(client,f,Op::close) == Status::failed);
  CHECK(client.closed() && failed.retained() && failed.cleanup() == Error::power_failed);
}
} // namespace

int main() {
  malformed();
  replay();
  exchange();
  faults();
}
