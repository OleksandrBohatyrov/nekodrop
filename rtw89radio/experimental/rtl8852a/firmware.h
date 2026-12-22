// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <variant>
#include <vector>

namespace axlab::fw {
using Bytes = std::span<const uint8_t>;
using Version = std::array<uint8_t, 4>;
enum class Error {
  truncated_directory, bad_signature, empty_directory, invalid_image_range,
  overlap, unknown_cv, unsupported_cv, no_normal, mp_only, no_compatible_cv,
  truncated_header, unsupported_header, dynamic_header, invalid_count,
  security_section, invalid_section, truncated_section, trailing_data
};
template<class T> using Result = std::variant<T, Error>;

struct Entry {
  uint8_t cv, type, mp;
  uint32_t offset, size;
};
struct Directory {
  Version version;
  std::vector<Entry> entries;
};
struct Section {
  size_t offset; // Relative to the selected image, including its header.
  uint32_t address, length, stored_length;
  uint8_t type;
  bool checksum, redownload;
  bool operator==(const Section&) const = default;
};
struct Image {
  Entry entry;
  Version version;
  uint32_t commit;
  uint8_t command_version;
  std::vector<Section> sections;
};
Result<Directory> enumerate(Bytes file);
Result<Entry> select_normal(std::span<const Entry> entries, std::optional<unsigned> silicon_cv);
// Revalidate the directory and parse only the winning NORMAL image.
Result<Image> inspect(Bytes file, std::optional<unsigned> silicon_cv);
} // namespace axlab::fw
