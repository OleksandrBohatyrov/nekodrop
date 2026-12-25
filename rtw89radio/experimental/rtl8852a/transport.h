// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "rings.h"
#include <map>

namespace axlab::transport {
// Test-side resource evidence. Never supplied by an RX request.
struct Window {
  unsigned bar;
  uint64_t translated, bytes;
  bool memory;
};
enum class Origin { device_logical, cpu_virtual, pfn };
struct Buffer {
  Origin origin;
  uint64_t base, bytes;
};
struct Resources {
  Identity id;
  uint64_t instance;
  std::span<const Window> windows;
  Buffer buffer;
};
struct Faults {
  uint32_t busy = 0;
  std::size_t lost_at = 0;
  Error finish = Error::none;
};
struct Lease {
  uint64_t instance, generation;
  bool operator==(const Lease&) const = default;
};
struct Pending {
  Lease lease;
  uint64_t sequence;
  rings::Descriptor bd;
};
enum class Phase { rejected, available, active, retired, quarantined };

// One serialized lab per test scenario. Outlives all device objects.
class Lab {
public:
  Lab() = default;
  Lab(const Lab&) = delete;
  Lab& operator=(const Lab&) = delete;
private:
  friend class Owner;
  std::map<uint64_t,uint64_t> held_; // instance -> generation
  uint64_t generation_ = 0;
};

// Lease is a correlation key,
// not authorization. No client-supplied BAR, register, pointer or TX opcode.
class Owner {
public:
  Owner(Lab&, const Resources&, Faults = {});
  std::optional<Lease> open(uint64_t expected_instance);
  std::optional<Pending> rx(Lease, uint64_t offset, unsigned bytes);
  bool complete(Lease, uint64_t sequence);
  bool close(Lease);
  void d0_exit();
  void revoke();
  Phase phase() const { return phase_; }
  Error primary() const { return primary_; }
  Error cleanup() const { return cleanup_; }
  bool retained() const { return dma_ && dma_->holds_token(); }
  std::size_t operations() const { return bus_.log.size(); }
private:
  bool current(Lease l) const { return phase_ == Phase::active && l == lease_; }
  bool stop(Phase next);
  Lab& lab_;
  MockPcie bus_;
  MockPower power_;
  MockFirmware firmware_;
  std::optional<DmaModel> dma_;
  Buffer buffer_;
  Phase phase_ = Phase::rejected;
  Lease lease_{};
  uint64_t sequence_ = 0;
  bool pending_ = false;
  Error primary_ = Error::none, cleanup_ = Error::none;
};
} // namespace axlab::transport
