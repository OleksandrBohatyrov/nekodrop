// SPDX-License-Identifier: GPL-2.0-only
// PCIe trace expectations derived from Realtek rtw8852a.c:166-394.
#include "power.h"
#include "fixtures.h"
#include <iostream>

namespace {
using namespace axlab;
using namespace axlab::power;
Scenario valid(unsigned cv = 0) {
  Scenario s;
  s.cv = cv;
  s.probe_done = s.pcie_ready = s.shutdown_confirmed = true;
  s.reply_us = {0,0,0};
  return s;
}

void reference(unsigned cv) {
  MockPcie bus;
  Model m(bus, valid(cv));
  for (auto a : {0x88u,0x2a2u,0x24u,0x83u,0x71u,0x91u,2u,0x82u,0x2f0u,0x2f1u})
    CHECK(m.seed(a, 0xff) == Error::none);
  CHECK(m.seed(5,0xfc) == Error::none && m.seed(0x2a0,0xfd) == Error::none);
  CHECK(m.finish_model() == Error::invalid_state);
  CHECK(m.start() == Error::none && m.phase() == Phase::on);
  CHECK(m.start() == Error::invalid_state && m.seed(0,0) == Error::invalid_state);
  CHECK(m.bytes()[0xaf] == 0x81);
  CHECK(m.finish_model() == Error::none && m.phase() == Phase::closed);
  CHECK(m.finish_model() == Error::none && m.start() == Error::invalid_state);
  // Independent expected (address << 8 | resulting byte) for the seeds above.
  std::vector<unsigned> writes{
    0x05e4,0x0564,0x0560,0x0603,0x0561,
    0x88ff,0x88fe,0x88ff,0x88fe,0x88ff,
    0x83bf,0x8020,0x24e0,0x2a0ff,0x2a21f,0x71ef};
  if (cv == 0) writes.insert(writes.end(), {0x1004,0x2a03f});
  if (cv == 1) writes.insert(writes.begin(),0xc640);
  writes.insert(writes.end(), {0xaf81,0x2f000,0x2f100,0x0603,0x02fc,
                               0x82fc,0x0562,0x91fe,0x9210,0x0564,0xaf80});
  std::vector<unsigned> observed, polls;
  size_t states = 0;
  const auto& t = m.trace();
  for (size_t i = 0; i < t.size(); ++i) {
    const auto& e = t[i];
    CHECK(e.us == 0 && e.result == Error::none);
    if (e.op == Op::status) {
      CHECK(e.width == 4 && e.address == 0x3f0 && e.mask == 0x300);
      ++states;
      continue;
    }
    CHECK(e.width == 1);
    if (e.op == Op::poll) polls.push_back((e.address << 8) | e.after);
    if (e.op == Op::write) {
      CHECK(i && t[i-1].op == Op::read && t[i-1].address == e.address);
      CHECK(t[i-1].after == e.before && ((e.before ^ e.after) & ~e.mask) == 0);
    }
    if (e.op == Op::write || e.op == Op::notify)
      observed.push_back((e.address << 8) | e.after);
  }
  CHECK(states == 2 && observed == writes);
  CHECK((polls == std::vector<unsigned>{0x602,0x560,0x560}));
}

void guards() {
  MockPcie bus;
  for (unsigned w : {0u,2u,4u}) CHECK(Model::validate(Op::write,5,w,6) == Error::bad_width);
  CHECK(Model::validate(Op::status,0x3f0,1,0x400) == Error::bad_width);
  CHECK(Model::validate(Op::poll,5,1,6) == Error::none);
  CHECK(Model::validate(Op::poll,5,1,5) == Error::small_window);
  CHECK(Model::validate(Op::read,UINT32_MAX,1,UINT32_MAX) == Error::small_window);
  auto reject = [&](Scenario s, Error error) {
    Model m(bus,s);
    CHECK(m.start() == error && m.phase() == Phase::fault && m.trace().empty());
    CHECK(m.finish_model() == error);
  };
  auto s = valid();
  s.cv.reset();
  reject(s,Error::unknown_cv);
  reject(valid(6),Error::unsupported);
  s = valid();
  s.firmware_ready = true;
  reject(s,Error::unsupported);
  s = valid();
  s.probe_done = false;
  reject(s,Error::missing_dependency);
  s = valid();
  s.pcie_ready = false;
  reject(s,Error::missing_dependency);
  bus.id.device = 0xb852;
  reject(valid(),Error::wrong_device);
  bus.id = lenovo;
  bus.bytes = 0x3f3;
  Model small(bus,valid());
  CHECK(small.start() == Error::small_window);
  bus.bytes++;
  Model active(bus,valid());
  CHECK(active.seed(0x3f1,1) == Error::none && active.start() == Error::invalid_state);
  Model exact(bus,valid());
  CHECK(exact.start() == Error::none);
  bus.id.revision++;
  CHECK(exact.finish_model() == Error::wrong_device && exact.phase() == Phase::quarantined);
}

void timing() {
  for (size_t i = 0; i < 3; ++i) {
    auto s = valid();
    s.reply_us[i] = 2000001;
    MockPcie bus;
    Model m(bus,s);
    CHECK(m.start() == (i == 2 ? Error::none : Error::timeout));
    CHECK(m.finish_model() == Error::timeout && bus.now == 2000000);
    CHECK(m.trace().back().result == Error::timeout);
  }
  auto s = valid();
  s.reply_us = {1,2000000,2000};
  MockPcie a,b;
  Model x(a,s), y(b,s);
  CHECK(x.start() == Error::none && y.start() == Error::none);
  CHECK(x.finish_model() == Error::none && y.finish_model() == Error::none);
  CHECK(a.now == 2003000 && x.trace() == y.trace());
}

void faults(unsigned cv) {
  auto s = valid(cv);
  s.reply_us = {1000,1000,1000};
  MockPcie bus;
  Model ok(bus,s);
  CHECK(ok.start() == Error::none);
  const auto boundary = ok.trace().size();
  CHECK(ok.finish_model() == Error::none);
  for (auto error : {Error::access_failed,Error::device_lost,Error::cancelled}) {
    for (size_t i=1; i<=ok.trace().size(); ++i) {
      MockPcie target;
      s.interrupt_at = i;
      s.interrupt = error;
      Model m(target,s);
      CHECK(m.seed(5,0xa0) == Error::none);
      const auto initial = m.bytes();
      if (i <= boundary) {
        CHECK(m.start() == error && m.phase() == Phase::fault);
        CHECK(m.bytes() == initial);
      } else {
        CHECK(m.start() == Error::none && m.finish_model() == error);
        CHECK(m.phase() == Phase::quarantined);
      }
      CHECK(m.finish_model() == error && m.start() == Error::invalid_state);
      CHECK(m.trace().size() == i && m.trace().back().result == error);
    }
  }
}

void integration() {
  for (unsigned mode : {0u,1u,2u,3u}) {
    MockPcie bus,other;
    MockFirmware fw;
    auto s = valid();
    s.shutdown_confirmed = mode != 1;
    Model m(bus,s);
    DmaModel dma(bus,m,fw), wrong(other,m,fw);
    CHECK(dma.adopt() == Error::invalid_state);
    CHECK(m.start() == Error::none && wrong.adopt() == Error::invalid_state);
    CHECK(dma.adopt() == Error::none && m.phase() == Phase::bound);
    CHECK(m.finish_model() == Error::invalid_state);
    const auto before = m.trace().size();
    if (mode == 2) bus.words[Reg::busy2] = 1;
    if (mode == 3) bus.fail_on = 1;
    const auto result = std::array{Error::none, Error::missing_dependency,
                                   Error::timeout, Error::device_lost}[mode];
    CHECK(dma.shutdown() == result && dma.shutdown() == result);
    CHECK(m.finish_model() == result && dma.holds_token() == (mode != 0));
    CHECK(m.phase() == (mode ? Phase::quarantined : Phase::closed));
    if (mode >= 2) CHECK(m.trace().size() == before);
  }
}
} // namespace

int main() {
  try {
    for (unsigned cv=0; cv<6; ++cv) { reference(cv); faults(cv); }
    guards();
    timing();
    integration();
    std::cout << "PASS AX power simulation\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
