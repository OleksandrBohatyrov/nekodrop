// SPDX-License-Identifier: GPL-2.0-only
#include "firmware.h"
#include "fixtures.h" // CHECK remains active in Release
#include <iostream>

namespace {
using namespace axlab::fw;
using Data = std::vector<uint8_t>;

// Hand-coded directory (CV 2 then 0) and two v0 headers. Payloads are dummy bytes.
const Data sample{
  255,2,0,0, 9,8,7,6, 0,0,0,0, 0,0,0,0,
  2,1,0,0, 48,0,0,0, 77,0,0,0, 0,0,0,0,
  0,1,0,0, 125,0,0,0, 49,0,0,0, 0,0,0,0,
  0,0,0,0, 1,2,3,4, 0x78,0x56,0x34,0x12, 0,0,0,0,
  0,0,0,0, 0,0,0,0, 0,2,0,0, 0,0,0,7,
  0x34,0x12,0,0xe0, 3,0,0,0x31, 0,0,0,0, 0,0,0,0,
  0,0,1,0, 2,0,0,2, 0,0,0,0, 0,0,0,0,
  11,12,13, 0,0,0,0,0,0,0,0, 14,15,
  0,0,0,0, 5,6,7,8, 0,0,0,0, 0,0,0,0,
  0,0,0,0, 0,0,0,0, 0,1,0,0, 0,0,0,0,
  0,0,0,0, 1,0,0,1, 0,0,0,0, 0,0,0,0, 42
};

void metadata() {
  const auto dir = std::get<Directory>(enumerate(sample));
  CHECK((dir.version == Version{9,8,7,6}));
  CHECK(dir.entries.size() == 2 && dir.entries[1].size == 49);
  const auto image = std::get<Image>(inspect(sample, 2));
  CHECK((image.version == Version{1,2,3,4}));
  CHECK(image.commit == 0x12345678 && image.command_version == 7);
  CHECK(image.entry.offset == 48 && image.entry.size == 77);
  const std::vector<Section> expected{
    {64,0x1234,3,11,1,true,true}, {75,0x10000,2,2,2,false,false}};
  CHECK(image.sections == expected);
  CHECK(std::get<Image>(inspect(sample, 2)).sections == expected);
  // Release version is metadata, not a Linux A selection criterion.
  auto other = sample;
  other[52] = 255;
  CHECK(std::get<Image>(inspect(other, 2)).version[0] == 255);
}

void selection() {
  CHECK(std::get<Error>(inspect(sample, std::nullopt)) == Error::unknown_cv);
  for (auto cv : {6u,255u,65536u})
    CHECK(std::get<Error>(inspect(sample, cv)) == Error::unsupported_cv);
  for (unsigned cv = 0; cv < 6; ++cv)
    CHECK(std::get<Image>(inspect(sample, cv)).entry.offset == (cv < 2 ? 125u : 48u));
  auto b = sample;
  b[32] = 2;
  CHECK(std::get<Error>(inspect(b, 1)) == Error::no_compatible_cv);
  CHECK(std::get<Image>(inspect(b, 2)).entry.offset == 48);
  b[32] = 0;
  b[18] = 2;
  CHECK(std::get<Image>(inspect(b, 2)).entry.offset == 125);
  b[34] = 1;
  CHECK(std::get<Error>(inspect(b, 2)) == Error::mp_only);
  b[17] = 3;
  b[33] = 5;
  CHECK(std::get<Error>(inspect(b, 2)) == Error::no_normal);
}

void malformed() {
  for (size_t n = 0; n < sample.size(); ++n)
    CHECK(std::holds_alternative<Error>(inspect(Bytes(sample).first(n), 2)));
  const auto reject = [](size_t pos, uint8_t value, Error why) {
    auto b = sample;
    b[pos] = value;
    CHECK(std::get<Error>(inspect(b, 2)) == why);
  };
  reject(0,0,Error::bad_signature);
  reject(1,0,Error::empty_directory);
  reject(1,255,Error::truncated_directory);
  reject(20,47,Error::invalid_image_range);
  reject(24,0,Error::invalid_image_range);
  reject(36,124,Error::overlap);
  reject(40,50,Error::invalid_image_range);
  reject(24,31,Error::truncated_header);
  reject(24,63,Error::truncated_header);
  reject(24,76,Error::truncated_section);
  reject(63,1,Error::unsupported_header);
  reject(63,255,Error::unsupported_header);
  reject(73,0,Error::invalid_count);
  reject(73,11,Error::invalid_count);
  reject(78,1,Error::dynamic_header);
  reject(84,0,Error::invalid_section);
  reject(86,255,Error::truncated_section);
  reject(87,9,Error::security_section);
  reject(100,1,Error::trailing_data);
  for (size_t pos : {20u,24u}) {
    auto b = sample;
    for (size_t i = 0; i < 4; ++i) b[pos+i] = 255;
    CHECK(std::get<Error>(inspect(b, 2)) == Error::invalid_image_range);
  }
  for (size_t i = 0; i < sample.size(); ++i) {
    for (unsigned bit = 1; bit < 256; bit <<= 1) {
      auto b = sample;
      b[i] ^= static_cast<uint8_t>(bit);
      const auto result = inspect(b, 2);
      if (auto img = std::get_if<Image>(&result)) {
        CHECK(img->entry.type == 1 && !img->entry.mp && img->entry.cv <= 2);
        for (auto& s : img->sections)
          CHECK(s.offset + s.stored_length <= img->entry.size);
      }
    }
  }
}
} // namespace

int main() {
  try {
    metadata();
    selection();
    malformed();
    std::cout << "PASS synthetic MFW enumeration, CV selection and v0 sections\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
