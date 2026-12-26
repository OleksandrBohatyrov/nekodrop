// SPDX-License-Identifier: GPL-2.0-only
#include "duplex_device.h"
#include <algorithm>
#include <atomic>
#include <functional>
#include <thread>

namespace axlab::rings {
namespace {
// The local MinGW standard library does not ship <barrier>.
class Rendezvous {
  const unsigned participants;
  std::atomic<unsigned> waiting{0}, round{0};
public:
  explicit Rendezvous(unsigned count) : participants(count) {}
  void arrive_and_wait() {
    auto current = round.load();
    if (++waiting == participants) {
      waiting = 0;
      ++round;
    } else {
      while (current == round.load()) std::this_thread::yield();
    }
  }
};
}

void duplex_tests(const DuplexDevice::Bytes& packet) {
  using Bytes = DuplexDevice::Bytes;
  Bytes frame(packet.begin()+16,packet.end());
  frame[15] = 1;
  DuplexDevice d, other;
  const auto foreign = other.start();
  auto alien = other.begin(foreign,AxSending,frame).value();
  std::array<int,3> order{0,1,2};
  uint64_t previous = 0;
  AxLease old{};
  do {
    auto gen = d.start();
    CHECK(gen > previous && !d.start() && !d.stop(previous) && !d.remove(previous));
    CHECK(!d.begin(previous,AxReceiving,packet) && !d.begin(gen,AxReceiving,{}));
    CHECK(!d.begin(gen,AxSending,packet) && !d.expire(gen));
    auto tx = d.begin(gen,AxSending,frame).value();
    auto rx = d.begin(gen,AxReceiving,packet).value();
    CHECK(!d.begin(gen,AxSending,frame) && !d.begin(gen,AxReceiving,packet));
    auto forged = tx;
    forged.flow = AxReceiving;
    CHECK(!d.complete(alien) && !d.complete(old) && !d.complete(forged));
    bool closing = false;
    unsigned outstanding = 2;
    for (auto event : order) {
      if (event == 2) {
        closing = true;
        CHECK(d.stop(gen) == !outstanding);
        CHECK(!d.begin(gen,AxSending,frame) && !d.begin(gen,AxReceiving,packet));
      } else {
        const auto lease = event ? rx : tx;
        auto out = d.complete(lease);
        CHECK(closing ? !out : out == (event ? packet : frame));
        CHECK(!d.complete(lease));
        --outstanding;
      }
      CHECK(d.state() == (closing && !outstanding ? AxVacant : AxRingOwned));
    }
    old = tx;
    previous = gen;
  } while (std::next_permutation(order.begin(),order.end()));
  CHECK(other.complete(alien) == frame && other.stop(foreign));

  // Two writers contend for one TX page while RX remains outstanding.
  auto failed = d.start();
  auto held = d.begin(failed,AxReceiving,packet).value();
  Rendezvous compete(2);
  std::optional<AxLease> first, second;
  std::thread one([&]{ compete.arrive_and_wait(); first = d.begin(failed,AxSending,frame); });
  std::thread two([&]{ compete.arrive_and_wait(); second = d.begin(failed,AxSending,frame); });
  one.join();
  two.join();
  CHECK(first.has_value() != second.has_value());
  auto winner = (first ? first : second).value();
  CHECK(!d.complete(winner,Outcome::retry_limit) && d.state() == AxRingOwned);
  auto retry = d.begin(failed,AxSending,frame).value();
  CHECK(!d.complete(winner) && d.complete(held) == packet && d.complete(retry) == frame);
  CHECK(d.stop(failed));
  auto restarted = d.start();
  auto next = d.begin(restarted,AxReceiving,packet).value();
  CHECK(next.serial == held.serial && !d.complete(held) && !d.stop(failed));
  CHECK(d.complete(next) == packet && d.stop(restarted));

  for (bool loss : {false,true}) {
    for (unsigned mask : {1u,2u,3u}) {
      DuplexDevice broken;
      auto gen = broken.start();
      AxLease tx{}, rx{};
      if (mask & 1) tx = broken.begin(gen,AxSending,frame).value();
      if (mask & 2) rx = broken.begin(gen,AxReceiving,packet).value();
      if (loss) CHECK(broken.remove(gen));
      else CHECK(!broken.stop(gen) && broken.expire(gen));
      CHECK(broken.state() == AxQuarantine && !broken.start() && !broken.stop(gen));
      CHECK(!broken.complete(tx) && !broken.complete(rx) && !broken.begin(gen,AxSending,frame));
      CHECK(!broken.begin(gen,AxReceiving,packet) && broken.state() == AxQuarantine);
    }
  }

  // Two simultaneous producers and consumers. Synchronize before either completion.
  auto gen = d.start();
  Rendezvous both(2);
  bool ok[2]{true,true};
  auto worker = [&](AxFlow flow, const Bytes& input) {
    for (unsigned i=0; i<128; ++i) {
      auto bytes = input;
      bytes.back() = static_cast<uint8_t>(i);
      auto ticket = d.begin(gen,flow,bytes);
      both.arrive_and_wait();
      if (!ticket || d.complete(*ticket) != bytes) ok[flow] = false;
      both.arrive_and_wait();
    }
  };
  std::thread a(worker,AxSending,std::cref(frame)), b(worker,AxReceiving,std::cref(packet));
  a.join();
  b.join();
  CHECK(ok[0] && ok[1] && d.stop(gen));

  // Race publication against shutdown. Only an intact pre-stop copy or no copy is legal.
  for (bool loss : {false,true}) {
    DuplexDevice racing;
    auto session = racing.start();
    auto tx = racing.begin(session,AxSending,frame).value();
    auto rx = racing.begin(session,AxReceiving,packet).value();
    Rendezvous ready(3);
    std::optional<Bytes> sent, received;
    std::thread producer([&]{ ready.arrive_and_wait(); sent = racing.complete(tx); });
    std::thread consumer([&]{ ready.arrive_and_wait(); received = racing.complete(rx); });
    ready.arrive_and_wait();
    const bool result = loss ? racing.remove(session) : racing.stop(session);
    producer.join();
    consumer.join();
    CHECK((!sent || sent == frame) && (!received || received == packet));
    CHECK(loss ? result : result == (sent && received));
    CHECK(racing.state() == (loss ? AxQuarantine : AxVacant));
    CHECK(!racing.complete(tx) && !racing.complete(rx));
  }
}
} // namespace axlab::rings
