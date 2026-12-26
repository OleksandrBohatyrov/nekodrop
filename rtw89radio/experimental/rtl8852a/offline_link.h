// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "bringup.h"
#include "kmdf/rx_path.h"

namespace axlab::link {
using Wire = std::vector<uint8_t>;
using Mac = std::array<uint8_t,6>;
enum class Status { ok, inactive, changed, malformed, unsupported, tx_disabled,
                    filtered, wrong_channel, bad_frame, ring_failure };
struct Reception {
  Wire wire;
  std::optional<std::array<uint8_t,16>> schedule;
};
using Result = std::variant<Status,Reception>;

// One in-memory radio_link v3 conversation per Cycle. No IPC or RF backend.
class Offline {
public:
  explicit Offline(MockPcie& bus) : cycle_(bus) {}
  std::optional<Wire> connect(const bringup::Scenario&, uint8_t channel);
  Status command(fw::Bytes message);
  Result receive(fw::Bytes descriptor, uint8_t channel, int8_t dbm);
  Result receive_virtual_data(fw::Bytes descriptor, uint8_t channel, int8_t dbm);
  Result receive_virtual_ip(fw::Bytes descriptor, uint8_t channel, int8_t dbm);
  Result receive_mesh(fw::Bytes descriptor, uint8_t channel, int8_t dbm);
  Error disconnect();
  uint64_t copied() const { return path_.copied; }
  AxBufferState buffer_state() const { return pool_.state; }
  const bringup::Cycle& cycle() const { return cycle_; }
  uint8_t channel() const { return channel_; }
  static constexpr bool tx_allowed = false;
private:
  enum class Frame { action, fixture, ip, mesh };
  Result receive_frame(fw::Bytes, uint8_t, int8_t, Frame);
  Status check();
  bool copy_rx(fw::Bytes input, Wire& output);
  bringup::Cycle cycle_;
  AxPool pool_{};
  AxRxPath path_{};
  Wire shadow_;
  uint8_t channel_ = 0;
  Mac address_{}, filter_{};
};
} // namespace axlab::link
