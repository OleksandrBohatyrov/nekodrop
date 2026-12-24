// SPDX-License-Identifier: GPL-2.0-only
// Copyright(c) 2019-2020 Realtek Corporation
// Ordering and chunk size adapted from Linux v6.18 rtw89 core.c, mac.c, fw.c/h.
// See docs/rtl8852ae/BRINGUP_ARCHITECTURE.md.
#include "bringup.h"

namespace axlab::bringup {
bool Cycle::pending_command() const {
  return active_ && active_->session.pending(0).has_value();
}
bool Cycle::pending_page() const {
  return active_ && active_->session.pages_.pending(0,0).has_value();
}

bool Cycle::fail(Stage stage, Cause why) {
  failure_ = Failure{{pass_,stage},why};
  // Propagate loss reported inside a submodel to the shared synthetic bus.
  if (why == Cause{Error::device_lost} || why == Cause{buffers::Result::lost} ||
      why == Cause{rfk::Status::lost} || why == Cause{mailbox::Result::lost})
    bus_.id = {};
  return false;
}

bool Cycle::checkpoint(Stage stage) {
  trace_.push_back({pass_,stage});
  if (observe_) observe_(trace_.back());
  if (!same_device()) {
    stop_error_ = Error::wrong_device; // Never attempt cleanup on a replacement.
    return fail(stage,compat::Reject::changed);
  }
  if (interrupt_ && interrupt_->after == trace_.back())
    return fail(stage,interrupt_->reason);
  return true;
}

bool Cycle::boot(const Scenario& s, const Boot& b) {
  if (s.firmware_target != lenovo) return fail(Stage::firmware,Error::wrong_device);
  auto image = compat::verify(s.source,s.image,*b.power.cv);
  if (auto e = std::get_if<compat::Reject>(&image)) return fail(Stage::firmware,*e);
  if (auto e = std::get_if<fw::Error>(&image)) return fail(Stage::firmware,*e);

  active_.emplace(bus_,b.power);
  auto& ctx = *active_;
  auto& session = ctx.session;
  if (auto e = ctx.power.start(); e != Error::none) return fail(Stage::power_on,e);
  if (!checkpoint(Stage::power_on)) return false;

  if (!checkpoint(Stage::firmware)) return false;

  // Acquire the symbolic token only with the immutable stop_a plan installed.
  if (auto e = session.arm(); e != Error::none) return fail(Stage::arm_stop,e);
  if (!checkpoint(Stage::arm_stop)) return false;
  auto result = session.configure(ctx.buffers,b.download);
  if (result != buffers::Result::ok) return fail(Stage::download,result);
  if (!checkpoint(Stage::download)) return false;

  auto& bank = session.bank();
  if (auto e = bank.preflight(); e != Error::none) return fail(Stage::idle,e);
  if (!checkpoint(Stage::idle)) return false;
  if (auto e = bank.prepare(s.depth); e != rings::Status::ok) return fail(Stage::prepare,e);
  if (!checkpoint(Stage::prepare)) return false;
  if (auto e = bank.reset_ram(b.bdram_us); e != Error::none) return fail(Stage::bdram,e);
  if (!checkpoint(Stage::bdram)) return false;
  if (auto e = bank.enable_fwcmd(); e != Error::none) return fail(Stage::fwcmd_only,e);
  if (!checkpoint(Stage::fwcmd_only)) return false;

  auto poll = [&](Stage stage, mailbox::Sample sample) {
    auto r = session.poll(sample);
    if (r != mailbox::Result::ok) return fail(stage,r);
    return checkpoint(stage);
  };
  if (!poll(Stage::h2c_path,b.samples[0]) || !poll(Stage::fwdl_path,b.samples[1]))
    return false;
  // A test observer can mutate borrowed storage after preflight.
  if (!std::equal(s.image.begin(),s.image.end(),compat::reference.begin(),compat::reference.end()))
    return fail(Stage::firmware,compat::Reject::content);
  // Only count bounded spans within validated sections. No upload or activation.
  constexpr unsigned max_chunk = 2020;
  for (const auto& section : std::get<fw::Image>(image).sections)
    chunks_ += (section.stored_length + max_chunk - 1) / max_chunk;
  return checkpoint(Stage::sections) && poll(Stage::wcpu,b.samples[2]);
}

bool Cycle::run(const Scenario& s) {
  if (bus_.identity() != lenovo) return fail(Stage::identity,Error::wrong_device);
  if (auto e = compat::validate(s.selection,bus_.instance)) return fail(Stage::identity,*e);
  instance_ = bus_.instance;
  if (!s.discovery.power.cv || s.discovery.power.cv != s.full.power.cv ||
      s.full.power.cv != s.calibration.cv) return fail(Stage::identity,Error::unknown_cv);
  if (!checkpoint(Stage::identity) || !boot(s,s.discovery)) return false;

  if (!s.autoload) return fail(Stage::efuse,efuse::Failure::autoload);
  auto logical = efuse::expand(s.physical);
  if (auto e = std::get_if<efuse::Failure>(&logical)) return fail(Stage::efuse,*e);
  if (!checkpoint(Stage::efuse)) return false;
  auto board = efuse::parse(bus_.identity(),s.autoload,std::get<efuse::Logical>(logical),s.phycap);
  if (auto e = std::get_if<efuse::Failure>(&board)) return fail(Stage::board,*e);
  const auto& info = std::get<efuse::Board>(board);
  const bool internal = info.rfe == 1 && s.calibration.synthetic_internal_pa;
  if (!info.country_syntax || info.channel_plan == 0xff ||
      (info.fem == efuse::Fem::unknown && !internal))
    return fail(Stage::board,compat::Reject::board);
  if (!checkpoint(Stage::board)) return false;

  // Never replace a quarantined context with the next power cycle.
  stop_error_ = close_pass();
  if (stop_error_ != Error::none) return fail(Stage::discovery_off,stop_error_);
  if (!checkpoint(Stage::discovery_off)) return false;
  pass_ = Pass::full;
  if (!boot(s,s.full)) return false;
  auto& ctx = *active_;
  auto& session = ctx.session;
  auto config = session.configure(ctx.buffers,s.scc);
  if (config != buffers::Result::ok) return fail(Stage::scc,config);
  if (!checkpoint(Stage::scc)) return false;
  if (auto e = session.activate(s.depth); e != mailbox::Result::ok)
    return fail(Stage::queues,e);
  if (!checkpoint(Stage::queues)) return false;

  // In-memory loopback only. Keep both owners live across the same checkpoint.
  auto request = session.send({3,0x52,false,true},{},100);
  if (auto e = std::get_if<mailbox::Result>(&request)) return fail(Stage::command,*e);
  if (!checkpoint(Stage::command)) return false;
  auto& pages = session.pages_;
  auto submitted = pages.submit(0,Tx{32,0x35,1,1,0,0x2000000});
  if (auto e = std::get_if<rings::Status>(&submitted)) return fail(Stage::tx_page,*e);
  if (!checkpoint(Stage::tx_page)) return false;

  const auto key = std::get<mailbox::Packet>(request).request;
  if (auto e = session.advance(s.ack_delay_us); e != mailbox::Result::ok)
    return fail(Stage::reply,e);
  auto reply = session.accept(s.ack,key);
  if (reply != mailbox::Result::ok) return fail(Stage::reply,reply);
  const auto pending = session.pending(key.seq);
  if (!pending || !pending->terminal) return fail(Stage::reply,mailbox::Result::unexpected);
  if (auto e = session.reclaim(key); e != mailbox::Result::ok) return fail(Stage::reply,e);
  if (!checkpoint(Stage::reply)) return false;

  const auto& item = std::get<rings::Submission>(submitted);
  auto outcome = pages.report(s.report,item.bd.ticket);
  if (auto e = std::get_if<rings::Status>(&outcome)) return fail(Stage::completion,*e);
  if (auto e = std::get<rings::Outcome>(outcome); e != rings::Outcome::done)
    return fail(Stage::completion,e);
  if (auto e = pages.reclaim(item.page,item.bd.ticket); e != rings::Status::ok)
    return fail(Stage::completion,e);
  if (!checkpoint(Stage::completion)) return false;

  auto rx = decode(s.rx);
  if (!rx || rx->crc_error || rx->icv_error || s.rx.size() > 11494)
    return fail(Stage::rx,rings::Status::malformed);
  if (auto e = consume_rx(s.rx.size()); e != rings::Status::ok)
    return fail(Stage::rx,e);
  if (!checkpoint(Stage::rx)) return false;

  const auto rf = rfk::simulate(board,s.sources,s.calibration,s.readings);
  if (rf.dependency) return fail(Stage::phy_rfk,*rf.dependency);
  if (rf.status != rfk::Status::ok) return fail(Stage::phy_rfk,rf.status);
  if (!checkpoint(Stage::phy_rfk)) return false;
  if (!held() || pending_page() || pending_command() || !rf.corrections ||
      pages.counts().released != 1 || session.counts().completed != 1)
    return fail(Stage::ready,Error::invalid_state);
  return checkpoint(Stage::ready);
}

rings::Status Cycle::consume_rx(size_t size) {
  if (!active_ || !same_device()) return rings::Status::inactive;
  if (!size || size > 11494) return rings::Status::malformed;
  auto& bank = active_->session.bank();
  auto slot = bank.arrive(rings::Queue::rxq,0xc000u | (4u + static_cast<unsigned>(size)));
  if (auto e = std::get_if<rings::Status>(&slot)) return *e;
  return bank.consume(std::get<rings::Item>(slot).ticket);
}

bool Cycle::start(const Scenario& s) {
  if (phase_ != Phase::cold) return false;
  auto expected = Ownership::free;
  if (!bus_.owner_.compare_exchange_strong(expected,Ownership::occupied)) {
    phase_ = Phase::closed;
    return fail(Stage::acquire,expected);
  }
  owns_ = true;
  phase_ = Phase::starting;
  try {
    interrupt_ = s.interrupt;
    observe_ = s.observe;
    // Freeze scalar settings and span boundaries across synchronous observers.
    const Scenario snapshot = s;
    const bool ready = run(snapshot);
    observe_ = {};
    if (!ready) finish();
    else phase_ = Phase::simulated_ready;
    return ready;
  } catch (...) {
    quarantine();
    throw;
  }
}

Cycle::~Cycle() {
  if (owns_) quarantine();
}

void Cycle::quarantine() noexcept {
  if (stop_error_ == Error::none) stop_error_ = Error::invalid_state;
  phase_ = Phase::quarantined;
  bus_.owner_.store(Ownership::quarantined);
  owns_ = false;
}

Error Cycle::close_pass() {
  if (!active_) return Error::none;
  if (!same_device()) return Error::wrong_device;
  auto& ctx = *active_;
  if (held()) {
    if (ctx.session.shutdown() != mailbox::Result::ok) {
      const auto error = ctx.session.stop_error_;
      return error == Error::none ? Error::invalid_state : error;
    }
  } else if (ctx.power.phase() == power::Phase::on) {
    if (auto e = ctx.power.finish_model(); e != Error::none) return e;
  }
  ctx.buffers.discard();
  active_.reset();
  return Error::none;
}

Error Cycle::shutdown() {
  if (phase_ == Phase::closed || phase_ == Phase::quarantined) return stop_error_;
  if (phase_ == Phase::starting) return Error::invalid_state;
  return finish();
}

Error Cycle::finish() {
  try {
    if (stop_error_ == Error::none) stop_error_ = close_pass();
  } catch (...) {
    quarantine();
    throw;
  }
  if (stop_error_ != Error::none) quarantine();
  else {
    phase_ = Phase::closed;
    if (owns_) bus_.owner_.store(Ownership::free);
    owns_ = false;
  }
  return stop_error_;
}
} // namespace axlab::bringup
