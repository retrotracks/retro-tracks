// The register writes of a song for the AdLib card, in order.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <memory>

#include "../gamemusic/dos_opl.h"

namespace gamemusic {

// Where a channel's first operator has its registers.
inline constexpr int kDosOperator[9] = {0, 1, 2, 8, 9, 10, 16, 17, 18};

// The register writes, in order. A key let go and struck again at the same moment needs a few samples in between, as the
// card's own slowness gave it; without them the chip would not start the note anew.
class DosWrites {
public:
  explicit DosWrites(const char* kind) : song(std::make_shared<NoteSong>()) { song->kind = kind; }
  std::shared_ptr<NoteSong> song;
  void time(double samples) { now_ = std::max(now_, int64_t(std::llround(samples))); }
  void put(int reg, int value) {
    const bool drums = reg == 0xBD;
    if (drums || (reg >= 0xB0 && reg <= 0xB8)) {
      const int keys = drums ? 0x1F : 0x20, slot = drums ? 9 : reg - 0xB0, was = held_[size_t(slot)];
      const int off = was & ~value & keys, on = value & ~was & keys;
      if (off) offAt_[size_t(slot)] = now_;
      if (on) {
        if (now_ - offAt_[size_t(slot)] < 3) now_ = offAt_[size_t(slot)] + 3;
        ++song->notes;
      }
      held_[size_t(slot)] = value & keys;
    }
    song->events.push_back({now_, 1, 0, uint8_t(reg), uint8_t(value)});
  }

private:
  int64_t now_ = 0;
  std::array<int, 10> held_{};
  std::array<int64_t, 10> offAt_{-9, -9, -9, -9, -9, -9, -9, -9, -9, -9};
};

} // namespace gamemusic
