// What the machines with a 6502 have in common for the search (atari.cpp, commodore.cpp): how a function is called out of the
// program's rest, how a state is kept, and what the program is seen to hand to its functions.
// Writes as they are kept: 0x00-0xDF a register of the sound chip (each machine's own numbers); 0xE00, 0xF00 | voice: a note, its
// height in two bytes (128 a semitone; 0x8000 on: noise).
#pragma once

#include "m6502.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <set>
#include <vector>

namespace gamemusic {
namespace {

constexpr uint64_t kNeverAgain = ~uint64_t(0);

struct MosCore {
  uint8_t a, x, y, p, sp;
  uint16_t pc;
  bool lost, soon, waits;  // waits: a 65C02 told to wait for an interrupt
  uint16_t blanks;         // zeros met where a program should be
  uint64_t clock, event;   // event: when something happens next
  uint64_t dirty;          // when the sound chip was last written to; 0 = nothing new
  uint8_t was[4];          // how loud each voice was at the last look
  uint16_t pitch[4];       // and what it played
};

inline int halfTones(double hertz) { return hertz > 8 ? std::clamp(int(std::lround((69 + 12 * std::log2(hertz / 440)) * 128)), 0, 0x7FFF) : 0; }

// `Own`: the machine itself, with a struct `s` made from MosCore and what m6502.h asks for; program(): the bytes the program
// lies in, one after the other; bankOf(place in them): the upper half of functionAt for it, addressOf: its address.
template <class Own> class MosMachine : public ChipMachine {
public:
  static constexpr bool kCmos = false;
  static constexpr bool kProgramInRam = false;
  static constexpr bool kExact = false;
  static constexpr bool kShuts = false;  // an interrupt gets in between CLI and SEI

  void run(uint64_t until, Watch* watch) override {
    if (watch) m6502::run(own(), own().s, until, watch);
    else m6502::run(own(), own().s, until, static_cast<Watch*>(nullptr));
  }
  uint64_t clock() const override { return own().s.clock; }
  void keep(std::vector<uint8_t>& state) const override {
    state.resize(sizeof own().s);
    std::memcpy(state.data(), &own().s, sizeof own().s);
  }
  void back(const std::vector<uint8_t>& state) override {
    if (state.size() == sizeof own().s) std::memcpy(static_cast<void*>(&own().s), state.data(), sizeof own().s);
    writes_.clear();
  }
  void rest() override {
    own().s.pc = Own::kRest, own().s.waits = false;
    if (own().s.sp < 0x40) own().s.sp = 0xE0;
  }
  bool resting() const override { return own().s.pc == Own::kRest; }
  void still(bool on) override { still_ = on; }
  void hold(bool on) override { hold_ = on; }
  bool flags(int value) override {
    auto& s = own().s;
    if (value >= 0) s.p = uint8_t((s.p & ~0x82) | (value & 0x80) | (value & 0xFF ? 0 : 2));
    return true;
  }
  bool call(uint32_t function, const uint8_t* r, uint64_t mapper, uint64_t most) override {
    auto& s = own().s;
    const uint64_t was = own().mapperNow();
    s.a = r[0], s.x = r[1], s.y = r[2], s.waits = false;
    own().mapperTo(mapper);
    held_ = hold_;
    const uint16_t home = uint16_t(Own::kRest - 1);
    own().put(uint16_t(0x100 | s.sp), uint8_t(home >> 8)), --s.sp;
    own().put(uint16_t(0x100 | s.sp), uint8_t(home)), --s.sp;
    const uint8_t sp = s.sp;
    s.pc = uint16_t(function);
    const uint64_t until = s.clock + most;
    while (s.clock < until && !s.lost) {
      run(s.clock + 1, tracing);
      if (s.pc == Own::kRest && s.sp >= uint8_t(sp + 2)) {
        held_ = false;
        own().mapperTo(was);
        return true;
      }
    }
    held_ = false;
    return false;
  }
  int registers() const override { return 3; }
  std::vector<int> handed(uint32_t where, int in) const override {
    // "Load A with, jump to"; "load A with, store it at".
    const uint8_t low = uint8_t(where), high = uint8_t(where >> 8);
    const auto [p, size] = own().program();
    static const uint8_t load[] = {0xA9, 0xA2, 0xA0}, far[] = {0x8D, 0x8E, 0x8C}, near[] = {0x85, 0x86, 0x84};
    std::vector<int> all;
    if (in > 2) return all;
    for (size_t i = 8; i + 3 < size; ++i) {
      const uint8_t op = p[i];
      if (in < 0) {
        for (int k = 0; k < 3; ++k) {
          if (!(op == far[k] && p[i + 1] == low && p[i + 2] == high) && !(op == near[k] && !high && p[i + 1] == low)) continue;
          if (p[i - 2] == load[k]) all.push_back(p[i - 1]);
        }
        continue;
      }
      if (!((op == 0x20 || op == 0x4C) && p[i + 1] == low && p[i + 2] == high) || !own().reaches(i, where)) continue;
      for (size_t back = 2; back <= 8; ++back) {
        if (p[i - back] != load[in]) continue;
        all.push_back(p[i - back + 1]);
        break;
      }
    }
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    return all;
  }
  std::vector<ChipMachine::Site> sites() const override {
    std::vector<ChipMachine::Site> all;
    if (!own().addressed()) return all;
    const auto [p, size] = own().program();
    for (size_t i = 8; i + 3 < size; ++i) {
      if (p[i] != 0x20) continue;
      ChipMachine::Site s{uint32_t(i), uint32_t(i + 3), own().siteAt(i, uint16_t(p[i + 1] | p[i + 2] << 8)), 0, {}};
      if (!s.function) continue;
      for (int n = 0; n < 3; ++n) {
        const uint8_t op = p[s.from - 2];
        const int in = op == 0xA9 ? 0 : op == 0xA2 ? 1 : op == 0xA0 ? 2 : -1;
        if (in < 0 || (s.known >> in & 1) || s.from < 8) break;
        s.known |= uint8_t(1 << in), s.registers[in] = p[s.from - 1], s.from -= 2;
      }
      all.push_back(s);
    }
    return all;
  }
  std::vector<uint32_t> callsOf(uint32_t function) const override {
    std::vector<uint32_t> all;
    if (!own().addressed()) return all;
    const uint32_t bank = function & 0xFF0000;
    for (uint32_t pc = function & 0xFFFF, n = 0; n < 60 && pc < 0xFFF0; ++n) {
      const uint8_t op = cartridge(bank | pc), low = op & 15;
      const uint32_t to = uint32_t(cartridge(bank | (pc + 1)) | cartridge(bank | (pc + 2)) << 8);
      if (op == 0x60 || op == 0x40 || op == 0 || op == 0xDB) break;
      if (op == 0x20 || op == 0x4C) all.push_back(own().functionAt(uint16_t(to)));
      if (op == 0x4C || op == 0x6C || op == 0x7C) break;
      pc += op == 0x20 || low >= 12 || (low == 9 && (op & 16)) ? 3 : low == 8 || low == 10 || low == 11 || low == 3 ? 1 : 2;
    }
    return all;
  }
  bool breaks(uint32_t from, uint32_t to) const override {
    const auto [p, size] = own().program();
    for (uint32_t i = from; i < to && i < size; ++i) if (p[i] == 0x60 || p[i] == 0x4C || p[i] == 0x40 || p[i] == 0x80 || p[i] == 0x20) return true;
    return false;
  }
  uint32_t siteAt(size_t, uint16_t address) const { return own().functionAt(address); }
  bool reaches(size_t, uint32_t) const { return true; }  // may a call from this place in the program mean this function?
  std::vector<int> asksAt(uint32_t function) const override {
    std::vector<int> all;
    const uint32_t bank = function & 0xFF0000;
    uint32_t pc = function & 0xFFFF;
    std::set<int> set;  // (what the function itself has put somewhere is no question)
    for (int n = 0; n < 12 && pc < 0xFFF0; ++n) {
      const uint8_t op = cartridge(bank | pc), a = cartridge(bank | (pc + 1)), b = cartridge(bank | (pc + 2));
      switch (op) {
        case 0x4C: pc = uint32_t(a | b << 8); continue;
        case 0xA9: case 0xA2: case 0xA0: case 0x29: case 0xC9: case 0x09: case 0xE9: case 0x69: case 0xC0: case 0xE0: pc += 2; continue;
        case 0x85: case 0x86: case 0x84: set.insert(a), pc += 2; continue;
        case 0x8D: case 0x8E: case 0x8C: set.insert(a | b << 8), pc += 3; continue;
        case 0xA5: case 0xA6: case 0xA4: if (!set.count(a)) all.push_back(own().ramAt(a)); set.insert(a); if (all.size() > 1) return all; pc += 2; continue;
        case 0xAD: case 0xAE: case 0xAC: {
          const uint16_t at = uint16_t(a | b << 8);
          if (own().ramHere(at) && !set.count(at)) all.push_back(own().ramAt(at));
          set.insert(at);
          if (all.size() > 1) return all;
          pc += 3;
          continue;
        }
        case 0xAA: case 0xA8: case 0x8A: case 0x98: case 0x0A: case 0x4A: case 0x18: case 0x38: case 0x78: case 0x48: case 0x08: case 0xEA: ++pc; continue;
        case 0xF0: case 0xD0: case 0x30: case 0x10: pc += 2; continue;  // (asked whether there is something to do)
        default: return all;
      }
    }
    return all;
  }
  uint32_t twin(uint32_t function) const override { return function; }
  std::vector<uint64_t> twins(uint32_t, uint64_t) override { return {}; }
  bool lost() const override { return own().s.lost; }
  std::vector<ChipWrite>& writes() override { return writes_; }
  bool chip(const ChipWrite& w) const override { return w.where < 0x100 || w.where >= 0xE00; }
  uint32_t note(const ChipWrite& w, uint8_t* r) const override {
    if (w.where == 0xE00) r[0] = w.value;
    if ((w.where & 0xFF00) != 0xF00) return 0;
    return uint32_t((w.where & 0xFF) + 1) << 16 | uint32_t(r[0]) << 8 | w.value;
  }
  bool silent(const uint8_t*) const override { return false; }
  double height(uint32_t note, bool& fine) const override {
    fine = true;
    return note & 0x8000 ? -1 : double(note & 0x7FFF) / 128;
  }

  // --- For the processor ---
  bool still() const { return still_; }
  bool nmi() { return false; }
  bool irq() const { return false; }
  uint32_t slow(uint16_t) const { return 0; }
  bool nowhere(uint16_t) const { return false; }
  uint64_t mapperNow() const { return 0; }
  void mapperTo(uint64_t) {}

protected:
  Own& own() { return static_cast<Own&>(*this); }
  const Own& own() const { return static_cast<const Own&>(*this); }
  std::vector<ChipWrite> writes_;
  bool still_ = false, hold_ = false, held_ = false;

  // A voice as it stands once the writes are over: a note begins when it gets louder all at once, or when its pitch leaps.
  void voice(int c, int loud, int pitch) {
    auto& s = own().s;
    if (loud > 0) {
      if (loud >= s.was[c] + 3 || !s.was[c] || std::abs(pitch - int(s.pitch[c])) > 90) {
        s.pitch[c] = uint16_t(pitch);
        writes_.push_back({s.clock, 0xE00, uint8_t(pitch >> 8)}), writes_.push_back({s.clock, uint16_t(0xF00 | c), uint8_t(pitch)});
      }
    }
    s.was[c] = uint8_t(std::max(0, loud));
  }
  // Buttons, one after the other as the lot falls, the same every time: a number from 0 to 31 for this turn.
  static uint32_t lot(uint64_t turn, int hands) {
    uint32_t x = uint32_t(turn) * 2654435761u ^ uint32_t(hands) * 2246822519u;
    x ^= x >> 15, x *= 3266489917u, x ^= x >> 13, x *= 668265263u, x ^= x >> 16;
    return x & 31;
  }
};

}  // namespace
}  // namespace gamemusic
