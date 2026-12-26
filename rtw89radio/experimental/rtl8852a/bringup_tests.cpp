// SPDX-License-Identifier: GPL-2.0-only
#include "bringup.h"
#include "fixtures.h"
#include "offline_link.h"
#include "kmdf/tx_fixture.h"
#include <iostream>
#include <fstream>
#include <string_view>

namespace axlab::rings { void duplex_tests(const std::vector<uint8_t>&); }

namespace {
using namespace axlab::bringup;
namespace compat = axlab::compat;
using compat::Reject;
using axlab::Error;
using axlab::Ownership;
using axlab::MockPcie;
using axlab::Reg;
using axlab::stop_a;
using axlab::tables::Pair;
using axlab::tables::Source;
using axlab::tables::Kind;

constexpr Pair flat[]{{4,1}};
constexpr axlab::buffers::Scenario ready{true,true,0,0,{},{}};
Boot boot() {
  axlab::power::Scenario power;
  power.cv = 1u;
  power.pcie_ready = power.probe_done = power.shutdown_confirmed = true;
  power.reply_us = {0,0,0};
  return {power,ready,{{{1,2},{2,4},{3,0xe0}}},0u};
}

struct Rig {
  MockPcie bus;
  Cycle cycle{bus};
  std::array<uint8_t,2101> image{};
  axlab::efuse::Physical map{};
  axlab::efuse::PhyCap cap{};
  std::array<uint8_t,12> ack{1,1,0,0,12,0,0,0,13,0x52,0,0};
  std::array<uint8_t,4> report{0x35,0,0,0};
  std::array<axlab::rfk::Sample,30> replies{};
  std::array<compat::Candidate,1> devices{{{7,compat::hardware}}};
  Scenario s{boot(),boot(),axlab::lenovo,image,true,map,cap,ready,4,
             ack,report,axlab::fixtures::short_rx,
             {{Source{{Kind::bb,flat}},Source{{Kind::radio_a,flat}},
               Source{{Kind::radio_b,flat}},Source{{Kind::nctl,flat}}}},
             {42,1u,10u},replies,{devices,7},compat::fixture};
  Rig() {
    bus.instance = 7;
    // MFW with one NORMAL CV0 entry and a 2021-byte synthetic section.
    image[0] = 255;
    image[1] = image[17] = image[57] = 1;
    image[20] = 32;
    image[24] = 0x15;
    image[25] = 8;
    image[68] = 0xe5;
    image[69] = 7;

    // Consecutive full blocks through the PCIe MAC. No real factory data.
    map.fill(0xff);
    for (unsigned i=66; i<=128; ++i) {
      const auto offset = 4+10*(i-66);
      map[offset] = static_cast<uint8_t>(i>>4);
      map[offset+1] = static_cast<uint8_t>(i<<4);
      for (unsigned j=0; j<8; ++j) map[offset+2+j] = 0;
      if (i==89) {
        map[offset+4] = 51;
        map[offset+5] = 'U';
        map[offset+6] = 'A';
      }
      if (i==128) map[offset+2] = 2;
    }
  }
  void rejected(Stage stage, Cause why) {
    CHECK(!cycle.start(s));
    CHECK(cycle.failure() && cycle.failure()->point.stage == stage);
    CHECK(cycle.failure()->cause == why);
    CHECK(cycle.phase() == Phase::closed && cycle.shutdown() == Error::none);
    CHECK(!cycle.held() && !cycle.pending_command() && !cycle.pending_page());
  }
};

void normal(Rig& r) {
  auto& c = r.cycle;
  CHECK(c.start(r.s) && c.phase() == Phase::simulated_ready && !c.tx_allowed);
  CHECK(c.held() && !c.pending_command() && !c.pending_page());
  CHECK(!c.failure() && c.chunks() == 4 && !c.start(r.s));
  CHECK(r.bus.log.size() == stop_a.size()*3);
  CHECK(c.shutdown() == Error::none && c.phase() == Phase::closed && !c.held());
  CHECK(c.shutdown() == Error::none && !c.start(r.s));
  CHECK(r.bus.log.size() == stop_a.size()*4);
  for (size_t i=0; i<r.bus.log.size(); ++i) {
    auto expected = stop_a[i%stop_a.size()];
    // MockPcie logs the whole-word read. wait_idle applies the mask afterwards.
    if (expected.action == axlab::Action::poll) expected.mask = 0;
    CHECK(r.bus.log[i].step == expected);
  }
}

void checkpoints() {
  Rig base;
  normal(base);
  const auto& trace = base.cycle.trace();
  CHECK(trace.size() == 37);
  for (auto pass : {Pass::discovery,Pass::full}) {
    size_t index = pass == Pass::discovery ? 1 : 16;
    for (auto stage : {Stage::power_on,Stage::firmware,Stage::arm_stop,Stage::download,
                       Stage::idle,Stage::prepare,Stage::bdram,Stage::fwcmd_only,
                       Stage::h2c_path,Stage::fwdl_path,Stage::sections,Stage::wcpu})
      CHECK((trace[index++] == Point{pass,stage}));
  }
  CHECK(trace[28].stage == Stage::scc && trace[29].stage == Stage::queues);
  CHECK((trace[15] == Point{Pass::discovery,Stage::discovery_off}));
  CHECK((trace[16] == Point{Pass::full,Stage::power_on}));
  for (size_t i=0; i<trace.size(); ++i) {
    for (auto reason : {Error::access_failed,Error::cancelled,Error::device_lost}) {
      Rig r;
      auto& c = r.cycle;
      r.s.interrupt = Interrupt{trace[i],reason};
      CHECK(!c.start(r.s) && c.failure() && c.failure()->point == trace[i]);
      CHECK(c.failure()->cause == Cause{reason} && c.trace().size() == i+1);
      const bool loss = reason == Error::device_lost;
      const bool powered = i != 0 && i != 15;
      const bool armed = (i >= 3 && i < 15) || i >= 18;
      CHECK(c.held() == (loss && armed));
      CHECK(c.phase() == (loss && powered ? Phase::quarantined : Phase::closed));
      const auto count = r.bus.log.size();
      auto stop = c.shutdown();
      CHECK(stop == (loss && powered ? Error::wrong_device : Error::none));
      CHECK(c.shutdown() == stop && r.bus.log.size() == count && !c.start(r.s));
      CHECK(r.bus.ownership() == (loss && powered ? Ownership::quarantined : Ownership::free));
      if (!loss) CHECK(!c.pending_command() && !c.pending_page());
    }
  }
}

void stop_faults() {
  for (const auto& step : stop_a) {
    if (step.action != axlab::Action::poll) continue;
    Rig r;
    CHECK(r.cycle.start(r.s));
    r.bus.words[step.reg] = step.mask;
    r.bus.clear_at_us[step.reg] = r.bus.now+101;
    CHECK(r.cycle.shutdown() == Error::timeout && r.cycle.held());
    CHECK(r.cycle.phase() == Phase::quarantined);
    const auto reads = r.bus.log.size();
    CHECK(r.cycle.shutdown() == Error::timeout && r.bus.log.size() == reads);
  }
  for (size_t n=1; n<=4*stop_a.size(); ++n) {
    Rig r;
    r.bus.fail_on = n;
    r.bus.fault = Error::access_failed;
    const auto block = (n-1)/stop_a.size();
    CHECK(r.cycle.start(r.s) == (block == 3));
    if (block == 0 || block == 2) {
      CHECK(r.cycle.failure()->point.stage == Stage::idle);
      CHECK(r.cycle.failure()->cause == Cause{Error::access_failed});
      CHECK(r.cycle.shutdown() == Error::none && !r.cycle.held());
      CHECK(r.bus.log.size() == n+stop_a.size() && r.bus.ownership() == Ownership::free);
      continue;
    }
    CHECK(r.cycle.shutdown() == Error::access_failed && r.cycle.held());
    CHECK(r.cycle.phase() == Phase::quarantined);
    CHECK(r.cycle.shutdown() == Error::access_failed && r.bus.log.size() == n);
  }
  Rig a;
  a.bus.words[Reg::busy2] = 1;
  CHECK(!a.cycle.start(a.s) && a.cycle.stop_error() == Error::timeout);
  CHECK(a.cycle.failure()->point.stage == Stage::idle && a.cycle.held() && !a.cycle.chunks());
  Rig b;
  CHECK(b.cycle.start(b.s));
  b.bus.words[Reg::busy1] = axlab::rtl8852a::rx_queues;
  b.bus.clear_at_us[Reg::busy1] = b.bus.now+100;
  CHECK(b.cycle.shutdown() == Error::none && !b.cycle.held());
  Rig c;
  c.s.full.power.shutdown_confirmed = false;
  c.s.interrupt = Interrupt{{Pass::full,Stage::tx_page},Error::cancelled};
  CHECK(!c.cycle.start(c.s) && c.cycle.failure()->cause == Cause{Error::cancelled});
  CHECK(c.cycle.shutdown() == Error::missing_dependency && c.cycle.held());
  CHECK(c.cycle.pending_page() && c.cycle.pending_command());
  Rig d;
  d.s.interrupt = Interrupt{{Pass::full,Stage::tx_page},Error::access_failed};
  d.bus.fail_on = 3*stop_a.size()+7;
  d.bus.fault = Error::timeout;
  CHECK(!d.cycle.start(d.s) && d.cycle.failure()->cause == Cause{Error::access_failed});
  CHECK(d.cycle.shutdown() == Error::timeout && d.cycle.held());
  CHECK(d.cycle.pending_command() && d.cycle.pending_page());
}

void blocked(MockPcie& bus, const Scenario& s, Ownership reason) {
  const auto time = bus.now;
  const auto events = bus.log.size();
  Cycle other(bus);
  CHECK(!other.start(s) && other.trace().empty() && !other.held());
  CHECK(other.failure()->point.stage == Stage::acquire && other.failure()->cause == Cause{reason});
  CHECK(other.shutdown() == Error::none && bus.ownership() == reason);
  CHECK(bus.now == time && bus.log.size() == events);
}

void ownership() {
  Rig r;
  Scenario plain = r.s;
  r.s.observe = [&](Point) {
    blocked(r.bus,plain,Ownership::occupied);
    CHECK(r.cycle.shutdown() == Error::invalid_state);
  };
  CHECK(r.cycle.start(r.s));
  blocked(r.bus,plain,Ownership::occupied);
  Rig independent;
  normal(independent);
  CHECK(r.cycle.shutdown() == Error::none);
  Cycle next(r.bus);
  CHECK(next.start(plain) && next.shutdown() == Error::none);
  for (auto point : r.cycle.trace()) {
    struct Injected {};
    Rig x;
    x.s.observe = [point](Point at) { if (at == point) throw Injected{}; };
    try { x.cycle.start(x.s); CHECK(false); } catch (Injected&) {}
    CHECK(x.cycle.phase() == Phase::quarantined && x.cycle.shutdown() == Error::invalid_state);
    blocked(x.bus,plain,Ownership::quarantined);
  }
  for (bool abandon : {false,true}) {
    MockPcie bus;
    bus.instance = 7;
    {
      Cycle owner(bus);
      CHECK(owner.start(plain));
      if (!abandon) {
        bus.words[Reg::busy2] = 1;
        CHECK(owner.shutdown() == Error::timeout);
        blocked(bus,plain,Ownership::quarantined);
      }
    }
    bus.words.clear();
    blocked(bus,plain,Ownership::quarantined);
  }
}

void no_download(const Rig& r, Pass pass, Stage where) {
  CHECK((r.cycle.failure()->point == Point{pass,where}));
  CHECK(r.cycle.failure()->cause == Cause{Error::timeout});
  CHECK(r.cycle.chunks() == (pass == Pass::full ? 2u : 0u));
  for (auto p : r.cycle.trace()) {
    if (p.pass != pass) continue;
    CHECK(p.stage != Stage::fwcmd_only && p.stage != Stage::sections &&
          p.stage != Stage::wcpu && p.stage != Stage::ready);
    if (where == Stage::idle) CHECK(p.stage != Stage::prepare);
  }
}

void preflight() {
  struct Busy { Reg reg; uint32_t bit; };
  for (auto pass : {Pass::discovery,Pass::full}) {
    for (auto busy : {Busy{Reg::busy1,0x100},Busy{Reg::busy1,0x40000},
                      Busy{Reg::busy2,1},Busy{Reg::busy2,2},
                      Busy{Reg::busy1,1},Busy{Reg::busy1,2}}) {
      for (unsigned delay : {100u,101u,201u}) {
        Rig r;
        unsigned start = 0;
        r.s.observe = [&](Point p) {
          if (p == Point{pass,Stage::download}) {
            start = r.bus.now;
            r.bus.words[busy.reg] = busy.bit;
            r.bus.clear_at_us[busy.reg] = start+delay;
          }
          if (p == Point{pass,Stage::idle}) CHECK(r.bus.now-start == 100);
        };
        CHECK(r.cycle.start(r.s) == (delay == 100));
        if (delay > 100) no_download(r,pass,Stage::idle);
        CHECK(r.cycle.shutdown() == (delay > 200 ? Error::timeout : Error::none));
        CHECK(r.bus.ownership() == (delay > 200 ? Ownership::quarantined : Ownership::free));
      }
    }
    for (auto delay : {std::optional<unsigned>{},std::optional{100u},std::optional{101u}}) {
      Rig r;
      auto& b = pass == Pass::full ? r.s.full : r.s.discovery;
      b.bdram_us = delay;
      unsigned start = 0;
      r.s.observe = [&](Point p) {
        if (p == Point{pass,Stage::prepare}) start = r.bus.now;
        if (p == Point{pass,Stage::bdram}) CHECK(r.bus.now-start == 100);
      };
      CHECK(r.cycle.start(r.s) == (delay == 100u));
      if (delay != 100u) no_download(r,pass,Stage::bdram);
      CHECK(r.cycle.shutdown() == Error::none);
    }
    Rig x;
    x.bus.fail_on = (pass == Pass::full ? 2*stop_a.size() : 0)+6;
    CHECK(!x.cycle.start(x.s) && x.cycle.failure()->cause == Cause{Error::device_lost});
    CHECK(x.cycle.stop_error() == Error::wrong_device && x.cycle.held());
    blocked(x.bus,x.s,Ownership::quarantined);
  }
  Rig dual;
  dual.bus.words[Reg::busy2] = 1;
  dual.bus.fail_on = 18; // first cleanup update after five updates, TX1 and eleven TX2 reads
  dual.bus.fault = Error::access_failed;
  CHECK(!dual.cycle.start(dual.s));
  no_download(dual,Pass::discovery,Stage::idle);
  CHECK(dual.cycle.stop_error() == Error::access_failed && dual.cycle.held());
  blocked(dual.bus,dual.s,Ownership::quarantined);

  Rig unrelated;
  unrelated.bus.words[Reg::busy1] = unrelated.bus.words[Reg::busy2] = 0x80000000u;
  normal(unrelated);
}

void identity_tests() {
  for (auto id : {R"(PCI\VEN_10EC&DEV_8852)",R"(PCI\VEN_10EC&DEV_8852&REV_00)",
                  R"(PCI\VEN_10EC&DEV_8852&SUBSYS_485217AA)",
                  R"(PCI\VEN_10EC&DEV_8852&SUBSYS_485217AA&REV_000)",
                  R"(PCI\VEN_10EC&DEV_8852&SUBSYS_485217AB&REV_00)",
                  R"(PCI\VEN_10EC&DEV_8852&SUBSYS_485217AA&REV_01)",
                  R"(PCI\VEN_10EC&DEV_A85A&SUBSYS_485217AA&REV_00)"}) {
    Rig r;
    r.devices[0].hardware_id = id;
    r.rejected(Stage::identity,Reject::hardware_id);
    CHECK(r.bus.log.empty() && r.cycle.trace().empty());
  }
  for (uint16_t dev : std::array<uint16_t,7>{0xa85a,0xb852,0xb85b,0xc852,0x8922,0x892b,0}) {
    Rig r;
    r.bus.id.device = dev;
    r.rejected(Stage::identity,Error::wrong_device);
    Rig other;
    other.s.firmware_target.device = dev;
    other.rejected(Stage::firmware,Error::wrong_device);
  }
  { Rig r; r.bus.id.vendor++; r.rejected(Stage::identity,Error::wrong_device); }
  { Rig r; r.bus.id.subsystem++; r.rejected(Stage::identity,Error::wrong_device); }
  { Rig r; r.s.selection.inventory = {}; r.rejected(Stage::identity,Reject::selection); }
  { Rig r; r.bus.instance = 0; r.rejected(Stage::identity,Reject::selection); }
  std::array<compat::Candidate,2> pair{{{8,compat::hardware},{7,compat::hardware}}};
  { Rig r; r.s.selection = {pair,0}; r.rejected(Stage::identity,Reject::selection); }
  { Rig r; r.s.selection = {pair,8}; r.rejected(Stage::identity,Reject::selection); }
  { Rig r; r.s.selection = {pair,7}; normal(r); }
  pair[0].instance = 7;
  { Rig r; r.s.selection = {pair,7}; r.rejected(Stage::identity,Reject::ambiguous); }

  { Rig r; r.s.observe = [&](Point p) {
      if (p.stage == Stage::discovery_off) ++r.bus.id.revision;
    };
    CHECK(!r.cycle.start(r.s) && r.cycle.failure()->cause == Cause{Reject::changed});
    CHECK(r.cycle.chunks() == 2 && r.bus.ownership() == Ownership::quarantined);
  }
  Rig base;
  normal(base);
  for (auto at : base.cycle.trace()) {
    Rig r;
    size_t events = 0;
    r.s.observe = [&](Point p) {
      if (p == at) {
        events = r.bus.log.size();
        ++r.bus.instance;
      }
    };
    CHECK(!r.cycle.start(r.s) && r.cycle.failure()->point == at);
    CHECK(r.cycle.failure()->cause == Cause{Reject::changed});
    CHECK(r.cycle.shutdown() == Error::wrong_device && r.bus.log.size() == events);
    blocked(r.bus,r.s,Ownership::quarantined);
  }
  Rig r;
  CHECK(r.cycle.start(r.s));
  const auto events = r.bus.log.size();
  ++r.bus.instance;
  CHECK(r.cycle.shutdown() == Error::wrong_device && r.bus.log.size() == events);
  CHECK(r.bus.ownership() == Ownership::quarantined);
}

void compatibility_tests() {
  { Rig r; r.s.image = {}; r.rejected(Stage::firmware,Reject::absent); }
  { Rig r; r.s.image = r.s.image.first(2100); r.rejected(Stage::firmware,Reject::length); }
  { Rig r; std::array<uint8_t,2102> extra{}; r.s.image = extra;
    r.rejected(Stage::firmware,Reject::length); }
  for (auto name : {"","rtw8852a_fw.bin","rtw8852b_fw.bin","rtw8852c_fw.bin",
                    "rtw8922a_fw.bin","../axlab-8852a.mfw"}) {
    Rig r; r.s.source.name = name;
    r.rejected(Stage::firmware,Reject::provenance);
  }
  { Rig r; r.s.source.revision = "unknown"; r.rejected(Stage::firmware,Reject::provenance); }
  { Rig r; r.s.source.purpose = "wowlan"; r.rejected(Stage::firmware,Reject::provenance); }
  for (auto cv : {0u,2u,5u,6u}) {
    Rig r;
    r.s.discovery.power.cv = r.s.full.power.cv = r.s.calibration.cv = cv;
    r.rejected(Stage::firmware,Reject::cut);
  }
  { Rig r; r.image[47] = 1; r.rejected(Stage::firmware,axlab::fw::Error::unsupported_header); }
  { Rig r; r.image[16] = 2; r.rejected(Stage::firmware,axlab::fw::Error::no_compatible_cv); }
  for (auto offset : {4,16,36,80,1000,2100}) {
    Rig r;
    r.image[offset] ^= 1;
    r.rejected(Stage::firmware,Reject::content);
    CHECK(r.bus.log.empty() && !r.cycle.chunks() && r.cycle.trace().size() == 1);
  }
  for (Point at : {Point{Pass::discovery,Stage::fwdl_path},
                   Point{Pass::discovery,Stage::discovery_off},Point{Pass::full,Stage::firmware}}) {
    Rig r;
    r.s.observe = [&](Point p) { if (p == at) r.image.back() ^= 1; };
    r.rejected(Stage::firmware,Reject::content);
    CHECK(r.cycle.chunks() == (at.stage == Stage::fwdl_path ? 0u : 2u));
  }
  for (auto offset : {216,238,239,240}) {
    Rig r;
    r.map[offset] = 0xff;
    r.rejected(Stage::board,Reject::board);
    CHECK(r.cycle.chunks() == 2);
  }
  { Rig r; r.map[238] = 99; r.rejected(Stage::board,Reject::board); }
}

namespace link = axlab::link;
using Wire = link::Wire;

// Short AX RX descriptor followed by a synthetic AWDL action, no FCS.
// Fixed header, version, sync and a 16-slot OPCLASS sequence.
Wire action_rx() {
  Wire frame(40,0);
  frame[0] = 0xd0;
  std::fill_n(frame.begin()+4,6,uint8_t{0xff});
  frame[10] = 2;
  frame[15] = 7;
  constexpr uint8_t bssid[]{0,0x25,0,0xff,0x94,0x73};
  std::copy_n(bssid,6,frame.begin()+16);
  frame[24] = 127;
  frame[26] = 0x17;
  frame[27] = 0xf2;
  frame[28] = 8;
  frame[29] = 0x10;
  frame.insert(frame.end(),{21,2,0,0x32,1, 4,31,0});
  frame.resize(79);
  frame[48+5] = 16;
  frame[48+27] = 4;
  frame.insert(frame.end(),{18,38,0,15,3,0,3,0xff,0xff});
  for (unsigned i=0; i<16; ++i) {
    if (i%2) frame.insert(frame.end(),{149,124});
    else frame.insert(frame.end(),{6,81});
  }
  CHECK(frame.size() == 120);
  Wire packet(16,0);
  packet[0] = 120;
  packet.insert(packet.end(),frame.begin(),frame.end());
  return packet;
}

void tx_path_tests() {
  using axlab::rings::tx_fixture::Sender;
  using axlab::rings::Outcome;
  auto packet = action_rx();
  Wire f(packet.begin()+16,packet.end());
  Sender left(2), right(2);
  auto cross = [&](Sender& sender, unsigned id) {
    Rig receiver;
    link::Offline radio(receiver.bus);
    CHECK(radio.connect(receiver.s,149) && !radio.tx_allowed);
    f[15] = static_cast<uint8_t>(id);
    for (unsigned i=0; i<10; ++i) {
      auto copy = sender.bridge.loopback(id,f);
      CHECK(copy && *copy == f && copy->data() != f.data());
      std::copy(copy->begin(),copy->end(),packet.begin()+16);
      auto rx = std::get<link::Reception>(radio.receive(packet,149,-42));
      CHECK(rx.schedule && rx.wire.size() == 142 &&
            std::equal(copy->begin(),copy->end(),rx.wire.end()-120));
      auto shadow = sender.bridge.shadow();
      CHECK(std::all_of(shadow.begin(),shadow.end(),[](auto b){ return !b; }));
    }
    CHECK(radio.copied() == 10 && radio.disconnect() == Error::none);
    CHECK(sender.bridge.stop() && AxPoolRelease(&sender.pool));
    CHECK(!sender.bridge.loopback(id,f));
  };
  cross(left,1);
  cross(right,7);
  {
    Sender probe;
    auto& bridge = probe.bridge;
    auto w = std::get<axlab::rings::Work>(bridge.submit(0,{120,0x35,0,0x104,0,0}));
    AxNotice n{w.epoch,w.session,w.ticket.generation,0,w.ticket.index,w.page,AxReturnBd,{}};
    Wire shadow(bridge.shadow().begin(),bridge.shadow().end());
    auto stage = [&](AxNotice notice, size_t capacity, size_t size) {
      return AxTxStage(&probe.pool,1,&notice,shadow.data(),capacity,f.data(),size);
    };
    auto stale = n;
    ++stale.epoch;
    CHECK(!stage(stale,shadow.size(),120) && !stage(n,shadow.size()-1,120));
    CHECK(!stage(n,shadow.size(),119));
    for (auto index : {AxRingSlot(3,0,n.index)+4,w.offset+48,w.offset+60}) {
      shadow[index] ^= 1;
      CHECK(!stage(n,shadow.size(),120));
      shadow[index] ^= 1;
    }
    CHECK(std::equal(shadow.begin(),shadow.end(),bridge.shadow().begin()));
    CHECK(stage(n,shadow.size(),120) && std::equal(f.begin(),f.end(),shadow.begin()+w.offset+128));
    CHECK(bridge.notify(w,AxReport,std::array<uint8_t,4>{0x35,0,0,0}));
    CHECK(bridge.notify(w,AxReturnBd) && bridge.service(2) == 2);
    CHECK(bridge.stop() && AxPoolRelease(&probe.pool) && !stage(n,shadow.size(),120));
  }
  Wire data(80);
  std::copy_n(f.begin(),24,data.begin());
  data[0] = 8;
  constexpr uint8_t dst[]{2,0,0,0,0,1};
  constexpr uint8_t header[]{0xaa,0xaa,3,0,0x17,0xf2,8,0,3,4,0,0,0,0,0x86,0xdd,0x60};
  std::copy_n(dst,6,data.begin()+4);
  std::copy_n(header,17,data.begin()+24);
  CHECK(AxTxEnvelope(7,data.data(),data.size()));
  for (auto index : {4,24,39,40,45}) {
    data[index] ^= 0x10;
    CHECK(!AxTxEnvelope(7,data.data(),data.size()));
    data[index] ^= 0x10;
  }
  Sender s;
  auto& b = s.bridge;
  CHECK(!b.loopback(1,f) && !b.loopback(7,{}) && !b.loopback(7,std::span(f).first(39)));
  for (auto index : {0,1,10,16,22,27}) {
    f[index] ^= 1;
    CHECK(!b.loopback(7,f));
    f[index] ^= 1;
  }
  f.resize(2049);
  CHECK(!b.loopback(7,f) && !b.counts().released);
  f.resize(2048);
  CHECK(b.loopback(7,f) == f);
  for (auto outcome : {Outcome::retry_limit,Outcome::lifetime,Outcome::macid_drop})
    CHECK(!b.loopback(7,f,outcome));
  CHECK(b.counts().released == 4 && b.counts().reports[0] == 1);
  CHECK(!b.loopback(7,f,std::nullopt) && b.counts().overdue == 1);
  CHECK(s.pool.state == AxQuarantine && !b.loopback(7,f) && !b.stop());
  Sender gone;
  AxPoolRemove(&gone.pool);
  CHECK(!gone.bridge.loopback(7,f));
}

void rx_path_tests() {
  constexpr AxWindow raw{0x10000,0x1320,2}, translated{0x100000000,0x1320,2};
  AxPool pool{};
  AxRxPath path{};
  const auto capacity = AxRingBytes(2);
  const AxResources resources{&raw,&translated,1,1,capacity};
  const AxMapping mapping{AxLogical,(UINT64_C(1)<<32)-capacity,capacity,1,1};
  CHECK(AxPoolPrepare(&pool,&resources,&mapping) && AxPoolEnter(&pool));
  CHECK(AxPoolIdle(&pool,pool.epoch,1));
  const auto gen = AxPoolOpen(&pool,&path);
  CHECK(AxRingBind(&pool,&path,gen,2));
  constexpr unsigned slot = 13*2*128+11520;
  auto bd = std::get<axlab::rings::Descriptor>(axlab::rings::encode_bd(
      axlab::rings::Queue::rxq,11498,mapping.logical+slot));
  Wire shadow(capacity), packet = action_rx(), output(packet.size(),0xaa);
  const auto original = packet;
  AxRxTicket t{&pool,pool.epoch,gen,42,13,1,0x1fffc000u | static_cast<unsigned>(packet.size()+4)};
  auto stage = [&](AxRxTicket ticket) {
    return AxRxStage(&path,&pool,ticket,bd.data(),bd.size(),packet.data(),packet.size(),
                     shadow.data(),shadow.size());
  };
  auto take = [&](AxRxTicket ticket) {
    return AxRxTake(&path,&pool,ticket,shadow.data(),shadow.size(),output.data(),output.size());
  };
  CHECK(!take(t));
  for (auto mask : {1u,0x4000u,0x8000u,0x20000000u}) {
    auto bad = t;
    bad.info ^= mask;
    CHECK(!stage(bad));
  }
  auto bad = t;
  bad.queue = 14; // RPQ carries reports, never AWDL
  CHECK(!stage(bad));
  bad = t;
  ++bad.index;
  CHECK(!stage(bad));
  bd[4] ^= 1;
  CHECK(!stage(t));
  bd[4] ^= 1;
  CHECK(stage(t) && !stage(t));
  packet[16] ^= 1;
  AxPool other = pool;
  bad = t;
  bad.pool = &other;
  CHECK(!take(bad));
  CHECK(!AxRxTake(&path,&other,bad,shadow.data(),shadow.size(),output.data(),output.size()));
  bad = t;
  ++bad.sequence;
  CHECK(!take(bad));
  bad = t;
  ++bad.session;
  CHECK(!take(bad));
  bad = t;
  ++bad.epoch;
  CHECK(!take(bad));
  for (auto pos : {slot+2,AxRingSlot(2,13,1)+4}) {
    shadow[pos] ^= 1;
    CHECK(!take(t));
    shadow[pos] ^= 1;
  }
  CHECK(!AxRxTake(&path,&pool,t,shadow.data(),shadow.size(),output.data(),output.size()-1));
  CHECK(output == Wire(output.size(),0xaa));
  CHECK(take(t) && output == original && !take(t) && !stage(t));
  CHECK(std::all_of(shadow.begin(),shadow.end(),[](auto b){return b==0;}));
  packet.assign(11494,0x5a);
  output.resize(packet.size());
  ++t.sequence;
  t.info = 0xc000 | 11498;
  CHECK(stage(t) && take(t) && output == packet);
  ++t.sequence;
  packet.push_back(1);
  ++t.info;
  CHECK(!stage(t));
  packet.pop_back();
  --t.info;
  CHECK(stage(t));
  AxPoolRemove(&pool);
  CHECK(!take(t) && pool.state == AxQuarantine && path.copied == 2);

  Rig r;
  link::Offline radio(r.bus);
  CHECK(radio.connect(r.s,149) && radio.buffer_state() == AxRingOwned);
  for (auto bit : {2,4}) {
    auto damaged = original;
    damaged[13] = static_cast<uint8_t>(bit);
    CHECK(std::get<link::Status>(radio.receive(damaged,149,-42)) == link::Status::bad_frame);
  }
  auto received = std::get<link::Reception>(radio.receive(original,149,-42));
  CHECK(received.schedule && received.wire.size() == 142 && radio.copied() == 3);
  CHECK(radio.disconnect() == Error::none && radio.buffer_state() == AxVacant);
  CHECK(!radio.tx_allowed);
}

void link_tests() {
  using link::Status;
  Rig r;
  link::Offline radio(r.bus);
  const Wire hello{1,0,0,0,8,0,0,0,3,0,0,0,6,20,0,0};
  const Wire address{6,0,0,0,6,0,0,0,2,0,0,0,0,1};
  const Wire channel{4,0,0,0,1,0,0,0,149};
  const Wire tx{3,0,0,0,1,0,0,0,0};
  const auto packet = action_rx();
  auto reject = [&](axlab::fw::Bytes bytes, Status why) {
    auto result = radio.receive(bytes,radio.channel(),-42);
    CHECK(std::holds_alternative<Status>(result) && std::get<Status>(result) == why);
  };
  CHECK(radio.command(tx) == Status::inactive);
  reject(packet,Status::inactive);
  CHECK(!radio.connect(r.s,0) && !radio.connect(r.s,52) && r.bus.log.empty());
  CHECK(radio.connect(r.s,6) == hello && !radio.connect(r.s,6));
  CHECK(!radio.tx_allowed && radio.cycle().held());
  blocked(r.bus,r.s,Ownership::occupied);
  const auto before = r.bus.log.size();
  for (size_t i=0; i<address.size(); ++i)
    CHECK(radio.command(axlab::fw::Bytes(address).first(i)) == Status::malformed);
  for (const Wire& msg : {Wire{4,0,1,0,1,0,0,0,6},Wire{4,0,0,0,0,0,0,0},
                          Wire{4,0,0,0,1,0,0,0,6,7},Wire{4,0,0,0,255,255,255,255},
                          Wire{6,0,0,0,6,0,0,0,1,0,0,0,0,1},Wire{5,0,0,0,0,0,0,0}})
    CHECK(radio.command(msg) == Status::malformed);
  Wire oversized(8+16385,0);
  oversized[0] = 3;
  oversized[4] = 1;
  oversized[5] = 64;
  CHECK(radio.command(oversized) == Status::malformed);
  CHECK(radio.command(hello) == Status::unsupported);
  CHECK(radio.command(tx) == Status::tx_disabled && !radio.cycle().pending_page());
  CHECK(radio.command(Wire{4,0,0,0,1,0,0,0,52}) == Status::unsupported);
  CHECK(radio.channel() == 6 && radio.command(channel) == Status::ok);
  CHECK(radio.command(Wire{4,0,0,0,1,0,0,0,0}) == Status::ok && radio.channel() == 149);
  CHECK(std::get<Status>(radio.receive(packet,6,-42)) == Status::wrong_channel);
  CHECK(std::get<Status>(radio.receive(packet,149,1)) == Status::malformed);

  // Independent radio_link RX + 14-byte radiotap, 5745 MHz, -42 dBm.
  Wire expected{2,0,0,0,134,0,0,0, 0,0,14,0,40,0,0,0,0x71,0x16,0,1,214,0};
  expected.insert(expected.end(),packet.begin()+16,packet.end());
  for (unsigned i=0; i<12; ++i) { // wrap the live depth-4 RXQ repeatedly
    auto received = std::get<link::Reception>(radio.receive(packet,149,-42));
    CHECK(received.wire == expected && received.schedule);
    for (size_t n=0; n<16; ++n) CHECK((*received.schedule)[n] == (n%2 ? 149 : 6));
  }
  Wire requested = expected;
  requested[0] = 3;
  CHECK(radio.command(requested) == Status::tx_disabled && !radio.cycle().pending_page());
  auto version_only = packet;
  version_only.resize(16+45);
  version_only[0] = 45;
  auto basic = std::get<link::Reception>(radio.receive(version_only,149,-42));
  CHECK(!basic.schedule && basic.wire.size() == 8+14+45);
  auto truncated = packet;
  truncated.pop_back();
  --truncated[0];
  reject(truncated,Status::bad_frame);
  auto unicast = packet;
  std::copy(address.begin()+8,address.end(),unicast.begin()+20);
  reject(unicast,Status::filtered);
  CHECK(radio.command(address) == Status::ok);
  CHECK(std::holds_alternative<link::Reception>(radio.receive(unicast,149,-42)));
  Wire filter{5,0,0,0,6,0,0,0,2,0,0,0,0,1};
  CHECK(radio.command(filter) == Status::ok);
  reject(packet,Status::filtered);
  std::fill(filter.begin()+8,filter.end(),uint8_t{0});
  CHECK(radio.command(filter) == Status::ok);
  for (size_t i=0; i<packet.size(); ++i)
    reject(axlab::fw::Bytes(packet).first(i),Status::bad_frame);
  for (auto off : {13,16,16+22,16+26,16+40,16+80,16+84}) {
    auto bad = packet;
    bad[off] ^= 2;
    reject(bad,Status::bad_frame);
  }
  auto wrong = packet;
  wrong[16+16]++;
  reject(wrong,Status::filtered);
  auto long_rx = packet;
  long_rx.insert(long_rx.begin()+16,16,0);
  long_rx[3] = 0x80;
  CHECK(std::get<link::Reception>(radio.receive(long_rx,149,-42)).wire == expected);
  CHECK(r.bus.log.size() == before);
  CHECK(radio.disconnect() == Error::none && radio.disconnect() == Error::none);
  reject(packet,Status::inactive);
  CHECK(!radio.connect(r.s,6) && radio.command(channel) == Status::inactive);

  link::Offline next(r.bus);
  CHECK(next.connect(r.s,6) == hello);
  CHECK(std::get<Status>(next.receive(unicast,6,-42)) == Status::filtered);
  const auto events = r.bus.log.size();
  ++r.bus.instance;
  CHECK(std::get<Status>(next.receive(packet,6,-42)) == Status::changed);
  CHECK(next.disconnect() == Error::wrong_device && r.bus.log.size() == events);
  blocked(r.bus,r.s,Ownership::quarantined);

  Rig replaced;
  link::Offline stale(replaced.bus);
  CHECK(stale.connect(replaced.s,6) == hello);
  replaced.bus.id.device = 0xb852;
  CHECK(stale.command(channel) == Status::changed && stale.channel() == 6);
  CHECK(stale.cycle().phase() == Phase::quarantined);

  Rig corrupt;
  corrupt.image.back() ^= 1;
  link::Offline denied(corrupt.bus);
  CHECK(!denied.connect(corrupt.s,6) && corrupt.bus.log.empty());
  CHECK(denied.command(tx) == Status::inactive);
  Rig stuck;
  link::Offline lost(stuck.bus);
  CHECK(lost.connect(stuck.s,6) == hello);
  stuck.bus.words[Reg::busy2] = 1;
  CHECK(lost.disconnect() == Error::timeout && lost.command(tx) == Status::inactive);
  CHECK(lost.buffer_state() == AxQuarantine);
  blocked(stuck.bus,stuck.s,Ownership::quarantined);
}

void dependencies() {
  { Rig r; r.bus.id.revision++; r.rejected(Stage::identity,Error::wrong_device); }
  { Rig r; r.s.calibration.cv.reset(); r.rejected(Stage::identity,Error::unknown_cv); }
  { Rig r; r.s.full.power.cv = 2u; r.rejected(Stage::identity,Error::unknown_cv); }
  { Rig r; r.s.discovery.power.pcie_ready = false;
    r.rejected(Stage::power_on,Error::missing_dependency); }
  { Rig r; r.s.firmware_target.device = 0xb852; r.rejected(Stage::firmware,Error::wrong_device); }
  { Rig r; r.image[18] = 1; r.rejected(Stage::firmware,axlab::fw::Error::mp_only); }
  { Rig r; r.image[68]++; r.rejected(Stage::firmware,axlab::fw::Error::truncated_section); }
  { Rig r; r.bus.bytes = 1024; r.rejected(Stage::arm_stop,Error::small_window); }
  { Rig r; r.s.full.download.wde_us.reset();
    r.rejected(Stage::download,axlab::buffers::Result::timeout); }
  { Rig r; r.s.discovery.samples[2].ctrl = 0x60;
    r.rejected(Stage::wcpu,axlab::mailbox::Result::security); }
  { Rig r; r.s.full.samples[0].delay_us = 400001;
    r.rejected(Stage::h2c_path,axlab::mailbox::Result::timeout); }
  { Rig r; r.s.autoload = false; r.rejected(Stage::efuse,axlab::efuse::Failure::autoload); }
  { Rig r; r.s.phycap = {}; r.rejected(Stage::board,axlab::efuse::Failure::phycap_size); }
  { Rig r; r.s.scc.scc_prerequisites = false;
    r.rejected(Stage::scc,axlab::buffers::Result::missing_dependency); }
  { Rig r; r.s.depth = 1; r.rejected(Stage::prepare,axlab::rings::Status::bad_depth); }
  { Rig r; r.ack[1] = 0; r.rejected(Stage::reply,axlab::mailbox::Result::unexpected); }
  { Rig r; r.s.ack_delay_us = 100; normal(r); }
  { Rig r; r.s.ack_delay_us = 101; r.rejected(Stage::reply,axlab::mailbox::Result::timeout); }
  { Rig r; r.ack[10] = 1; r.rejected(Stage::reply,axlab::mailbox::Result::rejected); }
  { Rig r; r.report[1] = 32; r.rejected(Stage::completion,axlab::rings::Outcome::retry_limit); }
  { Rig r; r.s.rx = {}; r.rejected(Stage::rx,axlab::rings::Status::malformed); }
  { Rig r; r.s.calibration.nctl_us.reset();
    r.rejected(Stage::phy_rfk,axlab::tables::Error::nctl_timeout); }
  { Rig r; r.replies[0].delay_us = 21; r.rejected(Stage::phy_rfk,axlab::rfk::Status::timeout); }
  { Rig r; r.replies[2].signal = axlab::rfk::Signal::lost;
    CHECK(!r.cycle.start(r.s) && r.cycle.held() && r.cycle.shutdown() == Error::wrong_device); }
}

#ifdef AX_REFERENCE_TABLES
#include "reference_tables.inc"
void reference() {
  Rig r;
  r.s.sources = {{Source{{Kind::bb,ref_bb}},Source{{Kind::radio_a,ref_radioa}},
                  Source{{Kind::radio_b,ref_radiob}},Source{{Kind::nctl,ref_nctl}}}};
  normal(r);
  Rig other;
  other.s.sources = r.s.sources;
  other.map[238] = 11;
  other.rejected(Stage::phy_rfk,axlab::tables::Error::no_target);
  Rig internal;
  internal.s.sources = r.s.sources;
  internal.map[238] = 1;
  internal.s.calibration.synthetic_internal_pa = true;
  internal.s.calibration.sync.fill(axlab::rfk::Sync{0,0,170});
  normal(internal);
}
#endif
} // namespace

#ifdef AX_PRIVATE_CLIENT
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdlib>
#include <cstring>
#include "radio_link.h"
#include "awdld/server.inc"
#endif

int main(int argc, char** argv) {
  (void)argv;
  try {
#ifdef AX_PRIVATE_CLIENT
    if (argc == 3 && std::string_view(argv[1]) == "--ax-virtual-tx") {
      virtual_tx(argv[2]);
      return 0;
    }
    if (argc == 4 && std::string_view(argv[1]) == "--ax-private") {
      const auto raw = static_cast<uintptr_t>(std::strtoull(argv[2],nullptr,10));
      client_session(reinterpret_cast<HANDLE>(raw),argv[3]);
      return 0;
    }
#endif
    if (argc == 1) {
      checkpoints();
      stop_faults();
      dependencies();
    }
#ifdef AX_REFERENCE_TABLES
    else if (argc == 2 && std::string_view(argv[1]) == "--linux") reference();
#endif
    else if (argc == 2 && std::string_view(argv[1]) == "--safety") {
      ownership();
      preflight();
    }
    else if (argc == 2 && std::string_view(argv[1]) == "--awdl") link_tests();
    else if (argc == 2 && std::string_view(argv[1]) == "--kmdf-duplex") axlab::rings::duplex_tests(action_rx());
    else if (argc == 2 && std::string_view(argv[1]) == "--kmdf-tx") tx_path_tests();
    else if (argc == 2 && std::string_view(argv[1]) == "--kmdf-rx") rx_path_tests();
    else if (argc == 2 && std::string_view(argv[1]) == "--identity") identity_tests();
    else if (argc == 2 && std::string_view(argv[1]) == "--compatibility") compatibility_tests();
    else if (argc == 2 && std::string_view(argv[1]) == "--export-synthetic") {
      std::ofstream out("axlab-8852a.synthetic",std::ios::binary);
      out.write(reinterpret_cast<const char*>(compat::reference.data()),
                static_cast<std::streamsize>(compat::reference.size()));
      out.close();
      CHECK(out);
    }
    else return 2;
    std::cout << "PASS AX full offline bring-up and shutdown\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
