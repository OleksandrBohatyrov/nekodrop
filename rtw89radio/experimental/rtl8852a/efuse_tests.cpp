// SPDX-License-Identifier: GPL-2.0-only
#include "efuse.h"
#include "fixtures.h"
#include <algorithm>
#include <iostream>

namespace {
using namespace axlab::efuse;
using axlab::lenovo;

Physical sample() {
  Physical p;
  p.fill(0xff);
  // Block 0x80 PCIe MAC, 0x57 plan + XTAL, 0x59 RFE + country.
  constexpr uint8_t raw[]{8,0x08,2,1,2,3,4,5, 5,0x7e,0x31,0x27,
                          5,0x99,11,'U','A',0xff, 5,0x7e,0x32,0x26};
  std::copy_n(raw,sizeof(raw),p.begin()+4);
  return p;
}

void mapping() {
  auto p = sample();
  const auto saved = p;
  auto map = std::get<Logical>(expand(p));
  CHECK(map[0x400] == 2 && map[0x405] == 5 && map[0x406] == 0xff);
  CHECK(map[0x2b8] == 0x32 && map[0x2b9] == 0x26);
  const auto result = inspect(lenovo,true,p,PhyCap{});
  CHECK(result == parse(lenovo,true,map,PhyCap{}) && saved == p);
  auto b = std::get<Board>(result);
  CHECK(b.channel_plan == 0x32 && b.xtal == 0x26 && b.rfe == 11);
  CHECK(b.country_syntax && b.country[0] == 'U' && b.country[1] == 'A');
  CHECK(b.mac[5] == 5 && !b.tx_allowed);

  // Last block, last word. Both security margins are outside the stream.
  p.fill(0xff);
  p[0] = p.back() = 0;
  p[4] = 0x3b;
  p[5] = 0xf7;
  p[6] = 7;
  p[7] = 9;
  p[10] = 0; // after terminator
  map = std::get<Logical>(expand(p));
  CHECK(map[1534] == 7 && map[1535] == 9 && map[0] == 0xff);
  p[4] = 12;
  p[5] = 0x0e;
  CHECK(std::get<Failure>(inspect(lenovo,true,p,PhyCap{})) == Failure::block_range);
  p[4] = 0xff;
  CHECK(std::get<Failure>(expand(p)) == Failure::partial_header);
  p[4] = 0;
  p[5] = 0xff;
  CHECK(std::get<Failure>(expand(p)) == Failure::partial_header);

  for (size_t i=4; i<1210; i+=2) {
    p[i] = 0;
    p[i+1] = 15; // no words
  }
  p[1210] = 0;
  p[1211] = 14;
  CHECK(std::get<Failure>(expand(p)) == Failure::truncated_word);
  p[1209] = 14;
  CHECK(std::get<Logical>(expand(p))[1] == 14);
}

void profiles() {
  auto m = std::get<Logical>(expand(sample()));
  for (unsigned i=0; i<256; ++i) {
    m[0x2ca] = static_cast<uint8_t>(i);
    auto b = std::get<Board>(parse(lenovo,true,m,PhyCap{}));
    const bool both = i==11 || i==12 || i==17 || i==18 || i==51 || i==53;
    const bool five = i==9 || i==10 || i==15 || i==16;
    CHECK(b.fem == (both ? Fem::external_both : five ? Fem::external_5g : Fem::unknown));
    CHECK(b.btc == (i==255 ? Antennas::unknown : i==0 || i%2 ?
                    Antennas::shared_two : Antennas::dedicated_three));
    CHECK(!b.tx_allowed);
  }
  m[0x2cb] = '?';
  CHECK(!std::get<Board>(parse(lenovo,true,m,PhyCap{})).country_syntax);
}

void paths() {
  auto m = std::get<Logical>(expand(sample()));
  PhyCap cap;
  cap.fill(0xff);
  auto b = std::get<Board>(parse(lenovo,true,m,cap));
  CHECK(b.trim_zero_fallback);
  for (auto& path : b.paths) {
    CHECK(path.has_erased_byte && !path.bias_2g && !path.thermal_setting);
    CHECK((path.trim == std::array<uint8_t,8>{}));
  }
  cap[0x56] = 0x80;
  b = std::get<Board>(parse(lenovo,true,m,cap));
  CHECK(!b.trim_zero_fallback && b.paths[0].trim[0] == 0x80 && b.paths[1].trim[0] == 255);
  for (size_t i=0; i<32; ++i) {
    m[0x210+i] = static_cast<uint8_t>(i);
    m[0x23a+i] = static_cast<uint8_t>(64+i);
  }
  m[0x2d0] = 42;
  m[0x2d1] = 43;
  for (size_t i=0; i<cap.size(); ++i) cap[i] = static_cast<uint8_t>(i);
  cap[0x5f] = 5;
  cap[0x5e] = 0xa2;
  cap[0x5c] = 12;
  cap[0x5b] = 0x49;
  b = std::get<Board>(parse(lenovo,true,m,cap));
  auto& a = b.paths[0];
  auto& z = b.paths[1];
  CHECK(!a.has_erased_byte && !z.has_erased_byte);
  CHECK(a.cck[5]==5 && a.mcs[0]==6 && a.mcs[4]==10 && a.mcs[5]==18 && a.mcs[18]==31);
  CHECK(z.cck[0]==64 && z.mcs[5]==82 && z.mcs[18]==95);
  CHECK(a.thermal==42 && z.thermal==43 && a.thermal_setting==10 && z.thermal_setting==6);
  CHECK(a.bias_2g==2 && a.bias_5g==10 && z.bias_2g==9 && z.bias_5g==4);
  CHECK(a.trim.front()==0x56 && a.trim.back()==0x4f);
  CHECK(z.trim.front()==0x2b && z.trim.back()==0x24);
  cap[0x5b] = 0xff;
  b = std::get<Board>(parse(lenovo,true,m,cap));
  CHECK(!a.has_erased_byte && z.has_erased_byte && !z.bias_5g);
}

void invalid() {
  auto p = sample();
  auto m = std::get<Logical>(expand(p));
  PhyCap cap{};
  for (unsigned i=0; i<4; ++i) {
    auto id = lenovo;
    if (i==0) id.vendor++;
    if (i==1) id.device = 0xb852;
    if (i==2) id.subsystem++;
    if (i==3) id.revision++;
    CHECK(std::get<Failure>(inspect(id,true,p,cap)) == Failure::identity);
  }
  CHECK(std::get<Failure>(inspect(lenovo,false,p,cap)) == Failure::autoload);
  for (size_t n=0; n<p.size(); ++n)
    CHECK(std::get<Failure>(expand(Bytes(p).first(n))) == Failure::physical_size);
  for (size_t n=0; n<m.size(); ++n)
    CHECK(std::get<Failure>(parse(lenovo,true,Bytes(m).first(n),cap)) == Failure::logical_size);
  for (size_t n=0; n<cap.size(); ++n)
    CHECK(std::get<Failure>(parse(lenovo,true,m,Bytes(cap).first(n))) == Failure::phycap_size);
  CHECK(std::get<Failure>(expand(m)) == Failure::physical_size);
  CHECK(std::get<Failure>(parse(lenovo,true,m,p)) == Failure::phycap_size);
  m[0x400] = 3;
  CHECK(std::get<Failure>(parse(lenovo,true,m,cap)) == Failure::invalid_mac);
  m.fill(0);
  m[0x438] = 2; // USB offset cannot supply the PCIe MAC
  CHECK(std::get<Failure>(parse(lenovo,true,m,cap)) == Failure::invalid_mac);
  p.fill(0xff);
  CHECK(std::get<Failure>(inspect(lenovo,true,p,cap)) == Failure::invalid_mac);
}
} // namespace

int main() {
  try {
    mapping();
    profiles();
    paths();
    invalid();
    std::cout << "PASS AX eFuse, PHY-cap and board classification\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
