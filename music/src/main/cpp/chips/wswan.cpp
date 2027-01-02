// A Bandai WonderSwan (and WonderSwan Color) without picture and sound, for watching what a game does with its sound chip
// (watch.h). The NEC V30MZ runs the game (an 80186 by its instructions); of the picture its lines and their interrupts are
// kept; the four voices play waves of 32 steps out of the console's own memory, the second can be a sampled voice, the
// fourth noise.
//
// Time is counted in the processor's clock, 3,072,000 a second; one line of the picture is 256 of them, 159 lines a picture.
//
// Writes to the chip are told by their port (0x80 to 0x9F); the 64 bytes of the waves as 0x400 + their place, wherever the
// game has put them (port 0x8F): the song's file always has them at 0.
//
// A function is told by its place in the cartridge, or by 0xFFF0000 + its place in RAM. Where the processor sees it, and
// how it goes back (near, far, out of an interrupt) is in the "mapper": its segment, kind, the three banks, the data segment.
//
// The search's eight registers: AL, BL, CL, DL, the first byte handed over on the stack, DH, AH, CH.
#include "watch.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

namespace gamemusic {

namespace {

constexpr double kClock = 3072000.0;
constexpr int kLines = 159, kLine = 256, kDeep = 128;
constexpr uint16_t kRest = 0xFFF0;  // (the place a function called by hand goes back to)

enum : uint16_t { fC = 1, fP = 4, fA = 0x10, fZ = 0x40, fS = 0x80, fT = 0x100, fI = 0x200, fD = 0x400, fV = 0x800 };
enum { AX, CX, DX, BX, SP, BP, SI, DI };
enum { ES, CS, SS, DS };
enum Kind : uint8_t { Near, Far, Interrupt };

struct Call { uint32_t sp; uint8_t kind; };

struct Core {
  uint16_t r[8], seg[4], ip, flags;
  uint16_t restCs;
  uint64_t clock, lineAt, voiceAt;
  uint32_t frame;
  uint16_t hcount, vcount;
  uint8_t line, status, enabled, pad;
  bool halt, lost, stirred, held;
  uint8_t before;      // the bank the next bytes of the program were read from ahead of time
  uint32_t ahead;      // where they stand
  uint32_t idle;                      // how long it has been running through nothing
  uint32_t loopAt;
  uint16_t loopRegisters[12];
  uint32_t voiceFrom, voiceLeft;
  int deep;
  Call calls[kDeep];
  uint16_t eeprom[64];
  uint8_t io[256];
  uint8_t ram[0x10000], sram[0x10000];
};

class WonderSwan final : public ChipMachine {
public:
  explicit WonderSwan(std::shared_ptr<const std::vector<uint8_t>> rom) : rom_(std::move(rom)) {
    mask_ = 1;
    while (mask_ < rom_->size()) mask_ <<= 1;
    gap_ = mask_ - rom_->size(), --mask_;
    // Who calls whom, for what a function is handed (handed()).
    const auto& b = *rom_;
    for (size_t i = 0; i + 5 <= b.size(); ++i) {
      if (b[i] == 0xE8) {
        const int64_t to = int64_t(i) + 3 + int16_t(b[i + 1] | b[i + 2] << 8);
        if (to >= 0 && to < int64_t(b.size())) sites_.push_back({uint32_t(to), uint32_t(i)});
      } else if (b[i] == 0x9A) {
        const uint32_t a = (uint32_t(b[i + 3] | b[i + 4] << 8) * 16 + uint32_t(b[i + 1] | b[i + 2] << 8)) & 0xFFFFF;
        if (a >= 0x40000) if (const size_t at = (0xF00000u | a) & mask_; at >= gap_) sites_.push_back({uint32_t(at - gap_), uint32_t(i)});
      }
    }
    std::sort(sites_.begin(), sites_.end());
    power();
  }

  void power() override {
    std::memset(&s, 0, sizeof s);
    s.seg[CS] = 0xFFFF, s.r[SP] = 0x2000, s.flags = 0xF002;
    s.lineAt = kLine, s.voiceAt = kNever;
    s.io[0x60] = 0x0A, s.io[0xA0] = 0x87, s.io[0x91] = 0x80;
    for (const int p : {0xC0, 0xC1, 0xC2, 0xC3}) s.io[p] = 0xFF;
    std::memset(s.eeprom, 0xFF, sizeof s.eeprom);
    s.loopAt = 1;
    writes_.clear();
  }
  uint64_t clock() const override { return s.clock; }
  double clocksASecond() const override { return kClock; }
  double clocksAFrame() const override { return double(kLines * kLine); }
  void keep(std::vector<uint8_t>& state) const override {
    state.resize(sizeof s);
    std::memcpy(state.data(), &s, sizeof s);
  }
  void back(const std::vector<uint8_t>& state) override {
    if (state.size() == sizeof s) std::memcpy(&s, state.data(), sizeof s);
    writes_.clear();
  }
  void rest() override { s.seg[CS] = s.restCs = 0, s.ip = kRest, s.flags = uint16_t((s.flags | fI) & ~(fD | fT)), s.halt = false, s.deep = 0; }
  bool resting() const override { return s.ip == kRest && s.seg[CS] == s.restCs; }
  void still(bool on) override { still_ = on; }
  void sit(int hands, int) override { hands_ = hands; }
  int hands() const override { return hands_; }
  bool call(uint32_t function, const uint8_t* r, uint64_t mapper, uint64_t most) override {
    const uint16_t sp = s.r[SP], cs = s.seg[CS];
    s.r[AX] = uint16_t(r[0] | r[6] << 8), s.r[BX] = r[1], s.r[CX] = uint16_t(r[2] | r[7] << 8), s.r[DX] = uint16_t(r[3] | r[5] << 8);
    s.seg[DS] = uint16_t(mapper >> 38);
    const uint8_t kind = uint8_t(mapper >> 16 & 3);
    s.io[0xC2] = uint8_t(mapper >> 18), s.io[0xC3] = uint8_t(mapper >> 26), s.io[0xC0] = uint8_t(0xF0 | (mapper >> 34 & 15));
    push(r[4]);
    if (kind == Interrupt) push(s.flags);
    // (The last 64 KB of its place are the same for the processor: that leaves one offset in this segment.)
    s.seg[CS] = uint16_t(mapper), s.ip = uint16_t((function >> 28 ? function : function + uint32_t(gap_)) - s.seg[CS] * 16);
    if (functionAt() != function) return s.ip = kRest, s.seg[CS] = s.restCs = cs, s.r[SP] = sp, false;
    s.restCs = kind == Near ? s.seg[CS] : 0;
    if (kind != Near) push(0);
    push(kRest);
    s.halt = false, s.deep = 0;
    s.flags = uint16_t(s.flags & ~(fD | fT));
    const uint64_t until = s.clock + most;
    while (s.clock < until && !s.lost) {
      go(std::min(until, s.clock + 2000), tracing, true);
      if (resting()) {
        s.r[SP] = sp, s.deep = 0;
        return true;
      }
    }
    return false;
  }
  void poke(uint16_t address, uint8_t value) override { put(address, value); }
  uint8_t peek(uint16_t address) const override { return s.ram[address]; }
  int registers() const override { return 6; }
  bool farPlaces() const override { return true; }
  std::vector<int> handed(uint32_t where, int in) const override {
    std::vector<int> all;
    if (in < 0) {
      // What was seen to be written there.
      const auto told = told_.find(uint16_t(where));
      return told == told_.end() ? all : std::vector<int>(told->second.begin(), told->second.end());
    }
    // "Put n in the register", a few steps before the call.
    if (in >= 6) return all;
    static const uint8_t low[] = {0xB0, 0xB3, 0xB1, 0xB2, 0, 0xB6}, wide[] = {0xB8, 0xBB, 0xB9, 0xBA};
    const auto& b = *rom_;
    std::vector<uint32_t> from;
    for (auto it = std::lower_bound(sites_.begin(), sites_.end(), std::make_pair(where, 0u)); it != sites_.end() && it->first == where; ++it) from.push_back(it->second);
    // (Reached by a software interrupt: "INT n", wherever it stands behind such a number.)
    if (const auto vector = soft_.find(where); vector != soft_.end()) for (size_t i = 0; i + 2 < b.size(); ++i) if (b[i] == 0xCD && b[i + 1] == vector->second) from.push_back(uint32_t(i));
    for (const uint32_t site : from) {
      for (uint32_t back = 2; back <= 14 && back <= site; ++back) {
        const size_t i = site - back;
        if (in != 4 && b[i] == low[in]) {
          all.push_back(b[i + 1]);
          break;
        }
        if (in < 4 && back >= 3 && b[i] == wide[in] && !b[i + 2]) {
          all.push_back(b[i + 1]);
          break;
        }
        if (in == 4 && (b[i] == 0x6A || (back >= 3 && b[i] == 0x68 && !b[i + 2]) || (back >= 4 && b[i] == 0xB8 && !b[i + 2] && b[i + 3] == 0x50))) {
          all.push_back(b[i + 1]);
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
  void run(uint64_t until, Watch* watch) override { go(until, watch, false); }

  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    out.push_back({0, 0x8F, 0});
    for (int i = 0; i < 64; ++i) out.push_back({0, uint16_t(0x400 | i), s.ram[wavesAt() + i]});
    for (int p = 0x80; p < 0x95; ++p) if (p != 0x8F && (p < 0x88 || p > 0x8B) && p != 0x92 && p != 0x93) out.push_back({0, uint16_t(p), s.io[p]});
    for (int p = 0x88; p < 0x8C; ++p) out.push_back({0, uint16_t(p), uint8_t(p == 0x89 && (s.io[0x90] & 0x20) ? 0x80 : 0)});  // (silent until a note begins)
    for (int p = 0x88; p < 0x8C; ++p) if (p != 0x89 || !(s.io[0x90] & 0x20)) out.push_back({0, uint16_t(kStood | p), s.io[p]});
    return out;
  }
  bool chip(const ChipWrite& w) const override { return w.where >= 0x80; }
  uint32_t note(const ChipWrite& w, uint8_t* r) const override {
    // Of each voice: pitch (2), volume, what was told last (pitch, volume), and what was written since it was looked at.
    if (w.where < 0x80 || w.where > 0x90) return 0;
    const int p = w.where - 0x80;
    const int here = p < 8 ? p >> 1 : p < 12 ? p - 8 : -1, which = p < 8 ? p & 1 : 2;
    uint32_t told = 0;
    if (here >= 0) {
      uint8_t* const v = r + here * 8;
      if (v[5] >> which & 1) told = look(here, r);
      v[which] = w.value, v[5] |= uint8_t(1 << which);
    } else if (p == 0x10) {
      for (int c = 0; c < 4; ++c) if (((r[0x20] ^ w.value) >> c & 1) || (c == 3 && ((r[0x20] ^ w.value) & 0x80))) r[c * 8 + 5] |= 8;
      r[0x20] = w.value;
      return 0;
    }
    for (int c = 0; c < 4 && !told; ++c) if (c != here && r[c * 8 + 5]) told = look(c, r);
    return told;
  }
  double height(uint32_t note, bool& fine) const override {
    fine = false;
    return (note & 0xFF) >= 200 ? -1 : double(note & 0xFF);
  }
  bool silent(const uint8_t* r) const override {
    for (int c = 0; c < 4; ++c) if (r[c * 8 + 2] && (r[0x20] >> c & 1) && !(c == 1 && (r[0x20] & 0x20))) return false;
    return true;
  }
  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& before, const std::vector<ChipWrite>& played, uint64_t from, uint64_t until, uint64_t loop) const override {
    std::vector<ChipWrite> standing;
    const std::vector<ChipWrite> writes = asLoudAsItStood(before, played, from, clocksASecond(), standing,
        [](int where) { return where >= 0x80 && where < 0x88 ? (where - 0x80) >> 1 : -1; }, [](int where) { return where >= 0x88 && where < 0x8C ? where - 0x88 : -1; });
    auto memory = [](const ChipWrite& w, std::vector<uint8_t>& out) {
      if (w.where >= 0x400) out.insert(out.end(), {0xC6, 0, uint8_t(w.where & 63), w.value});
      else if (w.where >= 0x80) out.insert(out.end(), {0xBC, uint8_t(w.where & 0x7F), w.where == 0x8F ? uint8_t(0) : w.value});
      return true;
    };
    return vgmOf(standing, writes, from, until, loop, kClock, 0xC0, uint32_t(kClock), 0xBC, memory);
  }

private:
  static constexpr uint64_t kNever = ~uint64_t(0);
  std::shared_ptr<const std::vector<uint8_t>> rom_;
  size_t mask_ = 0, gap_ = 0;                         // (a cartridge that is no power of two lies at the end)
  std::vector<std::pair<uint32_t, uint32_t>> sites_;  // what is called, from where
  std::vector<ChipWrite> writes_;
  std::map<uint16_t, std::set<int>> told_;            // what the game writes to a place in memory
  std::map<uint32_t, uint8_t> soft_;                  // functions the game reaches by software interrupts
  Core s;
  Watch* w_ = nullptr;
  bool still_ = false;
  int hands_ = 0;

  static uint32_t look(int c, uint8_t* r) {
    uint8_t* const v = r + c * 8;
    v[5] = 0;
    const bool on = (r[0x20] >> c & 1) && !(c == 1 && (r[0x20] & 0x20));
    const int loud = on ? std::max(v[2] >> 4, v[2] & 15) : 0;
    int pitch = 0;
    if (loud) {
      const int f = (v[1] & 7) << 8 | v[0];
      if (c == 3 && (r[0x20] & 0x80)) pitch = 200 + (f >> 6);
      else if (f < 2046) pitch = int(std::clamp<long>(std::lround(69 + 12 * std::log2(kClock / 32 / (2048 - f) / 440)), 1, 199));
    }
    const bool anew = loud > v[4] + 2, same = pitch == v[3];
    v[3] = uint8_t(pitch), v[4] = uint8_t(loud);
    return pitch && (!same || anew) ? uint32_t(c + 1) << 16 | uint32_t(pitch) : 0;
  }

  // --- Memory --------------------------------------------------------------------------------------------------------
  uint32_t wavesAt() const { return uint32_t(s.io[0x8F]) << 6 & 0x3FC0; }
  // A place in the cartridge, or ~0.
  uint32_t romAt(uint32_t a) const {
    const uint32_t area = a >> 16;
    const size_t at = (area == 2 ? size_t(s.io[0xC2]) << 16 | (a & 0xFFFF) : area == 3 ? size_t(s.io[0xC3]) << 16 | (a & 0xFFFF) : size_t(s.io[0xC0] & 15) << 20 | a) & mask_;
    return at >= gap_ ? uint32_t(at - gap_) : ~0u;
  }
  static uint32_t line(uint16_t seg, uint16_t off) { return (uint32_t(seg) * 16 + off) & 0xFFFFF; }
  uint8_t at(uint32_t a) const {
    if (a < 0x10000) return s.ram[a];
    if (a < 0x20000) return s.sram[a & 0xFFFF];
    const uint32_t r = romAt(a);
    return r == ~0u ? 0xFF : (*rom_)[r];
  }
  uint8_t load(uint16_t seg, uint16_t off) {
    const uint32_t a = line(seg, off);
    if (w_) {
      if (a < 0x10000) w_->read(uint16_t(a));
      else if (a >= 0x20000) if (const uint32_t r = romAt(a); r != ~0u) w_->cartridge(r);
    }
    return at(a);
  }
  uint16_t load16(uint16_t seg, uint16_t off) { return uint16_t(load(seg, off) | load(seg, uint16_t(off + 1)) << 8); }
  void put(uint32_t a, uint8_t v) {
    if (a < 0x10000) {
      s.ram[a] = v;
      if (a - wavesAt() < 64) writes_.push_back({s.clock, uint16_t(0x400 | (a - wavesAt())), v});
    } else if (a < 0x20000) {
      s.sram[a & 0xFFFF] = v;
    }
  }
  void store(uint16_t seg, uint16_t off, uint8_t v) {
    const uint32_t a = line(seg, off);
    s.stirred = true;
    if (w_ && a < 0x10000) {
      w_->now = s.clock;
      w_->write(uint16_t(a), v);
      if (w_->look == Watch::Look::Callers && !w_->inside && s.ram[a] != v) {
        auto& told = told_[uint16_t(a)];
        if (told.size() <= 24) told.insert(v);
      }
    }
    put(a, v);
  }
  void store16(uint16_t seg, uint16_t off, uint16_t v) { store(seg, off, uint8_t(v)), store(seg, uint16_t(off + 1), uint8_t(v >> 8)); }
  void push(uint16_t v) { s.r[SP] = uint16_t(s.r[SP] - 2), store16(s.seg[SS], s.r[SP], v); }
  uint16_t pop() {
    const uint16_t v = load16(s.seg[SS], s.r[SP]);
    s.r[SP] = uint16_t(s.r[SP] + 2);
    return v;
  }

  // --- Ports ---------------------------------------------------------------------------------------------------------
  uint8_t in(uint8_t p) {
    switch (p) {
      case 0x02: return s.stirred = true, s.line;
      case 0x48: return 0;
      case 0x92: return s.stirred = true, uint8_t(s.clock * 0x9E37 >> 7);
      case 0x93: return s.stirred = true, uint8_t((s.clock * 0x79B9 >> 9) & 0x7F);
      case 0xA8: return s.stirred = true, uint8_t(s.hcount);
      case 0xA9: return uint8_t(s.hcount >> 8);
      case 0xAA: return s.stirred = true, uint8_t(s.vcount);
      case 0xAB: return uint8_t(s.vcount >> 8);
      case 0xB1: return 0;
      case 0xB3: return uint8_t((s.io[p] & 0xC0) | 4);
      case 0xB4: return s.stirred = true, s.status;
      case 0xB5: return s.stirred = true, uint8_t((s.io[p] & 0x70) | (s.io[p] & 0x40 ? s.pad : 0));
      case 0xBA: case 0xC4: return uint8_t(s.eeprom[s.io[p + 2] & 63]);
      case 0xBB: case 0xC5: return uint8_t(s.eeprom[s.io[p + 1] & 63] >> 8);
      case 0xBE: case 0xC8: return uint8_t(s.io[p] | 3);
      case 0xCA: return uint8_t(s.io[p] | 0x80);
      case 0xCB: return 0;
      default: return s.io[p];
    }
  }
  void out(uint8_t p, uint8_t v) {
    if (p == 0xC0 && v != s.io[p] && !s.held) s.held = true, s.before = s.io[p], s.ahead = line(s.seg[CS], s.ip);
    s.stirred = true;
    if (p >= 0x80 && p < 0x95) {
      if (p == 0x92 || p == 0x93) return;
      const uint32_t before = wavesAt();
      s.io[p] = v;
      const bool voice = p == 0x89 && (s.io[0x90] & 0x20);
      // (Speech, sample by sample, is no music.)
      if (w_ && !voice && p != 0x8F && p != 0x91) w_->now = s.clock, w_->sound();
      if (p != 0x8F) writes_.push_back({s.clock, p, v});
      else if (wavesAt() != before) for (uint32_t i = 0; i < 64; ++i) writes_.push_back({s.clock, uint16_t(0x400 | i), s.ram[wavesAt() + i]});
      return;
    }
    const uint8_t was = s.io[p];
    s.io[p] = v;
    switch (p) {
      case 0x48:
        if (v & 0x80) {
          uint32_t from = uint32_t(s.io[0x40] | s.io[0x41] << 8 | (s.io[0x42] & 15) << 16), left = uint32_t(s.io[0x46] | s.io[0x47] << 8) & 0xFFFE;
          uint16_t to = uint16_t(s.io[0x44] | s.io[0x45] << 8);
          s.clock += 5 + left;
          for (; left; left -= 2) {
            put(to, at(from)), put(uint16_t(to + 1), at((from + 1) & 0xFFFFF));
            if (v & 0x40) from = (from - 2) & 0xFFFFF, to = uint16_t(to - 2);
            else from = (from + 2) & 0xFFFFF, to = uint16_t(to + 2);
          }
          for (int i = 0; i < 3; ++i) s.io[0x40 + i] = uint8_t(from >> (8 * i));
          s.io[0x44] = uint8_t(to), s.io[0x45] = uint8_t(to >> 8), s.io[0x46] = s.io[0x47] = s.io[0x48] = 0;
        }
        break;
      case 0x52:
        if ((v & 0x80) && !(was & 0x80)) voiceBegins(), s.voiceAt = s.clock + voiceStep();
        if (!(v & 0x80)) s.voiceAt = kNever;
        break;
      case 0xA4: case 0xA5: s.hcount = uint16_t(s.io[0xA4] | s.io[0xA5] << 8); break;
      case 0xA6: case 0xA7: s.vcount = uint16_t(s.io[0xA6] | s.io[0xA7] << 8); break;
      case 0xB2: s.enabled = v, s.status &= v; break;
      case 0xB6: s.status &= uint8_t(~v); break;
      case 0xBE: case 0xC8: if ((v & 0x20)) s.eeprom[s.io[p - 2] & 63] = uint16_t(s.io[p - 4] | s.io[p - 3] << 8); break;
      default: break;
    }
  }
  void voiceBegins() {
    s.voiceFrom = uint32_t(s.io[0x4A] | s.io[0x4B] << 8 | (s.io[0x4C] & 15) << 16);
    s.voiceLeft = uint32_t(s.io[0x4E] | s.io[0x4F] << 8 | (s.io[0x50] & 15) << 16);
  }
  uint64_t voiceStep() const { return uint64_t(768 >> (s.io[0x52] & 3) | ((s.io[0x52] & 3) == 1 ? 128 : 0)); }

  // --- Time ----------------------------------------------------------------------------------------------------------
  void raise(int bit) { if (s.enabled >> bit & 1) s.status |= uint8_t(1 << bit); }
  void press() {
    // Nobody is there at first; then somebody presses Start, then A, now and then.
    const uint8_t was = s.pad;
    s.pad = 0;
    if (s.frame > 200 && hands_ != kNobody) {
      const uint32_t t = (s.frame - 200) % 200;
      if (t < 8) s.pad = 2;
      else if (t >= 100 && t < 108) s.pad = 4;
    }
    if (s.pad & ~was) raise(1);
  }
  void events() {
    while (s.voiceAt <= s.clock) {
      s.voiceAt += voiceStep();
      if (!s.voiceLeft) {
        if (s.io[0x52] & 8) voiceBegins();
        if (!s.voiceLeft) s.io[0x52] &= 0x7F, s.voiceAt = kNever;
        continue;
      }
      const uint8_t v = at(s.voiceFrom);
      s.voiceFrom = (s.voiceFrom + (s.io[0x52] & 0x40 ? 0xFFFFF : 1)) & 0xFFFFF, --s.voiceLeft;
      if (!(s.io[0x52] & 0x10)) s.io[0x89] = v, writes_.push_back({s.clock, 0x89, v});
    }
    while (s.lineAt <= s.clock) {
      s.lineAt += kLine;
      if (++s.line == kLines) s.line = 0, ++s.frame, press();
      const uint8_t how = s.io[0xA2];
      if (s.line == s.io[0x03]) raise(4);
      if (s.line == 144) {
        raise(6);
        if ((how & 4) && s.vcount && !--s.vcount) {
          if (how & 8) s.vcount = uint16_t(s.io[0xA6] | s.io[0xA7] << 8);
          raise(5);
        }
      }
      if ((how & 1) && s.hcount && !--s.hcount) {
        if (how & 2) s.hcount = uint16_t(s.io[0xA4] | s.io[0xA5] << 8);
        raise(7);
      }
    }
    s.stirred = true;
  }
  uint64_t next() const { return std::min(s.lineAt, s.voiceAt); }

  // --- Who calls whom ------------------------------------------------------------------------------------------------
  uint32_t functionAt(uint16_t cs, uint16_t ip) const {
    const uint32_t a = line(cs, ip);
    return a >= 0x20000 ? romAt(a) : 0xFFF0000 | (a & 0xFFFF);
  }
  uint32_t functionAt() const { return functionAt(s.seg[CS], s.ip); }
  uint64_t mapperOf(uint8_t kind) const {
    return uint64_t(s.seg[CS]) | uint64_t(kind) << 16 | uint64_t(s.io[0xC2]) << 18 | uint64_t(s.io[0xC3]) << 26 | uint64_t(s.io[0xC0] & 15) << 34 | uint64_t(s.seg[DS]) << 38;
  }
  void registersTo(uint8_t* r, uint8_t kind) const {
    // (What was handed over lies behind the way back.)
    const uint32_t first = line(s.seg[SS], uint16_t(s.r[SP] + (kind == Near ? 2 : kind == Far ? 4 : 6)));
    r[0] = uint8_t(s.r[AX]), r[1] = uint8_t(s.r[BX]), r[2] = uint8_t(s.r[CX]), r[3] = uint8_t(s.r[DX]);
    r[4] = at(first), r[5] = uint8_t(s.r[DX] >> 8), r[6] = uint8_t(s.r[AX] >> 8), r[7] = uint8_t(s.r[CX] >> 8);
  }
  uint32_t depth() const { return line(s.seg[SS], s.r[SP]); }
  void entered(uint8_t kind, bool asked = true) {
    if (s.deep >= kDeep) std::memmove(s.calls, s.calls + kDeep / 2, sizeof(Call) * (kDeep / 2)), s.deep = kDeep / 2;
    s.calls[s.deep++] = {depth(), kind};
    if (!w_) return;
    uint8_t r[kRegisters];
    registersTo(r, kind);
    w_->now = s.clock;
    w_->enter(functionAt(), depth(), !asked, r, mapperOf(kind));
  }
  void jumped() {
    if (!w_) return;
    const uint8_t kind = s.deep ? s.calls[s.deep - 1].kind : uint8_t(Near);
    uint8_t r[kRegisters];
    registersTo(r, kind);
    w_->now = s.clock;
    w_->jump(functionAt(), depth(), r, mapperOf(kind));
  }
  void returned() {
    const uint32_t sp = depth();
    while (s.deep && s.calls[s.deep - 1].sp < sp) --s.deep;
    if (w_) w_->left(sp);
  }
  bool known(uint32_t function) const {
    const auto it = std::lower_bound(sites_.begin(), sites_.end(), std::make_pair(function, 0u));
    return it != sites_.end() && it->first == function;
  }
  void interrupt(int vector, bool asked = false) {
    push(s.flags), push(s.seg[CS]), push(s.ip);
    s.flags &= uint16_t(~(fI | fT));
    s.halt = false;
    const uint32_t v = uint32_t(vector & 255) * 4;
    s.ip = uint16_t(s.ram[v] | s.ram[v + 1] << 8), s.seg[CS] = uint16_t(s.ram[v + 2] | s.ram[v + 3] << 8);
    s.clock += 20;
    if (asked && w_ && soft_.size() < 64) soft_[functionAt()] = uint8_t(vector);
    entered(Interrupt, asked);
  }

  // --- The processor -------------------------------------------------------------------------------------------------
  uint8_t next8() {
    const uint32_t a = line(s.seg[CS], s.ip++);
    // (The processor has read the next bytes already when a program takes its own bank away and jumps.)
    if (s.held) {
      if (a - s.ahead < 8) {
        const uint8_t now = s.io[0xC0];
        s.io[0xC0] = s.before;
        const uint8_t v = at(a);
        s.io[0xC0] = now;
        return v;
      }
      s.held = false;
    }
    return at(a);
  }
  uint16_t next16() {
    const uint8_t low = next8();
    return uint16_t(low | next8() << 8);
  }
  uint8_t reg8(int i) const { return uint8_t(i < 4 ? s.r[i] : s.r[i & 3] >> 8); }
  void reg8(int i, uint8_t v) {
    uint16_t& r = s.r[i & 3];
    r = i < 4 ? uint16_t((r & 0xFF00) | v) : uint16_t((r & 0xFF) | v << 8);
  }
  bool flag(uint16_t f) const { return s.flags & f; }
  void flag(uint16_t f, bool on) { s.flags = on ? uint16_t(s.flags | f) : uint16_t(s.flags & ~f); }
  static bool even(uint8_t v) { return v ^= uint8_t(v >> 4), v ^= uint8_t(v >> 2), v ^= uint8_t(v >> 1), !(v & 1); }
  void result(uint32_t v, bool wide) {
    s.flags = uint16_t(s.flags & ~(fZ | fS | fP));
    if (!(wide ? v & 0xFFFF : v & 0xFF)) s.flags |= fZ;
    if (v & (wide ? 0x8000u : 0x80u)) s.flags |= fS;
    if (even(uint8_t(v))) s.flags |= fP;
  }
  // add, or, adc, sbb, and, sub, xor, cmp
  uint16_t alu(int op, uint32_t a, uint32_t b, bool wide) {
    const uint32_t top = wide ? 0x8000 : 0x80, all = wide ? 0xFFFF : 0xFF;
    uint32_t v = 0;
    switch (op) {
      case 1: v = a | b; break;
      case 4: v = a & b; break;
      case 6: v = a ^ b; break;
      case 0: case 2:
        v = a + b + (op == 2 && flag(fC));
        flag(fC, v > all), flag(fA, (a ^ b ^ v) & 0x10), flag(fV, (a ^ v) & (b ^ v) & top);
        result(v, wide);
        return uint16_t(v & all);
      default:
        v = a - b - (op == 3 && flag(fC));
        flag(fC, v > all), flag(fA, (a ^ b ^ v) & 0x10), flag(fV, (a ^ b) & (a ^ v) & top);
        result(v, wide);
        return uint16_t(v & all);
    }
    s.flags = uint16_t(s.flags & ~(fC | fA | fV));
    result(v, wide);
    return uint16_t(v & all);
  }
  uint16_t step(uint32_t a, bool down, bool wide) {
    const bool c = flag(fC);
    const uint16_t v = alu(down ? 5 : 0, a, 1, wide);
    flag(fC, c);
    return v;
  }
  uint16_t shift(int op, uint32_t v, int by, bool wide) {
    by &= 31;
    const uint32_t top = wide ? 0x8000 : 0x80, all = wide ? 0xFFFF : 0xFF;
    const uint32_t was = v;
    for (int i = 0; i < by; ++i) {
      const bool c = flag(fC);
      switch (op) {
        case 0: flag(fC, v & top), v = (v << 1 | flag(fC)) & all; break;
        case 1: flag(fC, v & 1), v = v >> 1 | (flag(fC) ? top : 0); break;
        case 2: flag(fC, v & top), v = (v << 1 | c) & all; break;
        case 3: flag(fC, v & 1), v = v >> 1 | (c ? top : 0); break;
        case 5: flag(fC, v & 1), v >>= 1; break;
        case 7: flag(fC, v & 1), v = v >> 1 | (v & top); break;
        default: flag(fC, v & top), v = v << 1 & all; break;
      }
    }
    if (by) {
      flag(fV, (was ^ v) & top);
      if (op >= 4) result(v, wide);
    }
    return uint16_t(v);
  }

  struct Place { bool reg; int r; uint16_t seg, off; };
  int over_ = -1;  // the segment said before an instruction
  uint16_t segment(int usual) const { return s.seg[over_ >= 0 ? over_ : usual]; }
  Place operand(uint8_t m) {
    const int rm = m & 7, mod = m >> 6;
    if (mod == 3) return {true, rm, 0, 0};
    uint16_t off = 0;
    int seg = DS;
    switch (rm) {
      case 0: off = uint16_t(s.r[BX] + s.r[SI]); break;
      case 1: off = uint16_t(s.r[BX] + s.r[DI]); break;
      case 2: off = uint16_t(s.r[BP] + s.r[SI]), seg = SS; break;
      case 3: off = uint16_t(s.r[BP] + s.r[DI]), seg = SS; break;
      case 4: off = s.r[SI]; break;
      case 5: off = s.r[DI]; break;
      case 6: if (mod) off = s.r[BP], seg = SS; else off = next16(); break;
      default: off = s.r[BX]; break;
    }
    if (mod == 1) off = uint16_t(off + int8_t(next8()));
    if (mod == 2) off = uint16_t(off + next16());
    ++s.clock;
    return {false, 0, segment(seg), off};
  }
  uint16_t get(const Place& p, bool wide) { return p.reg ? wide ? s.r[p.r] : reg8(p.r) : wide ? load16(p.seg, p.off) : load(p.seg, p.off); }
  void set(const Place& p, uint16_t v, bool wide) {
    if (p.reg) wide ? void(s.r[p.r] = v) : reg8(p.r, uint8_t(v));
    else wide ? store16(p.seg, p.off, v) : store(p.seg, p.off, uint8_t(v));
  }
  bool test(int c) const {
    bool is = false;
    switch (c >> 1) {
      case 0: is = flag(fV); break;
      case 1: is = flag(fC); break;
      case 2: is = flag(fZ); break;
      case 3: is = flag(fC) || flag(fZ); break;
      case 4: is = flag(fS); break;
      case 5: is = flag(fP); break;
      case 6: is = flag(fS) != flag(fV); break;
      default: is = flag(fZ) || flag(fS) != flag(fV); break;
    }
    return is != bool(c & 1);
  }
  // A jump inside a function; back a little and nothing has changed since: it waits for something, so go to where that happens.
  void hop(uint16_t to, uint64_t until) {
    const uint16_t from = s.ip;
    s.ip = to, s.clock += 3;
    if (to > from || from - to > 48) return;
    const uint32_t here = line(s.seg[CS], to);
    uint16_t now[12];
    std::memcpy(now, s.r, 16), std::memcpy(now + 8, s.seg, 8);
    if (s.loopAt == here && !s.stirred && !std::memcmp(s.loopRegisters, now, sizeof now)) {
      s.clock = std::max(s.clock, std::min(until, next()));
    } else {
      s.loopAt = here, s.stirred = false;
      std::memcpy(s.loopRegisters, now, sizeof now);
    }
  }
  // The instructions that go through memory by themselves; `rep`: 0 once, else as often as CX says (F2, F3).
  void strings(uint8_t op, int rep, uint16_t begin) {
    const bool wide = op & 1;
    const uint16_t by = uint16_t((flag(fD) ? -1 : 1) * (wide ? 2 : 1));
    const uint16_t from = segment(DS);
    while (!rep || s.r[CX]) {
      if (rep && s.clock >= next()) { s.ip = begin; return; }  // (goes on after what happens now)
      auto read = [&](uint16_t seg, uint16_t off) { return wide ? load16(seg, off) : uint16_t(load(seg, off)); };
      auto write = [&](uint16_t v) { wide ? store16(s.seg[ES], s.r[DI], v) : store(s.seg[ES], s.r[DI], uint8_t(v)); };
      bool compares = false;
      switch (op & 0xFE) {
        case 0x6C: write(uint16_t(in(uint8_t(s.r[DX])) | (wide ? in(uint8_t(s.r[DX] + 1)) << 8 : 0))), s.r[DI] = uint16_t(s.r[DI] + by); break;
        case 0x6E: {
          const uint16_t v = read(from, s.r[SI]);
          out(uint8_t(s.r[DX]), uint8_t(v));
          if (wide) out(uint8_t(s.r[DX] + 1), uint8_t(v >> 8));
          s.r[SI] = uint16_t(s.r[SI] + by);
          break;
        }
        case 0xA4: write(read(from, s.r[SI])), s.r[SI] = uint16_t(s.r[SI] + by), s.r[DI] = uint16_t(s.r[DI] + by); break;
        case 0xA6: {
          const uint16_t a = read(from, s.r[SI]), b = read(s.seg[ES], s.r[DI]);
          alu(7, a, b, wide), s.r[SI] = uint16_t(s.r[SI] + by), s.r[DI] = uint16_t(s.r[DI] + by), compares = true;
          break;
        }
        case 0xAA: write(wide ? s.r[AX] : uint8_t(s.r[AX])), s.r[DI] = uint16_t(s.r[DI] + by); break;
        case 0xAC: {
          const uint16_t v = read(from, s.r[SI]);
          if (wide) s.r[AX] = v; else reg8(0, uint8_t(v));
          s.r[SI] = uint16_t(s.r[SI] + by);
          break;
        }
        default: alu(7, wide ? s.r[AX] : uint8_t(s.r[AX]), read(s.seg[ES], s.r[DI]), wide), s.r[DI] = uint16_t(s.r[DI] + by), compares = true; break;
      }
      s.clock += 3;
      if (!rep) return;
      --s.r[CX];
      if (compares && flag(fZ) != (rep == 0xF3)) return;
    }
  }
  void divide(uint32_t by, bool wide, bool sign) {
    s.clock += wide ? 24 : 16;
    if (!by) return interrupt(0);
    if (wide) {
      const uint32_t v = uint32_t(s.r[DX]) << 16 | s.r[AX];
      if (sign) {
        const int64_t d = int16_t(by), q = int64_t(int32_t(v)) / d;
        if (q > 32767 || q < -32768) return interrupt(0);
        s.r[AX] = uint16_t(q), s.r[DX] = uint16_t(int64_t(int32_t(v)) % d);
      } else {
        if (v / by > 0xFFFF) return interrupt(0);
        s.r[AX] = uint16_t(v / by), s.r[DX] = uint16_t(v % by);
      }
      return;
    }
    const uint16_t v = s.r[AX];
    if (sign) {
      const int d = int8_t(by), q = int(int16_t(v)) / d;
      if (q > 127 || q < -128) return interrupt(0);
      s.r[AX] = uint16_t(uint8_t(q) | uint8_t(int(int16_t(v)) % d) << 8);
    } else {
      if (v / by > 0xFF) return interrupt(0);
      s.r[AX] = uint16_t(v / by | (v % by) << 8);
    }
  }

  // Runs until then; `called`: also ends where a function called by hand comes back to its rest.
  void go(uint64_t until, Watch* w, bool called) {
    w_ = w;
    while (s.clock < until && !s.lost) {
      if (s.clock >= next()) events();
      if (const uint8_t asks = s.status & s.enabled) {
        if (!still_ && flag(fI)) {
          int bit = 7;
          while (!(asks >> bit & 1)) --bit;
          interrupt((s.io[0xB0] & 0xF8) + bit);
        } else {
          s.halt = false;
        }
      }
      if (resting() || s.halt) {
        if (called && resting()) break;
        s.clock = std::max(s.clock + 1, std::min(until, next()));
        continue;
      }
      step(until);
    }
    w_ = nullptr;
  }

  void step(uint64_t until) {
    const uint16_t begin = s.ip;
    int rep = 0;
    over_ = -1;
    uint8_t op = next8();
    for (int i = 0; i < 6; ++i, op = next8()) {
      if ((op & 0xE7) == 0x26) over_ = (op >> 3) & 3;
      else if (op == 0xF2 || op == 0xF3) rep = op;
      else if (op != 0xF0) break;
    }
    // (Nothing but zeros: no program.)
    if (op || at(line(s.seg[CS], s.ip))) s.idle = 0;
    else if (++s.idle > 24) { s.lost = true; return; }
    ++s.clock;
    const bool wide = op & 1;
    if (op < 0x40 && (op & 7) < 6) {
      const int what = op >> 3;
      if ((op & 7) < 4) {
        const uint8_t m = next8();
        const Place p = operand(m);
        const int g = (m >> 3) & 7;
        if (op & 2) {
          const uint16_t v = alu(what, wide ? s.r[g] : reg8(g), get(p, wide), wide);
          if (what != 7) { if (wide) s.r[g] = v; else reg8(g, uint8_t(v)); }
        } else {
          const uint16_t v = alu(what, get(p, wide), wide ? s.r[g] : reg8(g), wide);
          if (what != 7) set(p, v, wide);
        }
      } else {
        const uint16_t b = wide ? next16() : next8();
        const uint16_t v = alu(what, wide ? s.r[AX] : uint8_t(s.r[AX]), b, wide);
        if (what != 7) { if (wide) s.r[AX] = v; else reg8(0, uint8_t(v)); }
      }
      return;
    }
    switch (op) {
      case 0x06: case 0x0E: case 0x16: case 0x1E: push(s.seg[op >> 3]); break;
      case 0x07: case 0x17: case 0x1F: s.seg[op >> 3] = pop(); break;
      case 0x27: case 0x2F: {
        const bool down = op == 0x2F;
        uint8_t a = uint8_t(s.r[AX]);
        const uint8_t was = a;
        const bool c = flag(fC);
        if ((a & 15) > 9 || flag(fA)) a = uint8_t(down ? a - 6 : a + 6), flag(fA, true); else flag(fA, false);
        if (was > 0x99 || c) a = uint8_t(down ? a - 0x60 : a + 0x60), flag(fC, true); else flag(fC, false);
        reg8(0, a), result(a, false), s.clock += 9;
        break;
      }
      case 0x37: case 0x3F: {
        const bool on = (s.r[AX] & 15) > 9 || flag(fA);
        if (on) s.r[AX] = uint16_t(op == 0x37 ? s.r[AX] + 0x106 : s.r[AX] - 0x106);
        flag(fA, on), flag(fC, on), reg8(0, uint8_t(s.r[AX] & 15)), s.clock += 8;
        break;
      }
      case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47: s.r[op & 7] = step(s.r[op & 7], false, true); break;
      case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C: case 0x4D: case 0x4E: case 0x4F: s.r[op & 7] = step(s.r[op & 7], true, true); break;
      case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57: push(s.r[op & 7]); break;
      case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E: case 0x5F: {
        const uint16_t v = pop();
        s.r[op & 7] = v;
        break;
      }
      case 0x60: {
        const uint16_t sp = s.r[SP];
        for (int i = 0; i < 8; ++i) push(i == SP ? sp : s.r[i]);
        s.clock += 8;
        break;
      }
      case 0x61:
        for (int i = 8; i-- > 0;) { const uint16_t v = pop(); if (i != SP) s.r[i] = v; }
        s.clock += 7;
        break;
      case 0x62: {
        const uint8_t m = next8();
        const Place p = operand(m);
        const int16_t v = int16_t(s.r[(m >> 3) & 7]);
        if (!p.reg && (v < int16_t(load16(p.seg, p.off)) || v > int16_t(load16(p.seg, uint16_t(p.off + 2))))) interrupt(5);
        s.clock += 12;
        break;
      }
      case 0x68: push(next16()); break;
      case 0x6A: push(uint16_t(int8_t(next8()))); break;
      case 0x69: case 0x6B: {
        const uint8_t m = next8();
        const Place p = operand(m);
        const int a = int16_t(get(p, true)), b = op == 0x69 ? int(int16_t(next16())) : int(int8_t(next8()));
        const int v = a * b;
        s.r[(m >> 3) & 7] = uint16_t(v), flag(fC, v != int16_t(v)), flag(fV, v != int16_t(v)), s.clock += 3;
        break;
      }
      case 0x6C: case 0x6D: case 0x6E: case 0x6F: case 0xA4: case 0xA5: case 0xA6: case 0xA7: case 0xAA: case 0xAB: case 0xAC: case 0xAD: case 0xAE: case 0xAF:
        strings(op, rep, begin);
        break;
      case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
      case 0x78: case 0x79: case 0x7A: case 0x7B: case 0x7C: case 0x7D: case 0x7E: case 0x7F: {
        const int8_t by = int8_t(next8());
        if (test(op & 15)) hop(uint16_t(s.ip + by), until);
        break;
      }
      case 0x80: case 0x81: case 0x82: case 0x83: {
        const uint8_t m = next8();
        const Place p = operand(m);
        const uint16_t b = op == 0x81 ? next16() : op == 0x83 ? uint16_t(int8_t(next8())) : next8();
        const int what = (m >> 3) & 7;
        const uint16_t v = alu(what, get(p, wide), b, wide);
        if (what != 7) set(p, v, wide);
        break;
      }
      case 0x84: case 0x85: {
        const uint8_t m = next8();
        const Place p = operand(m);
        alu(4, get(p, wide), wide ? s.r[(m >> 3) & 7] : reg8((m >> 3) & 7), wide);
        break;
      }
      case 0x86: case 0x87: {
        const uint8_t m = next8();
        const Place p = operand(m);
        const int g = (m >> 3) & 7;
        const uint16_t v = get(p, wide);
        set(p, wide ? s.r[g] : reg8(g), wide);
        if (wide) s.r[g] = v; else reg8(g, uint8_t(v));
        s.clock += 2;
        break;
      }
      case 0x88: case 0x89: {
        const uint8_t m = next8();
        const Place p = operand(m);
        set(p, wide ? s.r[(m >> 3) & 7] : reg8((m >> 3) & 7), wide);
        break;
      }
      case 0x8A: case 0x8B: {
        const uint8_t m = next8();
        const Place p = operand(m);
        const uint16_t v = get(p, wide);
        if (wide) s.r[(m >> 3) & 7] = v; else reg8((m >> 3) & 7, uint8_t(v));
        break;
      }
      case 0x8C: {
        const uint8_t m = next8();
        const Place p = operand(m);
        set(p, s.seg[(m >> 3) & 3], true);
        break;
      }
      case 0x8D: {
        const uint8_t m = next8();
        s.r[(m >> 3) & 7] = operand(m).off;
        break;
      }
      case 0x8E: {
        const uint8_t m = next8();
        const Place p = operand(m);
        s.seg[(m >> 3) & 3] = get(p, true), s.clock += 1;
        break;
      }
      case 0x8F: {
        const uint8_t m = next8();
        const Place p = operand(m);
        set(p, pop(), true);
        break;
      }
      case 0x90: case 0x9B: break;
      case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97: std::swap(s.r[AX], s.r[op & 7]), s.clock += 2; break;
      case 0x98: s.r[AX] = uint16_t(int8_t(s.r[AX])); break;
      case 0x99: s.r[DX] = s.r[AX] & 0x8000 ? 0xFFFF : 0; break;
      case 0x9A: {
        const uint16_t off = next16(), seg = next16();
        push(s.seg[CS]), push(s.ip);
        s.seg[CS] = seg, s.ip = off, s.clock += 9;
        entered(Far);
        break;
      }
      case 0x9C: push(uint16_t(s.flags | 0xF002)); break;
      case 0x9D: s.flags = uint16_t((pop() & 0xFD5) | 0xF002), s.clock += 2; break;
      case 0x9E: s.flags = uint16_t((s.flags & 0xFF00) | (s.r[AX] >> 8 & 0xD5) | 2), s.clock += 3; break;
      case 0x9F: reg8(4, uint8_t(s.flags)), s.clock += 1; break;
      case 0xA0: case 0xA1: case 0xA2: case 0xA3: {
        const Place p{false, 0, segment(DS), next16()};
        if (op & 2) set(p, wide ? s.r[AX] : uint8_t(s.r[AX]), wide);
        else if (wide) s.r[AX] = get(p, true);
        else reg8(0, uint8_t(get(p, false)));
        break;
      }
      case 0xA8: alu(4, uint8_t(s.r[AX]), next8(), false); break;
      case 0xA9: alu(4, s.r[AX], next16(), true); break;
      case 0xB0: case 0xB1: case 0xB2: case 0xB3: case 0xB4: case 0xB5: case 0xB6: case 0xB7: reg8(op & 7, next8()); break;
      case 0xB8: case 0xB9: case 0xBA: case 0xBB: case 0xBC: case 0xBD: case 0xBE: case 0xBF: s.r[op & 7] = next16(); break;
      case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3: {
        const uint8_t m = next8();
        const Place p = operand(m);
        const int by = op < 0xD0 ? next8() : op < 0xD2 ? 1 : uint8_t(s.r[CX]);
        set(p, shift((m >> 3) & 7, get(p, wide), by, wide), wide), s.clock += 2;
        break;
      }
      case 0xC2: case 0xC3: {
        const uint16_t more = op == 0xC2 ? next16() : 0;
        s.ip = pop(), s.r[SP] = uint16_t(s.r[SP] + more), s.clock += 5;
        returned();
        break;
      }
      case 0xCA: case 0xCB: {
        const uint16_t more = op == 0xCA ? next16() : 0;
        s.ip = pop(), s.seg[CS] = pop(), s.r[SP] = uint16_t(s.r[SP] + more), s.clock += 8;
        returned();
        break;
      }
      case 0xCF: s.ip = pop(), s.seg[CS] = pop(), s.flags = uint16_t((pop() & 0xFD5) | 0xF002), s.clock += 9, returned(); break;
      case 0xCC: interrupt(3); break;
      case 0xCD: interrupt(next8(), true); break;
      case 0xCE: if (flag(fV)) interrupt(4); break;
      case 0xC4: case 0xC5: {
        const uint8_t m = next8();
        const Place p = operand(m);
        s.r[(m >> 3) & 7] = load16(p.seg, p.off), s.seg[op == 0xC4 ? ES : DS] = load16(p.seg, uint16_t(p.off + 2)), s.clock += 5;
        break;
      }
      case 0xC6: case 0xC7: {
        const Place p = operand(next8());
        set(p, wide ? next16() : next8(), wide);
        break;
      }
      case 0xC8: {
        const uint16_t room = next16();
        int level = next8() & 31;
        push(s.r[BP]);
        const uint16_t frame = s.r[SP];
        for (int i = 1; i < level; ++i) s.r[BP] = uint16_t(s.r[BP] - 2), push(load16(s.seg[SS], s.r[BP]));
        if (level) push(frame);
        s.r[BP] = frame, s.r[SP] = uint16_t(s.r[SP] - room), s.clock += 7;
        break;
      }
      case 0xC9: s.r[SP] = s.r[BP], s.r[BP] = pop(), s.clock += 1; break;
      case 0xD4: {
        const uint8_t by = next8(), a = uint8_t(s.r[AX]);
        s.clock += 16;
        if (!by) { interrupt(0); break; }
        s.r[AX] = uint16_t(a / by << 8 | a % by), result(uint8_t(a % by), false);
        break;
      }
      case 0xD5: {
        const uint8_t by = next8();
        s.r[AX] = uint8_t((s.r[AX] >> 8) * by + (s.r[AX] & 0xFF)), result(uint8_t(s.r[AX]), false), s.clock += 5;
        break;
      }
      case 0xD6: case 0xD7: reg8(0, load(segment(DS), uint16_t(s.r[BX] + (s.r[AX] & 0xFF)))), s.clock += 4; break;
      case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF: operand(next8()); break;
      case 0xE0: case 0xE1: case 0xE2: case 0xE3: {
        const int8_t by = int8_t(next8());
        if (op != 0xE3) --s.r[CX];
        const bool goes = op == 0xE3 ? !s.r[CX] : s.r[CX] && (op == 0xE2 || flag(fZ) == (op == 0xE1));
        if (goes) hop(uint16_t(s.ip + by), until);
        break;
      }
      case 0xE4: reg8(0, in(next8())), s.clock += 5; break;
      case 0xE5: { const uint8_t p = next8(); s.r[AX] = uint16_t(in(p) | in(uint8_t(p + 1)) << 8), s.clock += 5; break; }
      case 0xE6: out(next8(), uint8_t(s.r[AX])), s.clock += 5; break;
      case 0xE7: { const uint8_t p = next8(); out(p, uint8_t(s.r[AX])), out(uint8_t(p + 1), uint8_t(s.r[AX] >> 8)), s.clock += 5; break; }
      case 0xEC: reg8(0, in(uint8_t(s.r[DX]))), s.clock += 5; break;
      case 0xED: s.r[AX] = uint16_t(in(uint8_t(s.r[DX])) | in(uint8_t(s.r[DX] + 1)) << 8), s.clock += 5; break;
      case 0xEE: out(uint8_t(s.r[DX]), uint8_t(s.r[AX])), s.clock += 5; break;
      case 0xEF: out(uint8_t(s.r[DX]), uint8_t(s.r[AX])), out(uint8_t(s.r[DX] + 1), uint8_t(s.r[AX] >> 8)), s.clock += 5; break;
      case 0xE8: {
        const uint16_t by = next16();
        push(s.ip);
        s.ip = uint16_t(s.ip + by), s.clock += 4;
        entered(Near);
        break;
      }
      case 0xE9: {
        const uint16_t by = next16();
        const uint16_t to = uint16_t(s.ip + by);
        // (A long jump inside a function, mostly; to where others call, a call in the last place.)
        if (known(functionAt(s.seg[CS], to))) s.ip = to, s.clock += 3, jumped();
        else hop(to, until);
        break;
      }
      case 0xEB: {
        const int8_t by = int8_t(next8());
        hop(uint16_t(s.ip + by), until);
        break;
      }
      case 0xEA: {
        const uint16_t off = next16();
        s.seg[CS] = next16(), s.ip = off, s.clock += 6;
        jumped();
        break;
      }
      case 0xF4: s.halt = true, s.clock += 8; break;
      case 0xF5: s.flags ^= fC, s.clock += 3; break;
      case 0xF6: case 0xF7: {
        const uint8_t m = next8();
        const Place p = operand(m);
        const uint16_t v = get(p, wide);
        switch ((m >> 3) & 7) {
          case 0: case 1: alu(4, v, wide ? next16() : next8(), wide); break;
          case 2: set(p, uint16_t(~v), wide); break;
          case 3: set(p, alu(5, 0, v, wide), wide); break;
          case 4: case 5: {
            const bool sign = m & 8;
            s.clock += 2;
            if (wide) {
              const uint32_t x = sign ? uint32_t(int32_t(int16_t(s.r[AX])) * int16_t(v)) : uint32_t(s.r[AX]) * v;
              s.r[AX] = uint16_t(x), s.r[DX] = uint16_t(x >> 16);
              const bool big = sign ? int32_t(x) != int16_t(x) : x >> 16;
              flag(fC, big), flag(fV, big);
            } else {
              const uint16_t x = sign ? uint16_t(int8_t(s.r[AX]) * int8_t(v)) : uint16_t(uint8_t(s.r[AX]) * uint8_t(v));
              s.r[AX] = x;
              const bool big = sign ? int16_t(x) != int8_t(x) : x >> 8;
              flag(fC, big), flag(fV, big);
            }
            break;
          }
          default: divide(v, wide, m & 8); break;
        }
        break;
      }
      case 0xF8: flag(fC, false), s.clock += 3; break;
      case 0xF9: flag(fC, true), s.clock += 3; break;
      case 0xFA: flag(fI, false), s.clock += 3; break;
      case 0xFB: flag(fI, true), s.clock += 3; break;
      case 0xFC: flag(fD, false), s.clock += 3; break;
      case 0xFD: flag(fD, true), s.clock += 3; break;
      case 0xFE: case 0xFF: {
        const uint8_t m = next8();
        const Place p = operand(m);
        const int what = (m >> 3) & 7;
        const uint16_t v = get(p, wide);
        if (what < 2) {
          set(p, step(v, what, wide), wide);
        } else if (!wide || what == 7) {
          s.lost = true;
        } else if (what == 6) {
          push(v);
        } else {
          const bool far = what & 1;
          const uint16_t seg = far ? load16(p.seg, uint16_t(p.off + 2)) : s.seg[CS];
          if (what < 4) {
            if (far) push(s.seg[CS]);
            push(s.ip);
          }
          s.seg[CS] = seg, s.ip = v, s.clock += 5;
          if (what < 4) entered(far ? Far : Near);
          else if (far || known(functionAt())) jumped();
        }
        break;
      }
      default: s.lost = true; break;
    }
  }
};

} // namespace

std::unique_ptr<ChipMachine> wonderSwan(std::shared_ptr<const std::vector<uint8_t>> rom) {
  if (!rom || rom->size() < 0x10000 || rom->size() > (16 << 20)) return nullptr;
  return std::make_unique<WonderSwan>(std::move(rom));
}

} // namespace gamemusic
