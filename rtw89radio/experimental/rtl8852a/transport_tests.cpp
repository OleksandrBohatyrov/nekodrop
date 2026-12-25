// SPDX-License-Identifier: GPL-2.0-only
#include "transport.h"
#include <cstdio>
#include <cstdlib>

using namespace axlab;
using namespace axlab::transport;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); \
  std::exit(1); } } while (false)

int main() {
  constexpr Window bar{2, 0x10000, 0x1320, true};
  constexpr Window large{0, 0x20000, 0x8000, true};
  constexpr std::array windows{large, bar};
  constexpr Buffer buf{Origin::device_logical, 0xffff0000, 65536};
  const Resources good{lenovo, 17, windows, buf};
  auto reject = [](Resources r) {
    Lab lab;
    Owner d(lab,r);
    CHECK(d.phase() == Phase::rejected && !d.open(r.instance));
    CHECK(!d.retained() && !d.operations());
  };
  auto wrong = good;
  wrong.id.revision++;
  reject(wrong);
  reject({lenovo, 0, windows, buf});
  reject({lenovo, 17, {}, buf});
  for (Window w : {large, Window{2,0,0x131f,true}, Window{2,0,0x1320,false},
                   Window{2,UINT64_MAX-3,0x1320,true}, Window{2,1,0x1320,true},
                   Window{2,0x20000,0x1320,true}}) {
    const std::array bad{large,w};
    reject({lenovo,17,bad,buf});
  }
  const std::array duplicate{bar,bar};
  reject({lenovo,17,duplicate,buf});
  for (Buffer b : {Buffer{Origin::pfn,1,1}, Buffer{Origin::cpu_virtual,1,1},
                   Buffer{buf.origin,0,0}, Buffer{buf.origin,buf.base,65537},
                   Buffer{buf.origin,UINT64_MAX,2}, Buffer{buf.origin,1,UINT64_MAX}})
    reject({lenovo,17,windows,b});

  Lab lab;
  Owner d(lab,good);
  Owner unplug(lab,good);
  CHECK(!d.open(18) && !d.operations());
  auto a = d.open(17).value();
  CHECK(d.retained() && !d.open(17));
  CHECK(!unplug.open(17) && !unplug.operations());
  CHECK(!d.rx({18,a.generation},0,1));
  CHECK(!d.rx(a,0,0) && !d.rx(a,0,65536) && !d.rx(a,65535,2));
  CHECK(!d.rx(a,UINT64_MAX,2) && !d.rx(a,65536,1));
  auto last = d.rx(a,65535,1).value();
  const rings::Descriptor expected{1,0,0,0,255,255,255,255};
  CHECK(last.bd == expected && !d.rx(a,0,1));
  CHECK(!d.complete(a,0) && d.complete(a,last.sequence));
  CHECK(!d.complete(a,last.sequence));
  auto stale = d.rx(a,0,65535).value();
  CHECK(!d.complete(a,last.sequence));
  CHECK(d.close(a) && !d.retained());
  auto b = d.open(17).value();
  CHECK(a != b && !d.close(a) && !d.rx(a,0,1));
  auto fresh = d.rx(b,0,1).value();
  CHECK(!d.complete(a,stale.sequence) && !d.complete(a,fresh.sequence));
  CHECK(!d.complete(b,stale.sequence));
  d.d0_exit();
  CHECK(!d.complete(b,fresh.sequence) && !d.open(17) && !d.retained());
  CHECK(d.phase() == Phase::retired);

  auto c = unplug.open(17).value();
  CHECK(c != a);
  auto item = unplug.rx(c,0,8).value();
  auto before = unplug.operations();
  unplug.revoke();
  unplug.d0_exit();
  CHECK(!unplug.complete(c,item.sequence) && !unplug.close(c));
  CHECK(!unplug.rx(c,0,1) && !unplug.open(17));
  CHECK(unplug.retained() && unplug.operations() == before);
  CHECK(unplug.phase() == Phase::quarantined);

  Owner replacement(lab,good);
  CHECK(!replacement.open(17) && !replacement.operations());
  Lab crashed;
  {
    Owner abandoned(crashed,good);
    CHECK(abandoned.open(17));
  }
  Owner restarted(crashed,good);
  CHECK(!restarted.open(17) && !restarted.operations());

  Lab busy;
  Owner timeout(busy,good,{rtl8852a::rx_queues});
  CHECK(!timeout.open(17) && timeout.primary() == Error::timeout);
  CHECK(timeout.cleanup() == Error::timeout && timeout.retained());
  // Both attempts above time out at the same poll. Lose the device on
  // the first operation of the second attempt.
  Lab interrupted;
  Owner both(interrupted,good,{rtl8852a::rx_queues,timeout.operations()/2 + 1});
  CHECK(!both.open(17) && both.primary() == Error::timeout);
  CHECK(both.cleanup() == Error::device_lost && both.retained());

  for (std::size_t i = 1; i <= 2 * stop_a.size(); ++i) {
    Lab scenario;
    Owner lost(scenario,good,{0,i});
    auto l = lost.open(17);
    if (i <= stop_a.size()) CHECK(!l && lost.primary() == Error::device_lost);
    else CHECK(l && !lost.close(*l) && lost.cleanup() == Error::device_lost);
    lost.d0_exit();
    CHECK(lost.retained() && !lost.open(17) && lost.operations() == i);
  }
  Lab failure;
  Owner failed(failure,good,{0,0,Error::power_failed});
  CHECK(!failed.close(failed.open(17).value()));
  CHECK(failed.cleanup() == Error::power_failed && failed.retained());
  CHECK(!failed.open(17));
}
