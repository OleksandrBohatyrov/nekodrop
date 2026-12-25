// SPDX-License-Identifier: GPL-2.0-only
#include "channel.h"

namespace axlab::channel {
namespace {
// Fixed width, little endian, independent of host struct layout.
uint32_t word(Bytes b, unsigned p) {
  uint32_t result = 0;
  for (unsigned i = 0; i < 4; ++i) result |= uint32_t(b[p+i]) << (8*i);
  return result;
}

Frame encode(Op op, uint64_t generation, uint64_t id, uint32_t offset = 0,
             uint32_t bytes = 0, uint8_t status = 0) {
  Frame f{'A','X','4','H',1,static_cast<uint8_t>(op),status,0};
  for (unsigned i = 0; i < 8; ++i) {
    f[8+i] = static_cast<uint8_t>(generation >> (8*i));
    f[16+i] = static_cast<uint8_t>(id >> (8*i));
  }
  for (unsigned i = 0; i < 4; ++i) {
    f[24+i] = static_cast<uint8_t>(offset >> (8*i));
    f[28+i] = static_cast<uint8_t>(bytes >> (8*i));
  }
  return f;
}

bool matches(Bytes b, const Frame& expected) {
  if (b.size() != expected.size()) return false;
  for (std::size_t i = 0; i < b.size(); ++i)
    if (b[i] != expected[i]) return false;
  return true;
}

bool valid(Op op, uint32_t offset, uint32_t bytes) {
  if (op == Op::receive)
    return bytes && bytes <= UINT16_MAX && offset <= UINT32_MAX - (bytes - 1);
  return (op == Op::poll || op == Op::close) && !offset && !bytes;
}
} // namespace

Endpoint::Endpoint(transport::Owner& owner, uint64_t expected)
    : owner_(owner), lease_(owner.open(expected)) {}

bool Endpoint::disconnect() {
  if (!lease_) return false;
  const auto lease = *lease_;
  lease_.reset();
  return owner_.close(lease);
}

bool Endpoint::arrive(uint64_t generation, uint64_t receive_id) {
  if (!lease_ || generation != this->generation() || !receive_id ||
      receive_id != receive_id_ || completed_) return false;
  completed_ = owner_.complete(*lease_,ticket_);
  return completed_;
}

std::optional<Frame> Endpoint::dispatch(Bytes b) {
  if (!lease_ || b.size() != Frame{}.size() || last_ == UINT64_MAX) return {};
  const auto op = static_cast<Op>(b[5]);
  const auto offset = word(b,24), bytes = word(b,28);
  const auto gen = generation();
  if (!valid(op,offset,bytes) ||
      !matches(b,encode(op,gen,last_+1,offset,bytes))) return {};

  ++last_;
  Status status = Status::rejected;
  if (owner_.phase() != transport::Phase::active) {
    disconnect();
    status = Status::failed;
  } else if (op == Op::close) {
    status = disconnect() ? Status::ok : Status::failed;
  } else if (op == Op::receive && !receive_id_) {
    if (auto item = owner_.rx(*lease_,offset,bytes)) {
      ticket_ = item->sequence;
      receive_id_ = last_;
      completed_ = false;
      status = Status::pending;
    }
  } else if (op == Op::poll && receive_id_) {
    status = completed_ ? Status::ok : Status::pending;
    if (completed_) receive_id_ = 0;
  }
  return encode(op,gen,last_,0,0,static_cast<uint8_t>(status));
}

std::optional<Frame> Client::request(Op op, uint32_t offset, uint32_t bytes) {
  if (closed() || waiting_ || last_ == UINT64_MAX || !valid(op,offset,bytes) ||
      (op == Op::receive && receiving_) || (op == Op::poll && !receiving_)) return {};
  waiting_ = op;
  return encode(op,generation_,++last_,offset,bytes);
}

std::optional<Status> Client::accept(Bytes b) {
  if (!waiting_) return {};
  const auto op = *waiting_;
  waiting_.reset();
  if (b.size() == Frame{}.size() && matches(b,encode(op,generation_,last_,0,0,b[6]))) {
    const auto status = static_cast<Status>(b[6]);
    if (status == Status::failed || (op == Op::close && status == Status::ok)) {
      generation_ = 0;
      return status;
    }
    if (op == Op::receive && status == Status::rejected) return status;
    if (op == Op::poll && status == Status::ok) {
      receiving_ = false;
      return status;
    }
    if (op != Op::close && status == Status::pending) {
      receiving_ = true;
      return status;
    }
  }
  generation_ = 0; // Unknown outcome. Tear down the endpoint, never replay.
  return {};
}
} // namespace axlab::channel
