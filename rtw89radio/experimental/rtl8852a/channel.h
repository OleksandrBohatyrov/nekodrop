// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "transport.h"

namespace axlab::channel {
using Frame = std::array<uint8_t,32>;
using Bytes = std::span<const uint8_t>;
enum class Op : uint8_t { receive = 1, poll = 2, close = 3 };
enum class Status : uint8_t { ok = 1, pending = 2, rejected = 3, failed = 4 };

// Trusted setup binds one simulated file to an Owner before any wire traffic.
// The Owner and its Lab must outlive the endpoint. Calls are serialized.
class Endpoint {
public:
  Endpoint(transport::Owner& owner, uint64_t expected);
  Endpoint(const Endpoint&) = delete;
  Endpoint& operator=(const Endpoint&) = delete;
  ~Endpoint() { disconnect(); }
  uint64_t generation() const { return lease_ ? lease_->generation : 0; }
  std::optional<Frame> dispatch(Bytes);
  bool disconnect();
  // Only the test-side producer can signal completion. No wire equivalent.
  bool arrive(uint64_t generation, uint64_t receive_id);
private:
  transport::Owner& owner_;
  std::optional<transport::Lease> lease_;
  uint64_t last_ = 0, receive_id_ = 0, ticket_ = 0;
  bool completed_ = false;
};

class Client {
public:
  explicit Client(uint64_t generation) : generation_(generation) {}
  Client(const Client&) = delete;
  Client& operator=(const Client&) = delete;
  std::optional<Frame> request(Op, uint32_t offset = 0, uint32_t bytes = 0);
  std::optional<Status> accept(Bytes);
  bool closed() const { return generation_ == 0; }
private:
  uint64_t generation_, last_ = 0;
  std::optional<Op> waiting_;
  bool receiving_ = false;
};
} // namespace axlab::channel
