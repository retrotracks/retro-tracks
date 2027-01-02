// A song as an Amiga's sound chip was told to play it: which piece of sound each of the four voices reads, how fast, how loud.
// (Written down by chips/amiga500.cpp; the form stands there.)
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace gamemusic {

class PaulaSong {
public:
  static constexpr int kRate = 44100;
  static bool is(const uint8_t* b, size_t size);
  static std::unique_ptr<PaulaSong> open(std::vector<uint8_t> bytes);
  double seconds() const { return double(until_) / clock_; }
  double loop() const { return loop_ < 0 ? -1 : double(loop_) / clock_; }
  void restart();
  void render(int16_t* stereo, int frames);  // null: only goes on

private:
  struct Voice {
    int block = -1;
    uint32_t word = 0;
    int64_t begins = 0, ends = 0;  // of the present word (two samples)
    uint32_t period = 0;
    int volume = 0;
    bool on = false;
    float held = 0;                // what stands at the way out when nothing is read any more
  };
  struct Order { int64_t at; uint8_t what; uint32_t value; };
  void go(Voice& v, int64_t until) const;
  void take(const Order& o);
  std::vector<uint8_t> bytes_;
  std::vector<std::pair<size_t, uint32_t>> blocks_;
  std::vector<Order> orders_;
  size_t next_ = 0, back_ = 0;
  double clock_ = 7093790, time_ = 0;
  int64_t until_ = 0, loop_ = -1;
  Voice voice_[4];
  bool filter_ = false;
  double low_[2][4] = {};
};

} // namespace gamemusic
