// SPDX-License-Identifier: GPL-2.0-only
// Copyright(c) 2019-2020 Realtek Corporation
// Selection and table semantics adapted from Linux v6.18 rtw89/phy.c and phy.h.
// See docs/rtl8852ae/TABLE_ARCHITECTURE.md.
#include "tables.h"
#include <cstddef>

namespace axlab::tables {
namespace {
constexpr uint32_t mask = 0x0fffffff;
constexpr uint32_t delays[]{1,5,50,1000,5000,50000};

bool select(std::span<const Pair> headers, unsigned rfe, unsigned cv, Trace& out) {
  if (headers.empty()) return true;
  for (auto mode : {Match::exact, Match::any_cv, Match::max_cv, Match::any_rfe}) {
    bool found = false;
    for (auto row : headers) {
      const auto target = row.addr & mask;
      const auto board = (target >> 16) & 255;
      if (mode == Match::exact || mode == Match::any_cv) {
        if (target != ((rfe << 16) | (mode == Match::exact ? cv : 255u))) continue;
        out.target = target;
        out.match = mode;
        return true;
      }
      if (board != (mode == Match::max_cv ? rfe : 255u)) continue;
      // Linux keeps the last entry in a tie for maximum CV.
      if (!found || (target & 255) >= (out.target & 255)) {
        found = true;
        out.target = target;
        out.match = mode;
      }
    }
    if (found) return true;
  }
  return false;
}

std::optional<Error> interpret(const Source& source, Kind kind, unsigned rfe,
                               unsigned cv, Trace& out) {
  const Table& table = source.firmware ? *source.firmware : source.builtin;
  if (table.kind != kind) return Error::wrong_table;
  const auto rows = table.rows;
  if (rows.empty() || rows.size() > 65536) return Error::size;
  out.kind = kind;
  out.override_used = source.firmware.has_value();
  size_t head = 0;
  while (head < rows.size() && rows[head].addr >> 28 == 15) ++head;
  if (!select(rows.first(head),rfe,cv,out)) return Error::no_target;

  enum class State { flat, check, branch, otherwise };
  auto state = State::flat;
  bool found = false, active = true;
  uint32_t target = 0;
  const bool radio = kind == Kind::radio_a || kind == Kind::radio_b;
  for (auto [addr,data] : rows.subspan(head)) {
    const auto tag = addr >> 28;
    if (state == State::check && tag != 4) return Error::syntax;
    if (tag && data) return Error::syntax;
    switch (tag) {
    case 8:
    case 9:
      if (!head || state != (tag == 8 ? State::flat : State::branch))
        return Error::syntax;
      target = addr & mask;
      state = State::check;
      continue;
    case 4:
      if (state != State::check || (addr & mask)) return Error::syntax;
      active = !found && target == out.target;
      found = found || active;
      state = State::branch;
      continue;
    case 10:
      if (state != State::branch || (addr & mask)) return Error::syntax;
      if (!found) return Error::unmatched;
      state = State::otherwise;
      active = false;
      continue;
    case 11:
      if ((state != State::branch && state != State::otherwise) || (addr & mask))
        return Error::syntax;
      if (!found) return Error::unmatched;
      state = State::flat;
      active = true;
      found = false;
      continue;
    case 0:
      break;
    default:
      return Error::syntax;
    }

    if (addr >= 0xf9 && addr <= 0xfe) {
      if (active) {
        const auto us = delays[addr-0xf9];
        out.elapsed_us += us;
        out.events.push_back({Op::delay_us,addr,us});
      }
      continue;
    }
    if (radio ? (addr > 0xfff || data > 0xfffff) : (addr > 0xffff || addr % 4))
      return Error::range;
    if (!active) continue;
    if (!radio && data == 0xbabecafe) {
      out.events.push_back({Op::bypass,addr,data});
      continue;
    }
    if (radio && out.records >= 3 * 500) return Error::rf_capacity;
    ++out.records;
    out.events.push_back({Op::record,addr,data});
  }
  if (state != State::flat) return Error::syntax;
  if (!out.records) return Error::empty;
  return {};
}
} // namespace

Result simulate(const efuse::Report& report, std::optional<unsigned> cv,
                const Sources& sources, std::optional<unsigned> ready) {
  const auto board = std::get_if<efuse::Board>(&report);
  if (!board || board->rfe == 0xff) return Error::board;
  if (!cv || *cv >= 6) return Error::cut;
  constexpr Kind order[]{Kind::bb, Kind::radio_a, Kind::radio_b, Kind::nctl};
  Plan plan{};
  for (size_t i = 0; i < sources.size(); ++i) {
    if (order[i] == Kind::nctl) {
      if (!ready || *ready > 1000) return Error::nctl_timeout;
      plan.nctl_wait_us = ((*ready+9)/10)*10;
    }
    if (auto e = interpret(sources[i],order[i],board->rfe,*cv,plan.traces[i]))
      return *e;
  }
  return plan;
}
} // namespace axlab::tables
