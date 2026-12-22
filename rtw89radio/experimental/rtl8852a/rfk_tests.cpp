// SPDX-License-Identifier: GPL-2.0-only
#include "rfk.h"
#include "fixtures.h"
#include <algorithm>
#include <iostream>
#include <string_view>

namespace {
using namespace axlab::rfk;
using axlab::tables::Pair;
using axlab::tables::Kind;
using axlab::tables::Sources;
using axlab::tables::Source;
namespace ef = axlab::efuse;
constexpr Pair flat[]{{4,1}};
const Sources inputs{{Source{{Kind::bb,flat}},Source{{Kind::radio_a,flat}},
                      Source{{Kind::radio_b,flat}},Source{{Kind::nctl,flat}}}};
ef::Report board(uint8_t rfe, bool erased = false) {
  ef::Logical m{};
  m[0x400] = 2;
  m[0x2ca] = rfe;
  m[0x210] = 0xfe;
  m[0x222] = 0xf9;
  m[0x223] = 2;
  m[0x24c] = 8;
  m[0x24d] = 4;
  ef::PhyCap cap{};
  cap[0x54] = 3;
  cap[0x29] = erased ? 0xff : 0xfc;
  return ef::parse(axlab::lenovo,true,m,cap);
}
Scenario fixture() {
  Scenario cfg{42,1u,0u};
  cfg.sync.fill(Sync{200,3896,170});
  return cfg;
}
using Script = std::array<Sample,34>;
Result run(Scenario cfg, const Script& replies = {}, uint8_t rfe = 9) {
  return simulate(board(rfe),inputs,cfg,replies);
}
bool has(const Result& r, Step s) {
  return std::any_of(r.trace.begin(),r.trace.end(),[s](auto e){return e.step==s;});
}

void channels() {
  auto cfg = fixture();
  const auto x = run(cfg);
  CHECK(x.status == Status::ok && !x.tx_allowed && x.corrections);
  CHECK(x.consumed == 26 && x.elapsed_us == 2400);
  CHECK(x.trace == run(cfg).trace);
  CHECK(x.trace.front().step == Step::rck && x.trace[1].path == 1);
  CHECK(x.trace[2].step == Step::addck && x.trace[4].step == Step::msbk_i);
  CHECK(x.trace[11].step == Step::dadck_q && x.trace[11].path == 1);
  CHECK(x.trace[15].phase == Phase::init && x.trace[16].phase == Phase::channel);
  CHECK(has(x,Step::rx_group) && !has(x,Step::rx_narrow));
  CHECK(has(x,Step::pre_tx_omitted) && x.trace.back().step == Step::dpk_bypass);
  CHECK(!has(x,Step::dpk_sync));
  CHECK(x.dpk == Snapshot::unused && x.iqk[1] == Snapshot::restored);
  CHECK((x.corrections->at(0) == Correction{1,1,2,true,false}));
  CHECK((x.corrections->at(1) == Correction{-4,2,2,true,false}));
  cfg.channel = 6;
  auto y = run(cfg);
  CHECK(y.status == Status::ok && y.consumed == 30 && y.elapsed_us == 3600);
  CHECK(y.dpk == Snapshot::restored && y.iqk[0] == Snapshot::restored);
  CHECK(has(y,Step::rx_narrow) && !has(y,Step::rx_group));
  CHECK(has(y,Step::dpk_rx_dck) && has(y,Step::dpk_sync));
  CHECK(y.trace.back().step == Step::dpk_idl && y.trace.back().path == 1);
  CHECK(has(run(cfg,{},51),Step::dpk_bypass));
  CHECK(run(cfg,{},1).status == Status::unknown_pa);
  cfg.synthetic_internal_pa = true;
  CHECK(run(cfg,{},1).consumed == 30);
  CHECK(run(cfg,{},51).consumed == 26);
}

void tssi() {
  ef::Path p{};
  for (size_t i=0; i<p.mcs.size(); ++i) p.mcs[i] = static_cast<uint8_t>(i*4);
  p.cck[5] = 12;
  CHECK(correction(p,14)->cck == 12 && correction(p,14)->ofdm == 16);
  CHECK(correction(p,36)->ofdm == 20 && correction(p,40)->ofdm == 20);
  CHECK(correction(p,41)->ofdm == 22 && correction(p,44)->ofdm == 24);
  CHECK(correction(p,50)->trim_default && correction(p,50)->ofdm == 26);
  CHECK(correction(p,100)->ofdm == 36 && correction(p,114)->trim_default);
  CHECK(correction(p,130)->trim_default && correction(p,144)->ofdm == 56);
  CHECK(correction(p,149)->trim_group == 7 && correction(p,171)->ofdm == 70);
  CHECK(correction(p,177)->ofdm == 72);
  for (unsigned ch=0; ch<256; ++ch) {
    const bool valid = (ch>=1 && ch<=14) || (ch>=36 && ch<=64) ||
                       (ch>=100 && ch<=144) || (ch>=149 && ch<=177);
    CHECK(correction(p,ch).has_value() == valid);
  }
  p.mcs[0] = p.trim[0] = 128;
  CHECK(correction(p,1)->ofdm == -256);
  p.has_erased_byte = true;
  CHECK(!correction(p,1));
}

void limits() {
  auto cfg = fixture();
  cfg.channel = 1;
  for (size_t i=0; i<30; ++i) {
    const unsigned limit = i<2 ? 20 : i<12 ? 10000 : i<18 ? 5000 :
                           i<24 ? 8200 : i<26 ? 5000 : 20000;
    Script s{};
    s[i].delay_us = limit;
    CHECK(run(cfg,s).elapsed_us == 3600+limit);
    s[i].delay_us++;
    const auto r = run(cfg,s);
    CHECK(r.status == Status::timeout && !r.corrections && r.consumed == i+1);
    CHECK(r.trace.back().status == Status::timeout);
    for (auto sig : {Signal::lost,Signal::cancelled}) {
      s[i] = {0,sig};
      auto stop = run(cfg,s);
      CHECK(stop.status == (sig == Signal::lost ? Status::lost : Status::cancelled));
      CHECK(stop.consumed == i+1 && !stop.corrections && !stop.tx_allowed);
      const auto cleanup = sig == Signal::lost ? Snapshot::quarantined : Snapshot::restored;
      if (i>=18 && i<24) CHECK(stop.iqk[(i-18)/3] == cleanup);
      if (i>=26) CHECK(stop.dpk == cleanup);
    }
  }
  Script s{};
  s[0].delay_us = s[26].delay_us = 1;
  CHECK(run(cfg,s).elapsed_us == 3612);
  s = {};
  s[18].signal = s[19].signal = Signal::failed;
  auto retry = run(cfg,s);
  CHECK(retry.status == Status::ok && retry.consumed == 32);
  CHECK(retry.trace[24].step == Step::lok && retry.trace[24].attempt == 3);
  s[20].signal = Signal::failed;
  auto fail = run(cfg,s);
  CHECK(fail.status == Status::failed && fail.consumed == 21 && !has(fail,Step::tssi));
  CHECK(fail.iqk[0] == Snapshot::restored && fail.iqk[1] == Snapshot::unused);
  CHECK(simulate(board(9),inputs,cfg,{}).status == Status::missing_sample);
}

void failures() {
  auto cfg = fixture();
  cfg.channel = 1;
  for (auto bad : {Sync{201,0,170},Sync{0,3895,170},Sync{0,0,169},Sync{2048,0,255}}) {
    cfg.sync[1] = bad;
    auto r = run(cfg);
    CHECK(r.status == Status::sync_failed && !r.corrections);
    CHECK(r.trace.back().path == 1 && r.trace.back().step == Step::dpk_sync);
  }
  cfg.sync[1] = Sync{4096,0,170};
  CHECK(run(cfg).status == Status::malformed);
  cfg.sync[1].reset();
  CHECK(run(cfg).status == Status::missing_sample);
  cfg.channel = 15;
  CHECK(run(cfg).status == Status::channel);
  cfg = fixture();
  CHECK(simulate(board(9,true),inputs,cfg,{}).status == Status::incomplete_trim);
  CHECK(simulate(ef::Failure::identity,inputs,cfg,{}).dependency == axlab::tables::Error::board);
  cfg.nctl_us = 1001u;
  CHECK(run(cfg).dependency == axlab::tables::Error::nctl_timeout);
  cfg.request_lck = true;
  CHECK(run(cfg).status == Status::unsupported_lck && run(cfg).trace.empty());
}

#ifdef AX_REFERENCE_TABLES
#include "reference_tables.inc"
void reference() {
  const Sources src{{Source{{Kind::bb,ref_bb}},Source{{Kind::radio_a,ref_radioa}},
                     Source{{Kind::radio_b,ref_radiob}},Source{{Kind::nctl,ref_nctl}}}};
  auto cfg = fixture();
  Script samples{};
  auto ext = simulate(board(51),src,cfg,samples);
  CHECK(ext.status == Status::ok && has(ext,Step::dpk_bypass));
  CHECK(simulate(board(11),src,cfg,samples).dependency == axlab::tables::Error::no_target);
  CHECK(simulate(board(1),src,cfg,samples).status == Status::unknown_pa);
  cfg.synthetic_internal_pa = true;
  auto test = simulate(board(1),src,cfg,samples);
  CHECK(test.status == Status::ok && has(test,Step::dpk_sync) && !test.tx_allowed);
}
#endif
} // namespace

int main(int argc, char** argv) {
  (void)argv;
  try {
    if (argc == 1) {
      channels();
      tssi();
      limits();
      failures();
    }
#ifdef AX_REFERENCE_TABLES
    else if (argc == 2 && std::string_view(argv[1]) == "--linux") reference();
#endif
    else return 2;
    std::cout << "PASS AX offline RFK scenarios\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
