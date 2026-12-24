// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "chip.h"
#include "firmware.h"
#include <algorithm>
#include <string_view>
#include <utility>

namespace axlab::compat {
enum class Reject {
  selection, ambiguous, hardware_id, changed, provenance, absent, length,
  content, cut, board
};

// Unique within a synthetic inventory. Never derived from the PCI tuple.
struct Candidate {
  uint64_t instance;
  std::string_view hardware_id;
};
struct Selection {
  std::span<const Candidate> inventory;
  uint64_t instance;
};
inline constexpr std::string_view hardware =
    R"(PCI\VEN_10EC&DEV_8852&SUBSYS_485217AA&REV_00)";

inline std::optional<Reject> validate(Selection s, uint64_t attached) {
  if (!s.instance || attached != s.instance) return Reject::selection;
  const Candidate* found = nullptr;
  for (const auto& c : s.inventory) {
    if (c.instance != s.instance) continue;
    if (found) return Reject::ambiguous;
    found = &c;
  }
  if (!found) return Reject::selection;
  if (found->hardware_id != hardware) return Reject::hardware_id;
  return {};
}

// One allowlisted synthetic MFW. No path, network, caller-supplied digest,
// vendor bytes or fallback to another family. SHA-256 pinned by policy.cmake.
struct Source {
  std::string_view name, revision, purpose;
  bool operator==(const Source&) const = default;
};
inline constexpr Source fixture{"axlab-8852a.mfw","3J-v1","offline-normal"};
inline constexpr auto reference = [] {
  std::array<uint8_t,2101> bytes{};
  bytes[0] = 0xff;
  bytes[1] = 1;
  bytes[17] = 1; // NORMAL, CV0, production
  bytes[20] = 32;
  bytes[24] = 0x15;
  bytes[25] = 8;
  bytes[57] = 1;
  bytes[68] = 0xe5;
  bytes[69] = 7;
  return bytes;
}();

using Checked = std::variant<fw::Image, fw::Error, Reject>;
inline Checked verify(Source source, fw::Bytes file, unsigned cv) {
  if (source != fixture) return Reject::provenance;
  if (file.empty()) return Reject::absent;
  if (file.size() != reference.size()) return Reject::length;
  if (cv != 1) return Reject::cut; // The fixture only models silicon CV1.
  auto parsed = fw::inspect(file,cv);
  if (auto err = std::get_if<fw::Error>(&parsed)) return *err;
  if (!std::equal(reference.begin(),reference.end(),file.begin())) return Reject::content;
  return std::get<fw::Image>(std::move(parsed));
}
} // namespace axlab::compat
