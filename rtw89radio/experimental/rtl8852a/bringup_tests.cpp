// SPDX-License-Identifier: GPL-2.0-only
#include "bringup.h"
#include "fixtures.h"
#include <iostream>
#include <string_view>

namespace {
using namespace axlab::bringup;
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
  Scenario s{boot(),boot(),axlab::lenovo,image,true,map,cap,ready,4,
             ack,report,axlab::fixtures::short_rx,
             {{Source{{Kind::bb,flat}},Source{{Kind::radio_a,flat}},
               Source{{Kind::radio_b,flat}},Source{{Kind::nctl,flat}}}},
             {42,1u,10u},replies};
  Rig() {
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
      if (i==89) map[offset+4] = 51;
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

int main(int argc, char** argv) {
  (void)argv;
  try {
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
    else return 2;
    std::cout << "PASS AX full offline bring-up and shutdown\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
