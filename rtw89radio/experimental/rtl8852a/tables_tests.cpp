// SPDX-License-Identifier: GPL-2.0-only
#include "tables.h"
#include "fixtures.h"
#include <iostream>
#include <string_view>

namespace {
using namespace axlab::tables;
using namespace axlab::efuse;
constexpr Pair flat[]{{0x10,1}};
constexpr Pair branch[]{
  {0xf0010000,0},{0xf0010002,1},{0xf00200ff,2},{0xf0ff0001,3},
  {0x80010000,0},{0x40000000,0},{4,10},
  {0x90010002,0},{0x40000000,0},{4,20},
  {0x900200ff,0},{0x40000000,0},{4,30},
  {0x90ff0001,0},{0x40000000,0},{4,40},
  {0xa0000000,0},{8,99},{0xb0000000,0},{12,77}
};
Report board(uint8_t rfe) {
  Logical map{};
  map[0x400] = 2;
  map[0x2ca] = rfe;
  return parse(axlab::lenovo,true,map,PhyCap{});
}
Sources inputs() {
  return {{Source{{Kind::bb,branch}},Source{{Kind::radio_a,flat}},
           Source{{Kind::radio_b,flat}},Source{{Kind::nctl,flat}}}};
}
void selection() {
  auto s = inputs();
  auto run = [&](uint8_t rfe, uint8_t cv, Match match, unsigned value) {
    auto p = std::get<Plan>(simulate(board(rfe),cv,s,991));
    auto& t = p.traces[0];
    CHECK(t.match == match && !t.override_used && t.records == 2);
    CHECK(t.events[0].value == value && t.events[1].value == 77);
    CHECK(p.nctl_wait_us == 1000 && !p.tx_allowed);
  };
  run(1,0,Match::exact,10);
  run(1,1,Match::max_cv,20);
  run(2,1,Match::any_cv,30);
  run(3,1,Match::any_rfe,40);
  constexpr Pair ops[]{{0xf9,0},{0xfa,0},{0xfb,0},{0xfc,0},{0xfd,0},{0xfe,0},
                       {8,0xbabecafe},{8,5},{8,6}};
  s[0].firmware = Table{Kind::bb,ops};
  s[3].builtin.rows = ops;
  auto p = std::get<Plan>(simulate(board(1),0,s,1000));
  CHECK(p.traces[0].override_used && !p.traces[1].override_used);
  CHECK(p.traces[0].events == p.traces[3].events);
  const auto& t = p.traces[0];
  CHECK(t.elapsed_us == 56056 && t.records == 2 && t.match == Match::flat);
  CHECK(t.events[6].op == Op::bypass && t.events[7].value == 5 && t.events[8].value == 6);
  CHECK(t.events.front().op == Op::delay_us && t.events.front().value == 1);
  CHECK(t.events[5].value == 50000);
  CHECK(std::get<Plan>(simulate(board(1),0,s,0)).nctl_wait_us == 0);
}
void errors() {
  auto s = inputs();
  const auto b = board(1);
  CHECK(std::get<Error>(simulate(Failure::identity,0,s,0)) == Error::board);
  CHECK(std::get<Error>(simulate(board(255),0,s,0)) == Error::board);
  CHECK(std::get<Error>(simulate(b,{},s,0)) == Error::cut);
  CHECK(std::get<Error>(simulate(b,6,s,0)) == Error::cut);
  CHECK(std::get<Error>(simulate(b,256,s,0)) == Error::cut);
  CHECK(std::get<Error>(simulate(b,0,s,{})) == Error::nctl_timeout);
  CHECK(std::get<Error>(simulate(b,0,s,1001)) == Error::nctl_timeout);
  s[1].firmware = Table{Kind::radio_b,flat};
  CHECK(std::get<Error>(simulate(b,0,s,0)) == Error::wrong_table);
  s[1].firmware.reset();
  auto reject = [&](std::initializer_list<Pair> rows, Error e) {
    auto local = s;
    local[0].firmware = Table{Kind::bb,{rows.begin(),rows.size()}};
    CHECK(std::get<Error>(simulate(b,0,local,0)) == e);
  };
  reject({},Error::size);
  reject({{0xf0020000,0},{4,1}},Error::no_target);
  reject({{0xf0010000,0}},Error::empty);
  reject({{0xfe,1}},Error::empty);
  reject({{4,1},{0xf0010000,0}},Error::syntax);
  reject({{0x40000000,0}},Error::syntax);
  reject({{0x90010000,0}},Error::syntax);
  reject({{0xb0000000,0}},Error::syntax);
  reject({{0xc0000000,0}},Error::syntax);
  reject({{0xf0010000,0},{0x80010000,0},{4,1}},Error::syntax);
  reject({{0xf0010000,0},{0x80010000,0},{0x40000000,0},{4,1}},Error::syntax);
  reject({{0xf0010000,0},{0x80020000,0},{0x40000000,0},{0xa0000000,0}},Error::unmatched);
  reject({{3,1}},Error::range);
  std::vector<Pair> many(65537,{4,1});
  s[1].builtin.rows = many;
  CHECK(std::get<Error>(simulate(b,0,s,0)) == Error::size);
  s[1].builtin.rows = std::span(many).first(1501);
  CHECK(std::get<Error>(simulate(b,0,s,0)) == Error::rf_capacity);
  s[1].builtin.rows = std::span(many).first(1500);
  many[0] = {0xfff,0xfffff};
  CHECK(std::get<Plan>(simulate(b,0,s,0)).traces[1].records == 1500);
  many[0] = {0x1000,0};
  CHECK(std::get<Error>(simulate(b,0,s,0)) == Error::range);
  many[0] = {4,0x100000};
  CHECK(std::get<Error>(simulate(b,0,s,0)) == Error::range);
}

#ifdef AX_REFERENCE_TABLES
#include "reference_tables.inc"
void reference() {
  const Sources s{{Source{{Kind::bb,ref_bb}},Source{{Kind::radio_a,ref_radioa}},
                   Source{{Kind::radio_b,ref_radiob}},Source{{Kind::nctl,ref_nctl}}}};
  static_assert(std::size(ref_bb)==1267 && std::size(ref_radioa)==28869 &&
                std::size(ref_radiob)==29126 && std::size(ref_nctl)==1036);
  for (const auto& pair : ref_radioa) {
    if (pair.addr >> 28 != 15) break;
    auto p = std::get<Plan>(simulate(board(static_cast<uint8_t>(pair.addr>>16)),
                                     static_cast<uint8_t>(pair.addr),s,0));
    for (auto i : {1,2}) {
      CHECK(p.traces[i].match == Match::exact);
      CHECK(p.traces[i].target == (pair.addr & 0x0fffffff));
    }
  }
  // Independent word-wise checksums over the selected address/data stream.
  auto verify = [&](uint8_t rfe, uint8_t cv, std::array<uint32_t,4> expected) {
    auto p = std::get<Plan>(simulate(board(rfe),cv,s,0));
    constexpr size_t counts[]{933,1412,1417,1036};
    for (size_t i=0; i<4; ++i) {
      auto& t = p.traces[i];
      CHECK(t.records == counts[i]);
      uint32_t hash = 2166136261u;
      for (auto e : t.events) {
        CHECK(e.op == Op::record);
        hash = (hash ^ e.addr)*16777619u;
        hash = (hash ^ e.value)*16777619u;
      }
      CHECK(hash == expected[i]);
    }
  };
  verify(1,0,{0x58634c10,0xf7033d50,0xa665cf68,0x471b88a2});
  verify(51,1,{0x7439f23f,0xbd364939,0xa58ab711,0x471b88a2});
  CHECK(std::get<Error>(simulate(board(11),1,s,0)) == Error::no_target);
}
#endif
} // namespace

int main(int argc, char** argv) {
  (void)argv;
  try {
    if (argc == 1) {
      selection();
      errors();
    }
#ifdef AX_REFERENCE_TABLES
    else if (argc == 2 && std::string_view(argv[1]) == "--linux") reference();
#endif
    else return 2;
    std::cout << "PASS AX table selection and interpretation\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
