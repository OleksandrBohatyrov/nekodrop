// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "completion_bridge.h"
#include "../fixtures.h"

namespace axlab::rings::tx_fixture {
constexpr AxWindow raw{0x10000,0x1320,2}, translated{0x100000000,0x1320,2};
inline int file;

struct Sender {
  MockPcie bus;
  power::Model model{bus, []{
    power::Scenario s;
    s.cv = 0;
    s.pcie_ready = s.probe_done = s.shutdown_confirmed = true;
    s.reply_us = {0,0,0};
    return s;
  }()};
  buffers::Simulation config{model};
  AxPool pool{};
  CompletionBridge bridge{pool,bus,model,config};
  explicit Sender(unsigned pages=1, unsigned shortage=0) {
    CHECK(model.start() == Error::none);
    buffers::Scenario ready{true,true,0,0,{},{}};
    CHECK(config.apply(buffers::download(),ready) == buffers::Result::ok);
    CHECK(config.apply(buffers::single_channel(),ready) == buffers::Result::ok);
    auto bytes = AxWdBytes(3,pages);
    const AxResources resources{&raw,&translated,1,1,bytes-shortage};
    const AxMapping m{AxLogical,(UINT64_C(1)<<32)-bytes,bytes-shortage,99,1};
    CHECK(AxPoolPrepare(&pool,&resources,&m) && AxPoolEnter(&pool));
    CHECK(AxPoolIdle(&pool,pool.epoch,1));
    CHECK(bridge.open(&file,AxPoolOpen(&pool,&file),3,pages) ==
          (shortage ? Status::address : Status::ok));
  }
  Work send(unsigned qsel = 0) { return std::get<Work>(bridge.submit(qsel,fixtures::unicast)); }
};

} // namespace axlab::rings::tx_fixture
