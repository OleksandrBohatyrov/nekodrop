// SPDX-License-Identifier: GPL-2.0-only
#include "buffers.h"
#include "fixtures.h"
#include <iostream>

namespace {
using axlab::Error;
using axlab::MockPcie;
namespace power = axlab::power;
using namespace axlab::buffers;

void profiles() {
  auto d = download();
  CHECK(validate(d) == Result::ok && !d.data);
  CHECK(d.wde.linked == 0 && d.wde.unlinked == 4096);
  CHECK(d.wde_min[1] == 196 && d.wde_max[1] == 0);
  CHECK(d.ple.linked == 64 && d.ple_min[2] == 16 && d.ple_min[3] == 48);
  d.wde_min[1] = 0;
  CHECK(validate(d) == Result::bad_quota);
  const auto s = single_channel();
  CHECK(validate(s) == Result::ok && s.data);
  CHECK(s.wde.linked == 4095 && s.ple.linked == 1520);
  CHECK(s.ple_min[6] == 356 && s.ple_max[6] == 1101);
  CHECK(s.data->maximum == 3792 && s.preallocation[1] == 40);
  const unsigned groups[]{0,0,0,0,1,1,1,1,0,0,1,1,0};
  const unsigned minima[]{128,128,128,128,128,128,128,128,32,128,32,128,40};
  for (unsigned i=0; i<13; ++i) {
    auto ch = s.data->channels[i];
    CHECK(ch.group == groups[i] && ch.minimum == minima[i]);
    CHECK(ch.maximum == (i == 12 ? 0 : 1896));
  }
  auto bad = s;
  bad.wde = {65535,65535,65535};
  CHECK(validate(bad) == Result::bad_layout);
  bad = s;
  --bad.ple.linked;
  ++bad.ple.unlinked;
  CHECK(validate(bad) == Result::bad_layout);
  bad = s;
  bad.ple_min[0] = 65535;
  CHECK(validate(bad) == Result::bad_quota);
  bad = s;
  ++bad.data->group1;
  CHECK(validate(bad) == Result::bad_flow);
  bad = s;
  bad.data->channels[9].group = 2;
  CHECK(validate(bad) == Result::bad_flow);
  bad = s;
  bad.data.reset();
  CHECK(validate(bad) == Result::bad_flow);
  bad.mode = static_cast<Mode>(99);
  CHECK(validate(bad) == Result::bad_mode);
}

void transitions() {
  MockPcie bus;
  power::Scenario setup;
  setup.cv = 1;
  setup.pcie_ready = setup.probe_done = setup.shutdown_confirmed = true;
  setup.reply_us = {0,0,0};
  power::Model model(bus,setup);
  Simulation sim(model);
  const auto d = download(), s = single_channel();
  Scenario ready{true,true,2000,1,{},{}};
  CHECK(sim.apply(d,ready) == Result::power_unavailable);
  CHECK(model.start() == Error::none);
  CHECK(sim.apply(s,ready) == Result::bad_state);
  CHECK(sim.apply(d,{}) == Result::missing_dependency && sim.trace().empty());
  CHECK(sim.apply(d,ready) == Result::ok && sim.state() == State::download_ready);
  CHECK(sim.apply(d,ready) == Result::bad_state);
  auto early = ready;
  early.scc_prerequisites = false;
  CHECK(sim.apply(s,early) == Result::missing_dependency);
  CHECK(sim.apply(s,ready) == Result::ok && sim.state() == State::scc_ready);
  CHECK(sim.apply(s,ready) == Result::bad_state);
  using enum Step;
  const std::vector<Step> expected{
    disable,clock,layout,quotas,enable,wait_wde,wait_ple,stop_flow,h2c_only,
    disable,clock,layout,quotas,enable,wait_wde,wait_ple,stop_flow,channels,
    public_pool,mixed,enable_flow,settle,check_flow};
  CHECK(sim.trace().size() == expected.size());
  for (size_t i=0; i<expected.size(); ++i) CHECK(sim.trace()[i].step == expected[i]);
  CHECK(sim.trace()[8].end_us == 2001 && sim.trace().back().end_us == 4012);
  for (size_t i=0; i<expected.size(); ++i) {
    for (auto error : {Result::lost,Result::cancelled}) {
      Simulation x(model);
      auto fail = ready;
      if (error == Result::lost) fail.loss_at = expected[i];
      else fail.cancel_at = expected[i];
      if (i>=9) CHECK(x.apply(d,ready) == Result::ok);
      CHECK(x.apply(i>=9 ? s : d,fail) == error && x.state() == State::fault);
      CHECK(x.trace().size() == i+1 && x.trace().back().result == error);
      CHECK(x.apply(d,ready) == Result::bad_state);
      x.discard();
      x.discard();
      CHECK(x.state() == State::discarded && x.apply(s,ready) == Result::bad_state);
    }
  }
  for (bool second : {false,true}) {
    Simulation x(model);
    auto late = ready;
    if (second) late.ple_us.reset();
    else late.wde_us = 2001;
    CHECK(x.apply(d,late) == Result::timeout);
    CHECK(x.trace().back().end_us == (second ? 4000u : 2000u));
  }
  Simulation interrupted(model);
  CHECK(interrupted.apply(d,ready) == Result::ok);
  CHECK(model.finish_model() == Error::none);
  CHECK(interrupted.apply(s,ready) == Result::power_unavailable);
  CHECK(bus.log.empty() && bus.now == 0);
}
} // namespace

int main() {
  try {
    profiles();
    transitions();
    std::cout << "PASS AX DLE/HFC profiles and simulated transitions\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
