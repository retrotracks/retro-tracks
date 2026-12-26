// A Nintendo Virtual Boy without picture and sound, for watching what a game does with its sound chip (watch.h). The NEC
// V810 runs the game; of the video chip its interrupts, its status and its memory are kept (games unpack things there);
// the VSU (six voices: five play waves the game draws itself, one makes noise) is what is heard.
//
// Time outside is counted in fourths of the processor's clock (5,000,000 a second), so that a moment two minutes in still
// fits a recipe.
//
// The V810 has no stack for calls: a call leaves its way back in r31. So the calls are kept here, in a stack of their own
// (`calls`), and the search sees the depth of that as if it were a stack.
//
// Writes to the VSU are 0x400 + its register's number (its address / 4: 0 to 0x9F the five waves, 0xA0 to 0xBF the
// modulation, 0x100 + 16 * voice the voices' own). What the search keeps (note(), standing()): 8 * voice + register, and
// at 0x30 + 2 * voice the pitch last told.
//
// The search's eight registers: r6, r7 and r8 (what a function is handed), their lowest byte; then the rest of r6 and r7.
#include "watch.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <set>

namespace gamemusic {

namespace {

constexpr uint32_t kRest = 0x03FFFFF0;  // (nothing lies there)
constexpr uint64_t kFrame = 400000;     // clocks of the processor in one of the display's fiftieths of a second
constexpr double kClock = 5000000.0;    // time as it is told outside
constexpr int kDeep = 200;

enum : uint32_t { fZ = 1, fS = 2, fV = 4, fC = 8, fID = 0x1000, fAE = 0x2000, fEP = 0x4000, fNP = 0x8000 };

struct Call { uint32_t back; bool interrupt; };

struct Core {
  uint32_t r[32], pc, psw, eipc, eipsw, fepc, fepsw, ecr, chcw, adtre;
  uint64_t clock;                  // of the processor: 20,000,000 a second
  uint64_t frameAt;                // when the picture began
  uint64_t vipAt, timerAt, padAt;  // when something happens next
  int vipStep;
  uint32_t frame;
  bool halt, lost;
  uint16_t pending, enabled, dpctrl, xpctrl, frmcyc, waited, dpstts, xpstts, vip[0x40];
  uint8_t shown;                   // which of the two pictures is on show
  uint8_t tcr, scr;
  uint16_t reload, count;
  bool zero, asked;                // the timer ran out; and its interrupt is still to be answered
  uint16_t pad;
  uint32_t loopAt, loopRegisters[32];
  bool stirred;                    // something was written or looked up since: not an idle turn
  int deep;
  Call calls[kDeep];
  uint8_t vsu[0x200];
  uint8_t ram[0x10000], sram[0x4000], video[0x40000];
};

class VirtualBoy final : public ChipMachine {
public:
  explicit VirtualBoy(std::shared_ptr<const std::vector<uint8_t>> rom) : rom_(std::move(rom)) {
    mask_ = 1;
    while (mask_ < rom_->size()) mask_ <<= 1;
    --mask_;
    // Who calls whom, for what a function is handed (handed()).
    const auto& b = *rom_;
    for (size_t i = 0; i + 4 <= b.size(); i += 2) {
      const uint32_t w = uint32_t(b[i] | b[i + 1] << 8);
      if ((w >> 10) != 0x2B) continue;
      const uint32_t to = (uint32_t(i) + uint32_t(int32_t(((w & 0x3FF) << 16 | uint32_t(b[i + 2] | b[i + 3] << 8)) << 6) >> 6)) & uint32_t(mask_);
      if (to < b.size() && !(to & 1)) sites_.push_back({to, uint32_t(i)});
    }
    std::sort(sites_.begin(), sites_.end());
    power();
  }

  void power() override {
    std::memset(&s, 0, sizeof s);
    s.pc = 0xFFFFFFF0, s.psw = fNP;
    s.vipAt = 0, s.timerAt = s.padAt = kNever;
    s.reload = s.count = 0xFFFF;
    s.pad = 2;
    s.loopAt = 1;
    writes_.clear();
  }

  uint64_t clock() const override { return s.clock >> 2; }
  double clocksASecond() const override { return kClock; }
  double clocksAFrame() const override { return double(kFrame) / 4; }
  void keep(std::vector<uint8_t>& state) const override {
    state.resize(sizeof s);
    std::memcpy(state.data(), &s, sizeof s);
  }
  void back(const std::vector<uint8_t>& state) override {
    if (state.size() == sizeof s) std::memcpy(&s, state.data(), sizeof s);
    writes_.clear();
  }
  void rest() override {
    s.pc = kRest, s.psw &= ~(fID | fEP | fNP | 0xF0000u), s.halt = false, s.deep = 0;
  }
  bool resting() const override { return s.pc == kRest; }
  void still(bool on) override { still_ = on; }
  bool call(uint32_t function, const uint8_t* r, uint64_t, uint64_t most) override {
    s.r[6] = r[0] | r[4] << 8 | r[5] << 16 | top(r[3] & 7);
    s.r[7] = r[1] | r[6] << 8 | r[7] << 16 | top((r[3] >> 3) & 7);
    s.r[8] = r[2];
    s.r[31] = kRest;
    s.halt = false;
    s.deep = 0;
    s.pc = placeOf(function);
    const uint32_t sp = s.r[3];
    const uint64_t until = s.clock + most * 4;
    while (s.clock < until && !s.lost) {
      go(std::min(until, s.clock + 2000), tracing, true);
      if (s.pc == kRest) {
        s.r[3] = sp, s.deep = 0;
        return true;
      }
    }
    return false;
  }
  void poke(uint16_t address, uint8_t value) override { s.ram[address] = value; }
  uint8_t peek(uint16_t address) const override { return s.ram[address]; }
  int registers() const override { return 3; }
  void place(uint8_t* r, int in, int number) const override {
    // (An address in the cartridge.)
    const bool first = in == 8;
    r[first ? 0 : 1] = uint8_t(number), r[first ? 4 : 6] = uint8_t(number >> 8), r[first ? 5 : 7] = uint8_t(number >> 16);
    r[3] = first ? uint8_t((r[3] & ~7) | 7) : uint8_t((r[3] & 7) | 7 << 3);
  }
  // Addresses in the cartridge a function was handed, with the others in the lists they stand in.
  std::vector<int> listed(uint32_t where, int in) const {
    std::set<int> all;
    const auto seen = given_.find(where << 1 | uint32_t(in - 8));
    if (seen == given_.end()) return {};
    const auto& b = *rom_;
    auto word = [&](size_t i) { return uint32_t(b[i] | b[i + 1] << 8 | b[i + 2] << 16) | uint32_t(b[i + 3]) << 24; };
    auto here = [&](uint32_t v) { return ((v >> 24) == 7 || (v >> 24) == 0xFF) && (v & 0xFFFFFF & uint32_t(mask_)) < b.size() - 16; };
    for (const uint32_t a : seen->second) {
      all.insert(int(a));
      for (size_t i = 0; i + 4 <= b.size(); i += 4) {
        const uint32_t v = word(i);
        if (!here(v) || (v & uint32_t(mask_)) != a) continue;
        size_t from = i, to = i;
        while (from >= 4 && i - from < 512 && here(word(from - 4))) from -= 4;
        while (to + 8 <= b.size() && to - i < 512 && here(word(to + 4))) to += 4;
        if (to - from < 4) continue;
        for (size_t k = from; k <= to; k += 4) all.insert(int(word(k) & uint32_t(mask_)));
      }
    }
    return {all.begin(), all.end()};
  }
  std::vector<int> handed(uint32_t where, int in) const override {
    std::vector<int> all;
    if (in >= 8) return listed(where, in);
    if (in < 0) {
      // What was seen to be written there.
      const auto told = told_.find(uint16_t(where));
      return told == told_.end() ? all : std::vector<int>(told->second.begin(), told->second.end());
    }
    // "Put n in the register", a few steps before the call.
    if (in >= 3 || (where >> 16) >= 0xFFF) return all;
    const auto& b = *rom_;
    for (auto it = std::lower_bound(sites_.begin(), sites_.end(), std::make_pair(where, 0u)); it != sites_.end() && it->first == where; ++it) {
      for (uint32_t back = 2; back <= 24 && back <= it->second; back += 2) {
        const size_t i = it->second - back;
        const uint32_t w = uint32_t(b[i] | b[i + 1] << 8), op = w >> 10, to = (w >> 5) & 31;
        if (to != uint32_t(6 + in)) continue;
        if (op == 0x10) {
          all.push_back(int(int32_t((w & 31) << 27) >> 27) & 0xFF);
          break;
        }
        if (op == 0x28 && !(w & 31) && back >= 4) {
          const int v = b[i + 2] | b[i + 3] << 8;
          if (v < 256) all.push_back(v);
          break;
        }
      }
    }
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    return all;
  }
  uint32_t twin(uint32_t function) const override { return function; }
  std::vector<uint64_t> twins(uint32_t, uint64_t) override { return {}; }
  uint8_t cartridge(uint32_t where) const override { return where < rom_->size() ? (*rom_)[where] : 0; }
  bool lost() const override { return s.lost; }
  std::vector<ChipWrite>& writes() override { return writes_; }
  void run(uint64_t until, Watch* watch) override { go(until * 4, watch, false); }

  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    for (int i = 0; i < 0xC0; ++i) out.push_back({0, uint16_t(0x400 | i), s.vsu[i]});
    for (int c = 0; c < 6; ++c) for (int i = 1; i < 8; ++i) out.push_back({0, uint16_t(c * 8 + i), s.vsu[0x100 + c * 16 + i]});
    for (int c = 0; c < 6; ++c) out.push_back({0, uint16_t(c * 8), 0});  // (silent until a note begins)
    return out;
  }
  bool chip(const ChipWrite& w) const override { return w.where >= 0x400; }
  uint32_t note(const ChipWrite& w, uint8_t* r) const override {
    if (w.where < 0x500 || w.where >= 0x560) {
      if (w.where < 0x30) r[w.where] = w.value;
      else if (w.where == 0x560 && (w.value & 1)) for (int c = 0; c < 6; ++c) r[c * 8] = 0;
      return 0;
    }
    const int c = (w.where - 0x500) >> 4, reg = w.where & 15;
    if (reg >= 8) return 0;
    r[c * 8 + reg] = w.value;
    const int pitch = r[c * 8 + 2] | (r[c * 8 + 3] & 7) << 8, told = r[0x30 + 2 * c] | r[0x31 + 2 * c] << 8;
    const bool begins = reg == 0 && (w.value & 0x80);
    // (A pitch that slides or trembles is still the same note; its high part comes last.)
    const bool moves = reg == 3 && (r[c * 8] & 0x80) && c < 5 && std::abs((2048 - pitch) - (2048 - told)) * 24 > 2048 - told;
    if ((!begins && !moves) || !loud(r, c)) return 0;
    r[0x30 + 2 * c] = uint8_t(pitch), r[0x31 + 2 * c] = uint8_t(pitch >> 8);
    return uint32_t(c + 1) << 16 | uint32_t(c == 5 ? pitch >> 5 | (r[c * 8 + 5] & 0x70) << 2 : pitch);
  }
  double height(uint32_t note, bool& fine) const override {
    fine = true;
    const int c = int(note >> 16), pitch = int(note & 0x7FF);
    if (c < 1 || c > 5 || pitch > 2040) return -1;
    return 69 + 12 * std::log2(kClock / ((2048 - pitch) * 32) / 440);
  }
  bool detunes() const override { return true; }
  bool silent(const uint8_t* r) const override {
    for (int c = 0; c < 6; ++c) if ((r[c * 8] & 0x80) && loud(r, c)) return false;
    return true;
  }
  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const override {
    auto memory = [](const ChipWrite& w, std::vector<uint8_t>& out) {
      const int to = w.where >= 0x400 ? w.where - 0x400 : w.where < 0x30 ? 0x100 + (w.where >> 3) * 16 + (w.where & 7) : -1;
      if (to >= 0) out.push_back(0xC7), out.push_back(uint8_t(to >> 8)), out.push_back(uint8_t(to)), out.push_back(w.value);
      return true;
    };
    return vgmOf(standing, writes, from, until, loop, kClock, 0xC4, uint32_t(kClock), 0xC7, memory);
  }

private:
  static constexpr uint64_t kNever = ~uint64_t(0);
  std::shared_ptr<const std::vector<uint8_t>> rom_;
  size_t mask_ = 0;
  std::vector<std::pair<uint32_t, uint32_t>> sites_;  // what is called, from where
  std::vector<ChipWrite> writes_;
  std::map<uint16_t, std::set<int>> told_;             // what the game writes to a place in memory
  std::map<uint32_t, std::set<uint32_t>> given_;       // the places in the cartridge a function is handed, r6 and r7
  Core s;
  uint64_t wrote_[0x200] = {};
  bool still_ = false;

  static bool loud(const uint8_t* r, int c) { return r[c * 8 + 1] && ((r[c * 8 + 4] >> 4) || ((r[c * 8 + 5] & 1) && (r[c * 8 + 4] & 8))); }

  // An address's highest byte in three bits: nothing, a number below nothing, or one of the memories.
  static uint32_t top(int code) { return code == 1 ? 0xFF000000u : uint32_t(code) << 24; }
  static uint8_t code(uint32_t v) {
    const uint32_t t = v >> 24;
    return uint8_t(t == 0xFF ? 1 : t & 7);
  }
  void registersTo(uint8_t* r) const {
    const uint32_t a = s.r[6], b = s.r[7];
    r[0] = uint8_t(a), r[1] = uint8_t(b), r[2] = uint8_t(s.r[8]), r[3] = uint8_t(code(a) | code(b) << 3);
    r[4] = uint8_t(a >> 8), r[5] = uint8_t(a >> 16), r[6] = uint8_t(b >> 8), r[7] = uint8_t(b >> 16);
  }
  // A function's place in the cartridge, or in RAM (0xFFF and its place there).
  uint32_t functionAt(uint32_t pc) const {
    const uint32_t a = pc & 0x07FFFFFF;
    return a >= 0x07000000 ? a & uint32_t(mask_) : 0xFFFu << 16 | (a & 0xFFFF);
  }
  uint32_t placeOf(uint32_t function) const { return (function >> 16) >= 0xFFF ? 0x05000000 | (function & 0xFFFF) : 0x07000000 | function; }

  // --- Time ----------------------------------------------------------------------------------------------------------
  uint64_t next() const { return std::min({s.vipAt, s.timerAt, s.padAt}); }

  void press() {
    // Nobody is there at first; then somebody presses Start, then A, now and then (every game begins with a few screens
    // that wait for it: the warning, the eyes' distance).
    s.pad = 2;
    if (s.frame > 250) {
      const uint32_t t = (s.frame - 250) % 160;
      if (t < 8) s.pad |= 0x1000;                    // Start
      else if (t >= 80 && t < 88) s.pad |= 0x0004;   // A
    }
  }

  void vipEvent() {
    static const uint64_t at[] = {0, 60000, 120000, 160000, 200000, 260000, 360000, kFrame};
    const bool shows = s.dpctrl & 2;
    switch (s.vipStep) {
      case 0:
        ++s.frame, press();
        s.pending |= 0x10, s.dpstts |= 0x80;
        if (s.waited >= s.frmcyc) {
          s.waited = 0, s.pending |= 8;
          if (s.xpctrl & 2) s.shown ^= 1, s.xpstts = uint16_t((s.xpstts & ~0xC) | (s.shown ? 4 : 8));
        } else {
          ++s.waited;
        }
        break;
      case 1: if (shows) s.dpstts |= s.shown ? 0x10 : 4; break;
      case 2: if (s.xpstts & 0xC) s.xpstts &= uint16_t(~0xC), s.pending |= 0x4000; break;
      case 3: if (shows) s.dpstts &= uint16_t(~0x3C), s.pending |= 2; break;
      case 4: s.dpstts &= uint16_t(~0x80); break;
      case 5: if (shows) s.dpstts |= s.shown ? 0x20 : 8; break;
      default: if (shows) s.dpstts &= uint16_t(~0x3C), s.pending |= 4; break;
    }
    if (++s.vipStep == 7) s.vipStep = 0, s.frameAt += kFrame;
    s.vipAt = s.frameAt + at[s.vipStep];
  }
  uint64_t tick() const { return s.tcr & 0x10 ? 400 : 2000; }
  void events() {
    while (s.vipAt <= s.clock) vipEvent();
    while (s.timerAt <= s.clock) s.zero = s.asked = true, s.timerAt += std::max<uint64_t>(1, s.reload) * tick();
    if (s.padAt <= s.clock) s.padAt = kNever, s.scr &= uint8_t(~2);
    s.stirred = true;
  }
  int waiting() const { return s.pending & s.enabled ? 4 : s.asked && (s.tcr & 8) ? 1 : -1; }

  // --- Memory ----------------------------------------------------------------------------------------------------------
  uint16_t vipIn(uint32_t a) {
    switch (a & 0x7E) {
      case 0x00: return s.pending;
      case 0x02: return s.enabled;
      case 0x20: return uint16_t((s.dpctrl & 0x702) | s.dpstts | 0x40);
      case 0x22: return s.dpctrl;
      case 0x2E: return s.frmcyc;
      case 0x40: return uint16_t((s.xpctrl & 2) | s.xpstts);
      case 0x42: return s.xpctrl;
      case 0x44: return 2;
      default: return s.vip[(a & 0x7E) >> 1];
    }
  }
  void vipOut(uint32_t a, uint16_t v) {
    s.vip[(a & 0x7E) >> 1] = v;
    switch (a & 0x7E) {
      case 0x02: s.enabled = v; break;
      case 0x04: s.pending &= uint16_t(~v); break;
      case 0x22:
        s.dpctrl = v & 0x703;
        if (v & 1) s.pending &= uint16_t(~0x801F), s.enabled &= uint16_t(~0x801F);
        break;
      case 0x2E: s.frmcyc = v & 15; break;
      case 0x42:
        s.xpctrl = v & 0x1F02;
        if (v & 1) s.xpstts = 0, s.pending &= uint16_t(~0xE000), s.enabled &= uint16_t(~0xE000);
        break;
      default: break;
    }
  }
  static uint32_t videoAt(uint32_t a) {
    a &= 0x7FFFF;
    if (a >= 0x78000) return ((a >> 13) & 3) << 15 | 0x6000 | (a & 0x1FFF);  // (the characters, all in one row)
    return a & 0x3FFFF;
  }
  uint16_t read16(uint32_t a) {
    a &= 0x07FFFFFE;
    switch (a >> 24) {
      case 7: {
        const size_t at = a & mask_;
        return at + 1 < rom_->size() ? uint16_t((*rom_)[at] | (*rom_)[at + 1] << 8) : 0;
      }
      case 5: return uint16_t(s.ram[a & 0xFFFF] | s.ram[(a & 0xFFFF) + 1] << 8);
      case 6: return s.sram[(a >> 1) & 0x3FFF];
      case 0: {
        const uint32_t v = a & 0x7FFFF;
        if (v >= 0x5F800 && v < 0x60000) return vipIn(v);
        const uint32_t at = videoAt(v);
        return uint16_t(s.video[at] | s.video[at + 1] << 8);
      }
      case 2: return portIn(a);
      default: ++wild; return 0;
    }
  }
  uint8_t read8(uint32_t a) {
    if ((a & 0x07000000) == 0x05000000) return s.ram[a & 0xFFFF];
    const uint16_t v = read16(a);
    return uint8_t(a & 1 ? v >> 8 : v);
  }
  uint8_t portIn(uint32_t a) {
    switch (a & 0x3C) {
      case 0x10: return uint8_t(s.pad);
      case 0x14: return uint8_t(s.pad >> 8);
      case 0x18: case 0x1C: {
        s.stirred = true;
        const uint64_t left = s.timerAt == kNever ? s.count : (s.timerAt - std::min(s.timerAt, s.clock)) / tick();
        return uint8_t(a & 4 ? left >> 8 : left);
      }
      case 0x20: return uint8_t(0xE4 | (s.tcr & 0x19) | (s.zero ? 2 : 0));
      case 0x24: return 0xFC;
      case 0x28: return uint8_t(0x4C | s.scr);
      default: return 0;
    }
  }
  void portOut(uint32_t a, uint8_t v) {
    switch (a & 0x3C) {
      case 0x18: case 0x1C:
        s.reload = a & 4 ? uint16_t((s.reload & 0xFF) | v << 8) : uint16_t((s.reload & 0xFF00) | v);
        s.count = s.reload;
        if (s.timerAt != kNever) s.timerAt = s.clock + std::max<uint64_t>(1, s.reload) * tick();
        break;
      case 0x20: {
        const bool ran = s.tcr & 1;
        s.tcr = v & 0x19;
        if (v & 4) s.zero = s.asked = false;
        if (!(v & 8)) s.asked = false;  // (switched off and on again: most games answer it like that)
        if (!(v & 1)) s.timerAt = kNever;
        else if (!ran || s.timerAt == kNever) s.timerAt = s.clock + std::max<uint64_t>(1, s.count) * tick();
        break;
      }
      case 0x28:
        s.scr = uint8_t((v & 0xB1) | (s.scr & 2));
        if ((v & 4) && !(v & 1)) s.scr |= 2, s.padAt = s.clock + 10240;
        break;
      default: break;
    }
  }
  void sound(uint32_t a, uint8_t v, Watch* w) {
    const uint32_t at = (a & 0x7FF) >> 2;
    // (The chip takes no new waves while a voice sounds.)
    s.vsu[at] = v;
    // (Speech, sample by sample: the same register thousands of times a second. That is no music.)
    if (w && s.clock - wrote_[at] > 4000) w->now = s.clock >> 2, w->sound();
    wrote_[at] = s.clock;
    writes_.push_back({s.clock >> 2, uint16_t(0x400 | at), v});
  }
  // size: 1, 2 or 4 bytes; address and size agree already.
  uint32_t load(uint32_t a, int size, Watch* w) {
    a &= 0x07FFFFFF;
    const uint32_t area = a >> 24;
    if (w) {
      if (area == 5) for (int i = 0; i < size; ++i) w->read(uint16_t(a + uint32_t(i)));
      else if (area == 7) w->cartridge(a & uint32_t(mask_));
    }
    if (size == 1) return read8(a);
    if (size == 2) return read16(a);
    return read16(a) | uint32_t(read16(a + 2)) << 16;
  }
  void store(uint32_t a, uint32_t v, int size, Watch* w) {
    a &= 0x07FFFFFF;
    s.stirred = true;
    switch (a >> 24) {
      case 5:
        if (w) w->now = s.clock >> 2;
        for (int i = 0; i < size; ++i) {
          const uint16_t at = uint16_t(a + uint32_t(i));
          if (w) {
            w->write(at, uint8_t(v >> (i * 8)));
            if (w->look == Watch::Look::Callers && !w->inside && s.ram[at] != uint8_t(v >> (i * 8))) {
              auto& told = told_[at];
              if (told.size() <= 24) told.insert(uint8_t(v >> (i * 8)));
            }
          }
          s.ram[at] = uint8_t(v >> (i * 8));
        }
        return;
      case 1: return sound(a, uint8_t(v), w);
      case 2: return portOut(a, uint8_t(v));
      case 6: s.sram[(a >> 1) & 0x3FFF] = uint8_t(v); return;
      case 0: {
        const uint32_t at = a & 0x7FFFF;
        if (at >= 0x5F800 && at < 0x60000) {
          for (int i = 0; i < size; i += 2) vipOut(at + uint32_t(i), uint16_t(size == 1 && (at & 1) ? v << 8 : v >> (i * 8)));
          return;
        }
        for (int i = 0; i < size; ++i) s.video[videoAt(at + uint32_t(i))] = uint8_t(v >> (i * 8));
        return;
      }
      default: return;
    }
  }

  // --- The processor ---------------------------------------------------------------------------------------------------
  uint32_t depth() const { return uint32_t(0x10000 - s.deep * 4); }
  void entered(uint32_t back, bool interrupt, Watch* w) {
    if (s.deep >= kDeep) std::memmove(s.calls, s.calls + kDeep / 2, sizeof(Call) * (kDeep / 2)), s.deep = kDeep / 2;
    s.calls[s.deep++] = {back, interrupt};
    if (!w) return;
    uint8_t r[kRegisters];
    registersTo(r);
    if (w->look == Watch::Look::Callers && !interrupt) {
      for (int i = 0; i < 2; ++i) {
        const uint32_t v = s.r[6 + i], t = v >> 24;
        if (t != 7 && t != 0xFF) continue;
        auto& given = given_[functionAt(s.pc) << 1 | uint32_t(i)];
        if (given.size() < 12) given.insert(v & uint32_t(mask_));
      }
    }
    w->now = s.clock >> 2;
    w->enter(functionAt(s.pc), depth(), interrupt, r, 0);
  }
  void jumped(Watch* w) {
    if (!w) return;
    uint8_t r[kRegisters];
    registersTo(r);
    w->now = s.clock >> 2;
    w->jump(functionAt(s.pc), depth(), r, 0);
  }
  // Back to one of those that called: what was called since is over too. False: it was no way back.
  bool returned(uint32_t to, bool fromInterrupt, Watch* w) {
    for (int i = s.deep; i-- > 0;) {
      if (fromInterrupt ? !s.calls[i].interrupt : s.calls[i].back != to || s.calls[i].interrupt) {
        if (!fromInterrupt && s.calls[i].interrupt) return false;
        continue;
      }
      s.deep = i;
      if (w) w->left(depth());
      return true;
    }
    return false;
  }
  bool test(uint32_t cond) const {
    const bool z = s.psw & fZ, n = s.psw & fS, v = s.psw & fV, c = s.psw & fC;
    bool is = false;
    switch (cond & 7) {
      case 0: is = v; break;
      case 1: is = c; break;
      case 2: is = z; break;
      case 3: is = c || z; break;
      case 4: is = n; break;
      case 5: is = true; break;
      case 6: is = n != v; break;
      default: is = n != v || z; break;
    }
    return is != bool(cond & 8);
  }
  void flags(uint32_t v, bool carry, bool over) { s.psw = (s.psw & ~15u) | (v ? 0 : fZ) | (v >> 31 ? fS : 0) | (over ? fV : 0) | (carry ? fC : 0); }
  void logic(uint32_t v) { s.psw = (s.psw & ~7u) | (v ? 0 : fZ) | (v >> 31 ? fS : 0); }
  uint32_t plus(uint32_t a, uint32_t b) {
    const uint32_t v = a + b;
    flags(v, v < a, (~(a ^ b) & (a ^ v)) >> 31);
    return v;
  }
  uint32_t minus(uint32_t a, uint32_t b) {
    const uint32_t v = a - b;
    flags(v, a < b, ((a ^ b) & (a ^ v)) >> 31);
    return v;
  }
  uint32_t shift(uint32_t v, uint32_t by, int way) {
    by &= 31;
    bool carry = false;
    if (by) {
      if (way == 0) carry = (v >> (32 - by)) & 1, v <<= by;
      else carry = (v >> (by - 1)) & 1, v = way == 1 ? v >> by : uint32_t(int32_t(v) >> by);
    }
    flags(v, carry, false);
    return v;
  }
  static float real(uint32_t v) {
    float f;
    std::memcpy(&f, &v, 4);
    return f;
  }
  uint32_t realFlags(float f, uint32_t v) {
    s.psw = (s.psw & ~15u) | (f == 0 ? fZ : 0) | (f < 0 ? fS | fC : 0);
    return v;
  }
  uint32_t bits(float f) {
    uint32_t v;
    if (!std::isfinite(f)) f = 0;
    std::memcpy(&v, &f, 4);
    return realFlags(f, v);
  }
  void trap(uint32_t vector, uint32_t code, uint32_t back, Watch* w) {
    s.eipc = back, s.eipsw = s.psw, s.ecr = code;
    s.psw = (s.psw | fEP | fID) & ~fAE;
    s.pc = vector;
    s.halt = false;
    entered(back, true, w);
  }
  void strings(uint32_t sub, Watch* w) {
    uint32_t &toBit = s.r[26], &fromBit = s.r[27], &length = s.r[28], &to = s.r[29], &from = s.r[30];
    if (sub < 4) {
      // Looks for the first 0 or 1; r29 counts what was passed over.
      const bool one = sub & 2, down = sub & 1;
      fromBit &= 31, from &= ~3u;
      s.psw |= fZ;
      while (length) {
        const bool is = (load(from, 4, w) >> fromBit) & 1;
        if (is == one) {
          s.psw &= ~fZ;
          break;
        }
        --length, ++to;
        if (down) { if (!fromBit--) fromBit = 31, from -= 4; }
        else if (++fromBit == 32) fromBit = 0, from += 4;
      }
      s.clock += 30;
      return;
    }
    toBit &= 31, fromBit &= 31, to &= ~3u, from &= ~3u;
    while (length) {
      const uint32_t n = std::min({length, 32 - toBit, 32 - fromBit}), mask = n == 32 ? ~0u : (1u << n) - 1;
      const uint32_t x = (load(from, 4, w) >> fromBit) & mask, was = load(to, 4, w), y = (was >> toBit) & mask;
      uint32_t v = 0;
      switch (sub & 7) {
        case 0: v = y | x; break;
        case 1: v = y & x; break;
        case 2: v = y ^ x; break;
        case 3: v = x; break;
        case 4: v = y | ~x; break;
        case 5: v = y & ~x; break;
        case 6: v = y ^ ~x; break;
        default: v = ~x; break;
      }
      store(to, (was & ~(mask << toBit)) | (v & mask) << toBit, 4, w);
      length -= n, toBit += n, fromBit += n, s.clock += 6;
      if (toBit == 32) toBit = 0, to += 4;
      if (fromBit == 32) fromBit = 0, from += 4;
    }
  }

  // Runs until then; `called`: also ends where a function called by hand comes back to its rest.
  void go(uint64_t until, Watch* w, bool called) {
    auto fetch = [&](uint32_t a) -> uint32_t { return read16(a); };
    while (s.clock < until && !s.lost) {
      if (s.clock >= next()) events();
      if (!still_ && !(s.psw & (fNP | fEP | fID))) {
        const int level = waiting();
        if (level >= 0 && uint32_t(level) >= ((s.psw >> 16) & 15)) {
          const uint32_t back = s.pc;
          trap(0xFFFFFE00 + uint32_t(level) * 16, 0xFE00 + uint32_t(level) * 16, back, w);
          s.psw = (s.psw & ~0xF0000u) | uint32_t(level + 1) << 16;
          s.clock += 10;
        }
      }
      if (s.pc == kRest || s.halt) {
        if (called && s.pc == kRest) return;
        s.clock = std::max(s.clock + 1, std::min(until, next()));
        continue;
      }
      const uint32_t at = s.pc, area = (at >> 24) & 7;
      if (area != 7 && area != 5) { s.lost = true; break; }
      const uint32_t op = fetch(at), what = op >> 10;
      const uint32_t a = op & 31, b = (op >> 5) & 31;
      uint32_t* const r = s.r;
      s.pc = at + 2;
      int cost = 1;
      switch (what) {
        case 0x00: r[b] = r[a]; break;
        case 0x01: r[b] = plus(r[b], r[a]); break;
        case 0x02: r[b] = minus(r[b], r[a]); break;
        case 0x03: minus(r[b], r[a]); break;
        case 0x04: r[b] = shift(r[b], r[a], 0); break;
        case 0x05: r[b] = shift(r[b], r[a], 1); break;
        case 0x07: r[b] = shift(r[b], r[a], 2); break;
        case 0x06: {
          const uint32_t to = r[a] & ~1u;
          cost = 3;
          s.pc = to;
          if (to == kRest) break;
          if (a == 31) {
            if (!returned(to, false, w)) jumped(w);
          } else if ((r[31] & ~1u) == at + 2) {
            entered(at + 2, false, w);
          } else {
            jumped(w);
          }
          break;
        }
        case 0x08: {
          const int64_t v = int64_t(int32_t(r[b])) * int32_t(r[a]);
          r[30] = uint32_t(uint64_t(v) >> 32), r[b] = uint32_t(v);
          s.psw = (s.psw & ~7u) | (r[b] ? 0 : fZ) | (r[b] >> 31 ? fS : 0) | (v != int32_t(v) ? fV : 0);
          cost = 13;
          break;
        }
        case 0x0A: {
          const uint64_t v = uint64_t(r[b]) * r[a];
          r[30] = uint32_t(v >> 32), r[b] = uint32_t(v);
          s.psw = (s.psw & ~7u) | (r[b] ? 0 : fZ) | (r[b] >> 31 ? fS : 0) | (v >> 32 ? fV : 0);
          cost = 13;
          break;
        }
        case 0x09: case 0x0B: {
          cost = 37;
          if (!r[a]) {
            trap(0xFFFFFF80, 0xFF80, at, w);
            break;
          }
          if (what == 0x09 && r[b] == 0x80000000 && r[a] == ~0u) {
            r[30] = 0, s.psw = (s.psw & ~7u) | fV | fS;
            break;
          }
          const uint32_t q = what == 0x09 ? uint32_t(int32_t(r[b]) / int32_t(r[a])) : r[b] / r[a];
          r[30] = what == 0x09 ? uint32_t(int32_t(r[b]) % int32_t(r[a])) : r[b] % r[a];
          logic(r[b] = q);
          break;
        }
        case 0x0C: logic(r[b] |= r[a]); break;
        case 0x0D: logic(r[b] &= r[a]); break;
        case 0x0E: logic(r[b] ^= r[a]); break;
        case 0x0F: logic(r[b] = ~r[a]); break;
        case 0x10: r[b] = uint32_t(int32_t(a << 27) >> 27); break;
        case 0x11: r[b] = plus(r[b], uint32_t(int32_t(a << 27) >> 27)); break;
        case 0x12: r[b] = test(a & 15); break;
        case 0x13: minus(r[b], uint32_t(int32_t(a << 27) >> 27)); break;
        case 0x14: r[b] = shift(r[b], a, 0); break;
        case 0x15: r[b] = shift(r[b], a, 1); break;
        case 0x17: r[b] = shift(r[b], a, 2); break;
        case 0x16: s.psw &= ~fID, cost = 12; break;
        case 0x1E: s.psw |= fID, cost = 12; break;
        case 0x18: trap(a < 16 ? 0xFFFFFFA0 : 0xFFFFFFB0, 0xFFA0 + a, at + 2, w), cost = 15; break;
        case 0x19: {
          const bool hard = s.psw & fNP;
          s.pc = hard ? s.fepc : s.eipc, s.psw = hard ? s.fepsw : s.eipsw;
          returned(s.pc, true, w);
          cost = 10;
          break;
        }
        case 0x1A: s.halt = true; break;
        case 0x1C:
          switch (a) {
            case 0: s.eipc = r[b]; break;
            case 1: s.eipsw = r[b]; break;
            case 2: s.fepc = r[b]; break;
            case 3: s.fepsw = r[b]; break;
            case 5: s.psw = r[b] & 0xFF3FF; break;
            case 24: s.chcw = r[b] & 2; break;
            case 25: s.adtre = r[b]; break;
            default: break;
          }
          cost = 8;
          break;
        case 0x1D:
          switch (a) {
            case 0: r[b] = s.eipc; break;
            case 1: r[b] = s.eipsw; break;
            case 2: r[b] = s.fepc; break;
            case 3: r[b] = s.fepsw; break;
            case 4: r[b] = s.ecr; break;
            case 5: r[b] = s.psw; break;
            case 6: r[b] = 0x5346; break;
            case 7: r[b] = 0xE0; break;
            case 24: r[b] = s.chcw; break;
            case 25: r[b] = s.adtre; break;
            default: r[b] = 0; break;
          }
          cost = 8;
          break;
        case 0x1F: strings(a, w); break;
        case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27: {
          if (!test((op >> 9) & 15)) break;
          const int32_t by = int32_t((op & 0x1FE) << 23) >> 23;
          s.pc = at + uint32_t(by), cost = 3;
          if (by > 0 || by < -40) break;
          // A turn in which nothing changed: it waits for something, so go to where something happens.
          if (s.loopAt == s.pc && !s.stirred && !std::memcmp(s.loopRegisters, s.r, sizeof s.r)) {
            s.clock = std::max(s.clock, std::min(until, next()));
          } else {
            s.loopAt = s.pc, s.stirred = false;
            std::memcpy(s.loopRegisters, s.r, sizeof s.r);
          }
          break;
        }
        case 0x28: r[b] = r[a] + uint32_t(int32_t(int16_t(fetch(at + 2)))), s.pc = at + 4; break;
        case 0x29: r[b] = plus(r[a], uint32_t(int32_t(int16_t(fetch(at + 2))))), s.pc = at + 4; break;
        case 0x2A: case 0x2B: {
          const uint32_t to = (at + uint32_t(int32_t(((op & 0x3FF) << 16 | fetch(at + 2)) << 6) >> 6)) & ~1u;
          cost = 3;
          if (what == 0x2A) {
            s.pc = to;
            // (A long jump inside a function, mostly; to where others call, a call in the last place.)
            const uint32_t f = functionAt(to);
            const auto it = std::lower_bound(sites_.begin(), sites_.end(), std::make_pair(f, 0u));
            if (w && ((it != sites_.end() && it->first == f) || at >= 0xFFFFFE00)) jumped(w);
            break;
          }
          r[31] = at + 4, s.pc = to;
          if (to != at + 4) entered(at + 4, false, w);  // (else it only wants to know where it is)
          break;
        }
        case 0x2C: logic(r[b] = r[a] | fetch(at + 2)), s.pc = at + 4; break;
        case 0x2D: logic(r[b] = r[a] & fetch(at + 2)), s.pc = at + 4; break;
        case 0x2E: logic(r[b] = r[a] ^ fetch(at + 2)), s.pc = at + 4; break;
        case 0x2F: r[b] = r[a] + (fetch(at + 2) << 16), s.pc = at + 4; break;
        case 0x30: case 0x31: case 0x33: case 0x38: case 0x39: case 0x3B: {
          const int size = (what & 3) == 0 ? 1 : (what & 3) == 1 ? 2 : 4;
          const uint32_t from = (r[a] + uint32_t(int32_t(int16_t(fetch(at + 2))))) & ~uint32_t(size - 1);
          uint32_t v = load(from, size, w);
          if (what < 0x38) v = size == 1 ? uint32_t(int32_t(int8_t(v))) : size == 2 ? uint32_t(int32_t(int16_t(v))) : v;
          r[b] = v, s.pc = at + 4, cost = 4;
          break;
        }
        case 0x34: case 0x35: case 0x37: case 0x3C: case 0x3D: case 0x3F: {
          const int size = (what & 3) == 0 ? 1 : (what & 3) == 1 ? 2 : 4;
          store((r[a] + uint32_t(int32_t(int16_t(fetch(at + 2))))) & ~uint32_t(size - 1), r[b], size, w);
          s.pc = at + 4, cost = 3;
          break;
        }
        case 0x3A: {
          const uint32_t from = (r[a] + uint32_t(int32_t(int16_t(fetch(at + 2))))) & ~3u, v = load(from, 4, w);
          minus(r[b], v);
          store(from, r[b] == v ? r[30] : v, 4, w);
          r[b] = v, s.pc = at + 4, cost = 22;
          break;
        }
        case 0x3E: {
          const uint32_t sub = fetch(at + 2) >> 10;
          s.pc = at + 4, cost = 12;
          const float x = real(r[b]), y = real(r[a]);
          switch (sub) {
            case 0x00: realFlags(x - y, 0); break;
            case 0x02: r[b] = bits(float(int32_t(r[a]))); break;
            case 0x03: logic(r[b] = uint32_t(int32_t(std::lrint(std::clamp(double(y), -2147483648.0, 2147483647.0))))); break;
            case 0x0B: logic(r[b] = uint32_t(int32_t(std::clamp(double(y), -2147483648.0, 2147483647.0)))); break;
            case 0x04: r[b] = bits(x + y); break;
            case 0x05: r[b] = bits(x - y); break;
            case 0x06: r[b] = bits(x * y); break;
            case 0x07: r[b] = bits(y == 0 ? 0 : x / y), cost = 44; break;
            case 0x08: r[b] = (r[b] & 0xFFFF0000) | ((r[b] >> 8) & 0xFF) | (r[b] & 0xFF) << 8; break;
            case 0x09: r[b] = r[b] >> 16 | r[b] << 16; break;
            case 0x0A: {
              uint32_t v = 0;
              for (int i = 0; i < 32; ++i) v |= ((r[a] >> i) & 1) << (31 - i);
              r[b] = v;
              break;
            }
            case 0x0C: r[b] = uint32_t((int32_t(r[a] << 15) >> 15) * int32_t(r[b])); break;
            default: s.lost = true; break;
          }
          break;
        }
        default: s.lost = true; break;
      }
      r[0] = 0;
      s.clock += uint64_t(cost);
    }
  }
};

} // namespace

std::unique_ptr<ChipMachine> virtualBoy(std::shared_ptr<const std::vector<uint8_t>> rom) {
  if (!rom || rom->size() < 0x10000 || rom->size() > (16 << 20)) return nullptr;
  return std::make_unique<VirtualBoy>(std::move(rom));
}

} // namespace gamemusic
