// SPDX-License-Identifier: GPL-2.0-only
// Format and selection adapted from Linux v6.18 rtw89/fw.{c,h}, core.h.
// Copyright(c) 2019-2020 Realtek Corporation
#include "firmware.h"

namespace axlab::fw {
namespace {
uint32_t word(Bytes b, size_t i) {
  return uint32_t{b[i]} | (uint32_t{b[i+1]} << 8) |
         (uint32_t{b[i+2]} << 16) | (uint32_t{b[i+3]} << 24);
}
Version version(Bytes b) { return {b[4], b[5], b[6], b[7]}; }

Result<Image> parse_v0(Bytes b, Entry entry) {
  if (b.size() < 32) return Error::truncated_header;
  if (b[15] != 0) return Error::unsupported_header;
  if (b[30] & 1) return Error::dynamic_header;
  const size_t count = b[25];
  if (!count || count > 10) return Error::invalid_count;
  size_t cursor = 32 + 16 * count;
  if (cursor > b.size()) return Error::truncated_header;

  Image image{entry, version(b), word(b, 8), b[31], {}};
  for (size_t i = 0; i < count; ++i) {
    const size_t h = 32 + 16 * i;
    const auto flags = word(b, h + 4);
    const auto type = static_cast<uint8_t>((flags >> 24) & 15);
    if (type == 9) return Error::security_section; // No MSSC/key handling.
    const auto length = flags & 0xffffffu;
    if (!length) return Error::invalid_section;
    const bool checksum = (flags & (1u << 28)) != 0;
    const auto stored = length + (checksum ? 8u : 0u);
    if (stored > b.size() - cursor) return Error::truncated_section;
    image.sections.push_back({cursor, word(b, h) & 0x1fffffffu, length, stored,
                              type, checksum, (flags & (1u << 29)) != 0});
    cursor += stored;
  }
  if (cursor != b.size()) return Error::trailing_data;
  return image;
}
} // namespace

Result<Directory> enumerate(Bytes file) {
  if (file.size() < 16) return Error::truncated_directory;
  if (file[0] != 0xff) return Error::bad_signature;
  const size_t count = file[1];
  if (!count) return Error::empty_directory;
  const size_t end = 16 + 16 * count;
  if (file.size() < end) return Error::truncated_directory;
  Directory dir{version(file), {}};
  for (size_t i = 16; i < end; i += 16) {
    const Entry e{file[i], file[i+1], file[i+2], word(file, i+4), word(file, i+8)};
    if (!e.size || e.offset < end || e.offset > file.size() ||
        e.size > file.size() - e.offset || e.size > UINT32_MAX - e.offset)
      return Error::invalid_image_range;
    for (const auto& prev : dir.entries)
      if (e.offset < prev.offset + prev.size && prev.offset < e.offset + e.size)
        return Error::overlap;
    dir.entries.push_back(e);
  }
  return dir;
}

Result<Entry> select_normal(std::span<const Entry> entries, std::optional<unsigned> cv) {
  if (!cv) return Error::unknown_cv;
  if (*cv >= 6) return Error::unsupported_cv; // core.h CHIP_CV_MAX
  std::optional<Entry> best;
  bool normal = false, production = false;
  for (const auto& e : entries) {
    if (e.type != 1) continue;
    normal = true;
    if (e.mp) continue;
    production = true;
    if (e.cv <= *cv && (!best || e.cv > best->cv)) best = e;
  }
  if (best) return *best;
  if (!normal) return Error::no_normal;
  return production ? Error::no_compatible_cv : Error::mp_only;
}

Result<Image> inspect(Bytes file, std::optional<unsigned> cv) {
  const auto dir = enumerate(file);
  if (auto err = std::get_if<Error>(&dir)) return *err;
  const auto selected = select_normal(std::get<Directory>(dir).entries, cv);
  if (auto err = std::get_if<Error>(&selected)) return *err;
  const auto e = std::get<Entry>(selected);
  return parse_v0(file.subspan(e.offset, e.size), e);
}
} // namespace axlab::fw
