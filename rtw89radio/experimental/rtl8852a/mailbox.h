// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "txwd.h"

namespace axlab::bringup { class Cycle; }
namespace axlab::mailbox {
struct Command {
  unsigned cls, function;
  bool receipt, done;
};
using Header = std::array<uint8_t,8>;
std::optional<Header> encode(Command cmd, uint8_t seq, size_t payload_size);
struct Ack {
  unsigned cls, function;
  uint8_t seq;
  std::optional<uint8_t> result; // absent for REC_ACK
};
std::optional<Ack> decode(std::span<const uint8_t> bytes);

enum class Phase { h2c_path, fwdl_path, init, ready, active, fault, closed, quarantined };
enum class Result { ok, dependency, bad_state, timeout, checksum, security, wrong_cv,
                    cancelled, lost, malformed, busy, stale, unexpected, rejected,
                    shutdown_failed };
struct Sample {
  unsigned delay_us; // relative to the beginning of this poll
  uint8_t ctrl;
};
struct Event {
  Phase phase;
  uint64_t time_us;
  Result result;
  bool operator==(const Event&) const = default;
};
struct Request {
  uint8_t seq;
  rings::Ticket ticket;
  bool operator==(const Request&) const = default;
};
struct Packet {
  Request request;
  Header header;
  std::vector<uint8_t> payload;
  rings::Descriptor bd;
};
struct Pending {
  Request request;
  Command cmd;
  uint64_t deadline;
  bool reclaimed = false, received = false;
  std::optional<Result> terminal;
  std::optional<uint8_t> firmware_code;
};
struct Counts {
  unsigned submitted = 0, receipts = 0, completed = 0, rejected = 0,
           expired = 0, cancelled = 0, abandoned = 0;
};

class Session {
public:
  Session(MockPcie& bus, power::Model& power, const buffers::Simulation& config)
      : bus_(bus), power_(power), config_(config), pages_(bus,power,config) {}
  Result poll(Sample sample);
  Result cancel_boot();
  Result activate(unsigned depth);
  std::variant<Packet,Result> send(Command cmd, std::span<const uint8_t> payload,
                                   unsigned budget_us);
  Result accept(std::span<const uint8_t> event, std::optional<Request> origin = {});
  Result reclaim(Request request);
  Result cancel(Request request);
  Result advance(unsigned us);
  Result shutdown();
  Phase phase() const { return phase_; }
  const auto& trace() const { return trace_; }
  const auto& counts() const { return counts_; }
  std::optional<Pending> pending(uint8_t seq) const { return pending_[seq]; }
  uint64_t time_us() const { return now_; }
  bool held() const { return pages_.held(); }
private:
  friend class bringup::Cycle;
  Error arm();
  buffers::Result configure(buffers::Simulation&, const buffers::Scenario&);
  rings::Bank& bank() { return pages_.bank_; }
  Result check();
  Result fail(Result why);
  void retire(uint8_t seq);
  MockPcie& bus_;
  power::Model& power_;
  const buffers::Simulation& config_;
  rings::TxPages pages_;
  Error stop_error_ = Error::none;
  Phase phase_ = Phase::h2c_path;
  uint64_t now_ = 0;
  uint8_t next_ = 0;
  std::array<std::optional<Pending>,256> pending_{};
  std::array<bool,256> used_{};
  std::vector<Event> trace_;
  Counts counts_;
};
} // namespace axlab::mailbox
