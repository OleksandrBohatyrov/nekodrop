// SPDX-License-Identifier: GPL-2.0-only
#include "fixtures.h"
#include "mock.h"
#include "../../src/rtw89_txrx.h" // existing BE pure helpers only

#include <iostream>
#include <string_view>
#include <utility>

#ifdef HAVE_DEVOURER_REFERENCE
void compare_devourer();
#endif

namespace {
using namespace axlab;
using namespace axlab::fixtures;

struct Rig {
  MockPcie bus;
  MockPower power;
  MockFirmware firmware;
  DmaModel dma{bus, power, firmware};

  void expect_failure(Error error) {
    CHECK(dma.shutdown() == error);
    CHECK(dma.state() == State::quarantined);
    CHECK(dma.holds_token());
    const auto count = bus.log.size();
    const auto calls = power.calls;
    CHECK(dma.shutdown() == error);
    CHECK(bus.log.size() == count && power.calls == calls);
    CHECK(dma.adopt() == Error::invalid_state);
  }
};

void tx() {
  CHECK(encode(unicast) == expected);
  const auto small = encode({1, 0, 0, 4, 0, 0});
  CHECK(small && (*small)[8] == 1 && (*small)[49] == 0x80);
  CHECK((*small)[26] == 4 && (*small)[56] == 1 && (*small)[59] == 0x80);
}

void rx() {
  const Rx first{16, 3, 0x104, 2, false, true, false, false};
  const Rx second{40, 2, 0x87, 1, true, false, true, true};
  CHECK(decode(short_rx) == first);
  CHECK(decode(long_rx) == second);
  auto bytes = long_rx;
  bytes[13] = 2;
  const auto crc = decode(bytes);
  CHECK(crc && crc->crc_error && !crc->icv_error);
  bytes[13] = 4;
  const auto icv = decode(bytes);
  CHECK(icv && !icv->crc_error && icv->icv_error);
}

void invalid() {
  for (auto bytes : {std::span<const uint8_t>(short_rx), std::span<const uint8_t>(long_rx)})
    for (size_t n = 0; n < bytes.size(); ++n)
      CHECK(!decode(bytes.first(n)));
  auto bytes = short_rx;
  bytes[0] = 0;
  CHECK(!decode(bytes));
  bytes = short_rx;
  bytes[1] = 0x40; // unresolved shift
  CHECK(!decode(bytes));
  bytes = short_rx;
  bytes[2] = 0x80; // MAC info
  CHECK(!decode(bytes));
  bytes = short_rx;
  bytes[3] = 1; // PPDU
  CHECK(!decode(bytes));
  bytes[3] = 0x70; // driver info larger than buffer
  CHECK(!decode(bytes));
  for (auto field : {&Tx::length, &Tx::mac_id, &Tx::sequence, &Tx::rate, &Tx::page}) {
    auto bad = unicast;
    bad.*field = UINT32_MAX;
    CHECK(!encode(bad));
  }
}

void bounds() {
  CHECK(encode({1, 127, 4095, 511, 511, UINT32_MAX}));
  CHECK(encode({0x3fff, 0, 0, 0, 0, 0xffffc001}));
  CHECK(!encode({0x3fff, 0, 0, 0, 0, 0xffffc002}));
  CHECK(!encode({0, 0, 0, 0, 0, 0}));
  CHECK(!encode({0x4000, 0, 0, 0, 0, 0}));
  CHECK(!encode({1, 128, 0, 0, 0, 0}));
  CHECK(!encode({1, 0, 4096, 0, 0, 0}));
  CHECK(!encode({1, 0, 0, 512, 0, 0}));
  CHECK(!encode({1, 0, 0, 0, 512, 0}));
  CHECK(!encode({1, 0, 0, 0, 0, 1ull << 32}));
  CHECK(!encode({2, 0, 0, 0, 0, UINT64_MAX}));
  Rig r;
  r.bus.bytes = 0x131f;
  CHECK(r.dma.adopt() == Error::small_window);
  CHECK(!r.dma.holds_token() && r.bus.log.empty());
}

void selection() {
  CHECK((lenovo == Identity{0x10ec, 0x8852, 0x485217aa, 0}));
  for (uint16_t device : std::array<uint16_t, 7>{0xb852,0xb85b,0xc852,0x8922,0x892b,0xa85a,0xb851}) {
    Rig r;
    r.bus.id.device = device;
    CHECK(r.dma.adopt() == Error::wrong_device);
    CHECK(!r.dma.holds_token() && r.bus.log.empty());
  }
  Rig r;
  r.bus.id.vendor = 0;
  CHECK(r.dma.adopt() == Error::wrong_device);
  r.bus.id = lenovo;
  r.bus.id.subsystem ^= 1;
  CHECK(r.dma.adopt() == Error::wrong_device);
  r.bus.id = lenovo;
  r.bus.id.revision = 1;
  CHECK(r.dma.adopt() == Error::wrong_device);
  r.bus.id = lenovo;
  r.firmware.supported = false;
  CHECK(r.dma.adopt() == Error::unsupported);
  CHECK(r.dma.state() == State::initial && r.bus.log.empty() && r.power.calls == 0);
}

void shutdown() {
  static_assert(static_cast<uint16_t>(Reg::init) == 0x1000);
  static_assert(static_cast<uint16_t>(Reg::stop1) == 0x1010);
  static_assert(static_cast<uint16_t>(Reg::stop2) == 0x1310);
  static_assert(static_cast<uint16_t>(Reg::busy1) == 0x101c);
  static_assert(static_cast<uint16_t>(Reg::busy2) == 0x131c);
  static_assert(stop_a[5].mask == 0x7ff00 && stop_a[6].mask == 3 && stop_a[7].mask == 3);
  Rig r;
  r.bus.words = {{Reg::init, 0xffffffff}, {Reg::stop1, 0x80}, {Reg::stop2, 0x10},
                 {Reg::busy1, 0x80}, {Reg::busy2, 0x10}};
  CHECK(r.dma.adopt() == Error::none);
  CHECK(r.dma.shutdown() == Error::none);
  const std::array<Step, 8> trace{{
    {Action::set, Reg::stop1, 0x80000}, {Action::set, Reg::stop1, 0x100000},
    {Action::clear, Reg::init, 0x2800}, {Action::set, Reg::stop1, 0x7ff00},
    {Action::set, Reg::stop2, 3}, {Action::poll, Reg::busy1, 0},
    {Action::poll, Reg::busy2, 0}, {Action::poll, Reg::busy1, 0}
  }};
  CHECK(r.bus.log.size() == trace.size());
  for (size_t i = 0; i < trace.size(); ++i)
    CHECK(r.bus.log[i].step == trace[i]);
  CHECK(r.bus.words[Reg::init] == 0xffffd7ff);
  CHECK(r.bus.words[Reg::stop1] == 0x1fff80 && r.bus.words[Reg::stop2] == 0x13);
  CHECK(r.bus.now == 0 && r.power.calls == 1);
}

void timeout() {
  // Exercise every busy bit separately, including ACH4..7, CH10/11 and RX.
  for (const auto& [reg, mask] : std::array<std::pair<Reg, uint32_t>, 2>{{
           {Reg::busy1, 0x7ff03}, {Reg::busy2, 3}}}) {
    for (uint32_t bit = 1; bit <= mask; bit <<= 1) {
      if (!(bit & mask)) continue;
      Rig r;
      r.bus.words[reg] = bit;
      r.bus.clear_at_us[reg] = 101;
      CHECK(r.dma.adopt() == Error::none);
      r.expect_failure(Error::timeout);
      CHECK(r.bus.now == 100 && r.bus.log.back().step.reg == reg && r.power.calls == 0);
    }
  }
  Rig r;
  r.bus.words = {{Reg::busy1, 0x100}, {Reg::busy2, 2}};
  r.bus.clear_at_us = {{Reg::busy1, 100}, {Reg::busy2, 130}};
  CHECK(r.dma.adopt() == Error::none);
  CHECK(r.dma.shutdown() == Error::none);
  CHECK(r.bus.now == 130 && !r.dma.holds_token());
}

void loss() {
  for (size_t i = 1; i <= 8; ++i) {
    Rig r;
    r.bus.fail_on = i;
    CHECK(r.dma.adopt() == Error::none);
    r.expect_failure(Error::device_lost);
    CHECK(r.bus.log.size() == i && r.bus.log.back().result == Error::device_lost);
    CHECK(r.power.calls == 0);
  }
  Rig r;
  CHECK(r.dma.adopt() == Error::none);
  r.bus.id.device = 0xc852;
  r.expect_failure(Error::wrong_device);
  CHECK(r.bus.log.empty());
  Rig polling;
  polling.bus.words[Reg::busy1] = 0x100;
  polling.bus.fail_on = 8; // device disappears during the third poll
  CHECK(polling.dma.adopt() == Error::none);
  polling.expect_failure(Error::device_lost);
  CHECK(polling.bus.now == 20 && polling.power.calls == 0);
}

void cleanup() {
  Rig r;
  CHECK(r.dma.shutdown() == Error::invalid_state);
  CHECK(r.dma.adopt() == Error::none && r.dma.holds_token());
  CHECK(r.dma.adopt() == Error::invalid_state);
  CHECK(r.dma.shutdown() == Error::none);
  CHECK(r.dma.state() == State::closed && !r.dma.holds_token());
  CHECK(r.dma.shutdown() == Error::none);
  CHECK(r.bus.log.size() == 8 && r.power.calls == 1);
  CHECK(r.dma.adopt() == Error::invalid_state);

  Rig write;
  write.bus.fail_on = 5;
  write.bus.fault = Error::access_failed;
  CHECK(write.dma.adopt() == Error::none);
  write.expect_failure(Error::access_failed);
  CHECK(write.power.calls == 0 && write.bus.log.size() == 5);

  Rig power;
  power.power.result = Error::power_failed;
  CHECK(power.dma.adopt() == Error::none);
  power.expect_failure(Error::power_failed);
  CHECK(power.power.calls == 1);
}

void regression() {
  // Exercise existing RTL8922A v2 helpers with separate BE fixtures.
  static_assert(sizeof(rtw89::TxWdBodyV2) == 32 && sizeof(rtw89::RxDescShortV2) == 24);
  std::array<uint8_t, 24> bytes{};
  bytes[0] = 23;
  bytes[12] = 0x40;
  bytes[13] = 4;
  const auto be = rtw89::query_rxdesc_v2(bytes.data());
  CHECK(be.pkt_size == 23 && be.crc32_err && be.addr1_match && !be.icv_err);
  std::array<uint8_t, 12> addr{};
  uint8_t count = 0;
  CHECK(rtw89::fill_txaddr_info_v1(addr.data(), 2045, 0x12340000, count) == 12);
  const std::array<uint8_t, 12> split{0xfc,7,0,0,0x34,0x12, 1,0x80,0xfc,7,0x34,0x12};
  CHECK(count == 2 && addr == split);
}
} // namespace

int main(int argc, char** argv) {
  const struct { std::string_view name; void (*run)(); } suites[]{
      {"tx", tx}, {"rx", rx}, {"invalid", invalid}, {"bounds", bounds},
      {"selection", selection}, {"shutdown", shutdown}, {"timeout", timeout},
      {"loss", loss}, {"cleanup", cleanup}, {"regression", regression},
#ifdef HAVE_DEVOURER_REFERENCE
      {"devourer", compare_devourer},
#endif
  };
  if (argc > 2) return 2;
  bool ran = false;
  for (const auto& suite : suites) {
    if (argc == 2 && suite.name != argv[1]) continue;
    try {
      suite.run();
      ran = true;
      std::cout << "PASS " << suite.name << '\n';
    } catch (const std::exception& e) {
      std::cerr << "FAIL " << suite.name << " " << e.what() << '\n';
      return 1;
    }
  }
  return ran ? 0 : 2;
}
