// SPDX-License-Identifier: GPL-2.0-only
// Copyright(c) 2019-2020 Realtek Corporation
// AX fields and timing adapted from Linux v6.18 rtw89/fw.c, fw.h, mac.c,
// mac.h and reg.h. See docs/rtl8852ae/MAILBOX_ARCHITECTURE.md.
#include "mailbox.h"
#include <utility>

namespace axlab::mailbox {
std::optional<Header> encode(Command cmd, uint8_t seq, size_t size) {
  if (cmd.cls > 63 || cmd.function > 255 || size > 0x3fff - 8) return {};
  const unsigned length = static_cast<unsigned>(size) + 8;
  const unsigned flags = (cmd.receipt || seq % 4 == 0 ? 0x40u : 0u) |
                         (cmd.done ? 0x80u : 0u);
  return Header{static_cast<uint8_t>(1 | (cmd.cls << 2)),
                static_cast<uint8_t>(cmd.function),0,seq,
                static_cast<uint8_t>(length),static_cast<uint8_t>((length >> 8) | flags),0,0};
}

std::optional<Ack> decode(std::span<const uint8_t> b) {
  // One complete MAC INFO event, without the RX descriptor or padding.
  if (b.size() != 12 || b[0] != 1 || b[1] > 1 || b[4] != 12 ||
      (b[5] & 0x3f) || (b[8] & 3) != 1) return {};
  Ack ack{unsigned(b[8]) >> 2,b[9],b[10],{}};
  if (b[1] == 1) {
    ack.result = b[10];
    ack.seq = b[11];
  }
  return ack;
}

Result Session::fail(Result why) {
  trace_.push_back({phase_,now_,why});
  phase_ = Phase::fault;
  return why;
}

Result Session::cancel_boot() {
  if (phase_ != Phase::h2c_path && phase_ != Phase::fwdl_path &&
      phase_ != Phase::init && phase_ != Phase::ready) return Result::bad_state;
  return fail(Result::cancelled);
}

Error Session::arm() {
  if (phase_ != Phase::h2c_path || !config_.ready_for(power_,buffers::State::initial))
    return Error::invalid_state;
  return bank().arm();
}

buffers::Result Session::configure(buffers::Simulation& config, const buffers::Scenario& s) {
  if (!held() || &config != &config_ || bus_.identity() != lenovo ||
      (phase_ != Phase::h2c_path && phase_ != Phase::ready))
    return buffers::Result::bad_state;
  const auto profile = phase_ == Phase::ready ? buffers::single_channel() : buffers::download();
  return config.apply_in_phase(profile,s,power::Phase::bound);
}

Result Session::poll(Sample s) {
  if (phase_ != Phase::h2c_path && phase_ != Phase::fwdl_path && phase_ != Phase::init)
    return Result::bad_state;
  if (bus_.identity() != lenovo) return fail(Result::lost);
  if (held() && bank().gate_ != rings::Gate::fwcmd_only) return fail(Result::dependency);
  if (!config_.ready_for(power_,buffers::State::download_ready) ||
      power_.phase() != (held() ? power::Phase::bound : power::Phase::on))
    return fail(Result::dependency);

  // The supplied byte appears after delay_us and then stays constant.
  constexpr unsigned limit = 400000;
  const auto status = s.ctrl >> 5;
  const bool ready = phase_ == Phase::init ? status == 7 :
                     (s.ctrl & (phase_ == Phase::h2c_path ? 2 : 4)) != 0;
  if (s.delay_us > limit || !ready) {
    now_ += limit;
    if (phase_ == Phase::init && s.delay_us <= limit) {
      if (status == 2) return fail(Result::checksum);
      if (status == 3) return fail(Result::security);
      if (status == 4) return fail(Result::wrong_cv);
    }
    return fail(Result::timeout);
  }
  now_ += s.delay_us;
  trace_.push_back({phase_,now_,Result::ok});
  if (phase_ == Phase::h2c_path) phase_ = Phase::fwdl_path;
  else if (phase_ == Phase::fwdl_path) {
    phase_ = Phase::init;
    now_ += 5000; // synthetic section boundary, no upload
  } else phase_ = Phase::ready;
  return Result::ok;
}

Result Session::activate(unsigned depth) {
  if (phase_ != Phase::ready) return Result::bad_state;
  if (bus_.identity() != lenovo) return fail(Result::lost);
  if (!config_.ready_for(power_)) return Result::dependency;
  if (pages_.open(depth) != rings::Status::ok) return Result::dependency;
  phase_ = Phase::active;
  return Result::ok;
}

Result Session::check() {
  if (phase_ != Phase::active) return Result::bad_state;
  if (bus_.identity() != lenovo) return fail(Result::lost);
  if (!config_.ready_for(power_) || power_.phase() != power::Phase::bound)
    return fail(Result::dependency);
  return Result::ok;
}

std::variant<Packet,Result> Session::send(Command cmd, std::span<const uint8_t> data,
                                         unsigned budget) {
  if (auto r = check(); r != Result::ok) return r;
  // Stage 3D slot = 128 bytes, including 24-byte AX command TX descriptor.
  if (data.size() > 96 || !budget || UINT64_MAX - now_ < budget)
    return Result::malformed;
  const auto header = encode(cmd,next_,data.size());
  if (!header) return Result::malformed;
  if (pending_[next_]) return Result::busy;
  std::vector<uint8_t> payload(data.begin(),data.end());
  auto bd = bank().submit(12,32 + static_cast<unsigned>(data.size()));
  if (auto error = std::get_if<rings::Status>(&bd))
    return *error == rings::Status::full ? Result::busy : fail(Result::dependency);
  const auto& item = std::get<rings::Item>(bd);
  Request key{next_,item.ticket};
  cmd.receipt = ((*header)[5] & 0x40) != 0;
  Pending p{key,cmd,now_+budget,false,false,{},{}};
  if (!cmd.done && !cmd.receipt) p.terminal = Result::ok;
  pending_[next_] = p;
  ++next_;
  ++counts_.submitted;
  return Packet{key,*header,std::move(payload),item.descriptor};
}

void Session::retire(uint8_t seq) {
  auto& p = pending_[seq];
  if (!p->terminal || !p->reclaimed) return;
  used_[seq] = true;
  p.reset();
}

Result Session::reclaim(Request key) {
  if (auto r = check(); r != Result::ok) return r;
  auto& p = pending_[key.seq];
  if (!p || p->request != key || p->reclaimed ||
      bank().consume(key.ticket) != rings::Status::ok) return Result::stale;
  p->reclaimed = true;
  retire(key.seq);
  return Result::ok;
}

Result Session::accept(std::span<const uint8_t> bytes, std::optional<Request> origin) {
  if (auto r = check(); r != Result::ok) return r;
  const auto a = decode(bytes);
  if (!a) return Result::malformed;
  auto& p = pending_[a->seq];
  if (!p || p->terminal || (used_[a->seq] && !origin) ||
      (origin && *origin != p->request)) return Result::stale;
  if (p->cmd.cls != a->cls || p->cmd.function != a->function) return Result::unexpected;
  if (a->result) {
    if (!p->cmd.done) return Result::unexpected;
    p->firmware_code = a->result;
    p->terminal = *a->result ? Result::rejected : Result::ok;
    if (*a->result) ++counts_.rejected;
    else ++counts_.completed;
  } else {
    if (!p->cmd.receipt || p->received) return Result::unexpected;
    p->received = true;
    ++counts_.receipts;
    if (!p->cmd.done) p->terminal = Result::ok;
  }
  const auto result = p->terminal.value_or(Result::ok);
  retire(a->seq);
  return result;
}

Result Session::cancel(Request key) {
  if (auto r = check(); r != Result::ok) return r;
  auto& p = pending_[key.seq];
  if (!p || p->request != key || p->terminal) return Result::stale;
  p->terminal = Result::cancelled;
  ++counts_.cancelled;
  retire(key.seq);
  return Result::cancelled;
}

Result Session::advance(unsigned us) {
  if (auto r = check(); r != Result::ok) return r;
  if (UINT64_MAX - now_ < us) return Result::malformed;
  now_ += us;
  auto result = Result::ok;
  for (auto& p : pending_) {
    if (!p || p->terminal || now_ <= p->deadline) continue;
    p->terminal = Result::timeout;
    ++counts_.expired;
    result = Result::timeout;
    retire(p->request.seq);
  }
  return result;
}

Result Session::shutdown() {
  if (phase_ == Phase::closed) return Result::ok;
  if (phase_ == Phase::quarantined) return Result::shutdown_failed;
  if (!held()) return Result::bad_state;
  stop_error_ = pages_.shutdown();
  if (stop_error_ != Error::none) {
    phase_ = Phase::quarantined;
    return Result::shutdown_failed;
  }
  for (auto& p : pending_) {
    if (p && !p->terminal) ++counts_.abandoned;
    p.reset();
  }
  phase_ = Phase::closed;
  return Result::ok;
}
} // namespace axlab::mailbox
