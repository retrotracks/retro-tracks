// Teddy Matsumoto's DIET, a packer for DOS that Titus also took to the Nintendo 64: "9D 89 dlz" (behind four bytes that end
// a program), so many bytes, a check, how long it is, then the stream.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace gamemusic {

// DIET's: bits from words of 16, the lowest first, the bytes between them.
inline std::vector<uint8_t> unDiet(const uint8_t* in, size_t size, size_t want) {
  std::vector<uint8_t> out;
  size_t p = 0;
  bool over = false;
  const auto byte = [&]() -> int { if (p < size) return in[p++]; over = true; return 0; };
  const auto word = [&] { const int low = byte(); return low | byte() << 8; };
  int bits = word(), left = 16;
  const auto bit = [&] {
    const int r = bits & 1;
    bits >>= 1;
    if (--left == 0) bits = p < size ? word() : 0, left = 16;
    return r;
  };
  while (out.size() < want && !over) {
    if (bit()) { out.push_back(uint8_t(byte())); continue; }
    const bool longer = bit();
    const int low = byte();
    int high = 0xFF, count = 2;
    if (!longer) {
      if (bit()) {
        for (int i = 0; i < 3; ++i) high = (high << 1 | bit()) & 0xFF;
        high = (high - 1) & 0xFF;
      } else if (low == 0xFF) {
        if (bit()) continue;
        break;
      }
    } else {
      high = (high << 1 | bit()) & 0xFF;
      if (!bit()) {
        int less = 2;
        for (int i = 0; i < 3 && !bit(); ++i) high = (high << 1 | bit()) & 0xFF, less = less << 1 & 0xFF;
        high = (high - less) & 0xFF;
      }
      count = 0;
      for (int i = 3; i <= 6 && !count; ++i) if (bit()) count = i;
      if (!count) {
        if (bit()) count = 7 + bit();
        else if (bit()) count = byte() + 17;
        else { for (int i = 0; i < 3; ++i) count = count << 1 | bit(); count += 9; }
      }
    }
    const size_t back = size_t(0x10000 - (high << 8 | low));
    if (back > out.size()) return {};
    for (; count > 0 && out.size() < want; --count) out.push_back(out[out.size() - back]);
  }
  return out.size() == want ? out : std::vector<uint8_t>();
}

}  // namespace gamemusic
