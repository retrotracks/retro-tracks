// A Sega Master System, Game Gear or SG-1000 without picture and sound, for watching what a game does with its sound
// chip (watch.h). The Z80 runs the game; of the video chip only its interrupts and counters are kept; the SN76489 (in
// the video chip on the Master System and Game Gear) is what is heard.
//
// The sound chip's registers are kept as the search sees them (note(), standing()):
//   0x10 + 2 * channel, 0x11 + 2 * channel  the tone's period, low 4 and high 6 bits (channels 0 to 2)
//   0x16 the noise's way, 0x18 + channel its loudness (15 = silent), 0x1C the register last named, 0x1D Game Gear stereo
// A write to the chip itself is `where` 0 (the byte the game sent), 1 for the Game Gear's stereo register.
#include "watch.h"
#include "z80.h"

#include <algorithm>
#include <cmath>

namespace gamemusic {

namespace {

constexpr uint16_t kRest = 0xFFF8;  // (in RAM's mirror by the bank registers: no program runs there)
constexpr uint64_t kLine = 228, kLines = 262, kFrame = kLine * kLines;
constexpr double kClock = 3579545.0;

enum Kind { kSms = 0, kGg = 1, kSg = 2 };

using namespace z80;  // (its flags)

int periodOf(const uint8_t* r, int channel) { return (r[0x11 + 2 * channel] & 0x3F) << 4 | (r[0x10 + 2 * channel] & 15); }

struct Core {
  uint8_t a, f, b, c, d, e, h, l;
  uint8_t a2, f2, b2, c2, d2, e2, h2, l2;
  uint16_t ix, iy, pc, sp;
  uint8_t i, r, im;
  bool iff1, iff2, halt, lost;
  uint8_t soon;         // EI takes hold one instruction late
  uint64_t clock;       // 3,579,545 a second
  uint64_t line0;       // when the present line began
  uint16_t line;        // 0 to 261
  uint8_t vdp[16], latch, first, status, buffer;
  int counter;          // the line counter: an interrupt when it runs out
  bool lineIrq;
  uint8_t slot[3], control, io, pad;
  uint8_t cable[7];     // the Game Gear's link: 1 its lines, 2 which of them listen, 3 to send, 5 how it works
  uint8_t psg[0x40];    // as the search sees it (above; 0x20 on: the tones last heard)
  uint8_t ram[0x2000], sram[0x8000];
};

class SegaMachine final : public ChipMachine {
public:
  // pal: the European console, which draws 50 pictures a second.
  // late: ChipRecipe::late.
  SegaMachine(std::shared_ptr<const std::vector<uint8_t>> rom, int kind, bool pal, bool late) : rom_(std::move(rom)), kind_(kind), lines_(pal ? 313 : kLines), clock_(pal ? 3546893.0 : kClock), late_(late) {
    banks_ = std::max<size_t>(1, (rom_->size() + 0x3FFF) >> 14);
    // Codemasters' own cartridges: a checksum and its complement at 7FE6 / 7FE8; banks are named by writing to 0000,
    // 4000 and 8000.
    if (kind_ != kSg && rom_->size() >= 0x8000) {
      const auto& b = *rom_;
      const unsigned sum = b[0x7FE6] | b[0x7FE7] << 8, rest = b[0x7FE8] | b[0x7FE9] << 8;
      codemasters_ = sum && sum + rest == 0x10000;
    }
    power();
  }

  void power() override {
    std::memset(&s, 0, sizeof s);
    s.sp = 0xDFF0, s.im = 1, s.a = 0xFF, s.f = 0xFF;
    s.slot[0] = 0, s.slot[1] = 1, s.slot[2] = codemasters_ ? 0 : 2;
    s.io = 0xFF;
    s.cable[1] = 0x7F, s.cable[2] = 0xFF;
    s.line = late_ ? 1 : 0;  // (the picture's interrupts come at the same moments either way)
    s.psg[0x18] = s.psg[0x19] = s.psg[0x1A] = s.psg[0x1B] = 15, s.psg[0x1D] = 0xFF;
    std::memset(s.sram, 0xFF, sizeof s.sram);
    writes_.clear();
  }

  uint64_t clock() const override { return s.clock; }
  double clocksASecond() const override { return clock_; }
  double clocksAFrame() const override { return double(kLine * lines_); }
  void keep(std::vector<uint8_t>& state) const override {
    state.resize(sizeof s);
    std::memcpy(state.data(), &s, sizeof s);
  }
  void back(const std::vector<uint8_t>& state) override {
    if (state.size() == sizeof s) std::memcpy(&s, state.data(), sizeof s);
    writes_.clear();
  }
  void rest() override {
    s.pc = kRest, s.iff1 = s.iff2 = true, s.halt = true, s.soon = 0;
    s.vdp[1] |= 0x20;  // (the picture's interrupt, which runs the player)
  }
  bool resting() const override { return s.pc == kRest; }
  void still(bool on) override { still_ = on; }
  void sit(int hands, int) override { hands_ = hands; }
  int hands() const override { return hands_; }
  void hold(bool on) override { hold_ = on; }
  bool call(uint32_t function, const uint8_t* r, uint64_t mapper, uint64_t most) override {
    const uint64_t was = mapperNow();
    s.a = r[0], s.f = r[1], s.b = r[2], s.c = r[3], s.d = r[4], s.e = r[5], s.h = r[6], s.l = r[7];
    mapperTo(mapper);
    held_ = hold_;
    s.halt = false;
    push(kRest);
    const uint16_t sp = s.sp;
    s.pc = uint16_t(function);
    const uint64_t until = s.clock + most;
    while (s.clock < until && !s.lost) {
      tracing ? go(s.clock + 1, tracing) : go(s.clock + 1, static_cast<Watch*>(nullptr));
      if (s.pc == kRest && s.sp >= uint16_t(sp + 2)) {
        held_ = false;
        mapperTo(was);
        s.halt = true, s.iff1 = s.iff2 = true;
        return true;
      }
    }
    held_ = false;
    return false;
  }
  void poke(uint16_t address, uint8_t value) override { put(address, value); }
  bool handsPlaces() const override { return true; }
  uint8_t peek(uint16_t address) const override { return const_cast<SegaMachine*>(this)->get(address); }
  int registers() const override { return 8; }
  std::vector<int> named(uint32_t where, int in) const override {
    std::vector<int> all = handed(where, in);
    const size_t bank = where >> 16;
    // (Not the first few places of a bank: many banks have a list of jumps there.)
    if (in < 0 || in > 7 || (where & 0xFFFF) < 0x8010 || bank < 2 || bank >= banks_) return all;
    const auto& rom = *rom_;
    static const uint8_t one[] = {0x3E, 0, 0x06, 0x0E, 0x16, 0x1E, 0x26, 0x2E};
    for (size_t i = 8; i + 3 < std::min<size_t>(rom.size(), 0x8000); ++i) {
      if ((rom[i] != 0xCD && rom[i] != 0xC3) || rom[i + 1] != uint8_t(where) || rom[i + 2] != uint8_t(where >> 8)) continue;
      for (size_t back = 2; back <= 8; ++back) if (rom[i - back] == one[in]) { all.push_back(rom[i - back + 1]); break; }
    }
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    return all;
  }
  std::vector<int> handed(uint32_t where, int in) const override {
    // Two bytes of address after "call" or "jump"; a place in memory follows "write A to".
    const auto& rom = *rom_;
    const uint8_t low = uint8_t(where), high = uint8_t(where >> 8);
    const size_t bank = where >> 16;
    const bool whole = (where & 0xFFFF) < 0x4000 || in < 0 || bank >= banks_;
    const size_t from = whole ? 0 : bank << 14, to = whole ? rom.size() : std::min(rom.size(), from + 0x4000);
    static const uint8_t one[] = {0x3E, 0, 0x06, 0x0E, 0x16, 0x1E, 0x26, 0x2E}, two[] = {0, 0x01, 0x11, 0x21};
    std::vector<int> all;
    // (Sega's games often call their sound with a one-byte RST: "load A, RST 18" asks for song A in Sonic.)
    const bool restart = in >= 0 && in < 8 && (where >> 16) == 0 && (where & 0xFFFF) < 0x40 && !(where & 7);
    for (size_t i = from + 8; i + 3 < to; ++i) {
      const uint8_t op = rom[i];
      if (restart && op == (0xC7 | (where & 0x38)) && rom[i - 2] == one[in]) {
        all.push_back(rom[i - 1]);
        continue;
      }
      if (in < 0 ? !(op == 0x32 && rom[i + 1] == low && rom[i + 2] == high) : !((op == 0xCD || op == 0xC3) && rom[i + 1] == low && rom[i + 2] == high)) continue;
      for (size_t back = 2; back <= (in < 0 ? 2u : 8u); ++back) {
        const uint8_t load = rom[i - back];
        if (in >= 8 ? back >= 3 && in <= 10 && load == two[in - 7] : load == one[std::max(0, in)]) {
          all.push_back(in >= 8 ? rom[i - back + 1] | rom[i - back + 2] << 8 : rom[i - back + 1]);
          break;
        }
      }
    }
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    return all;
  }
  uint32_t twin(uint32_t function) const override {
    const size_t at = function & 0x3FFF, bank = function >> 16, size = std::min<size_t>(32, 0x4000 - at);
    // (The last bank of a cut copy may be short.)
    if (!banked(function) || bank >= banks_ || (bank << 14 | at) + size > rom_->size()) return function;
    for (size_t b = 0; b < bank; ++b) if (!std::memcmp(&(*rom_)[b << 14 | at], &(*rom_)[bank << 14 | at], size)) return uint32_t(b << 16) | (function & 0xFFFF);
    return function;
  }
  std::vector<uint64_t> twins(uint32_t function, uint64_t mapper) override {
    std::vector<uint64_t> all;
    if (!banked(function)) return all;
    const uint32_t first = twin(function);
    const int slot = int((function & 0xFFFF) >> 14);
    for (size_t b = 0; b < banks_ && b < 256; ++b) {
      if (b == function >> 16 || twin(uint32_t(b << 16) | (function & 0xFFFF)) != first) continue;
      all.push_back((mapper & ~(0xFFull << (8 * slot))) | uint64_t(b) << (8 * slot));
    }
    return all;
  }
  uint8_t cartridge(uint32_t where) const override {
    if ((where >> 16) >= 0xFFE) return 0;
    return (*rom_)[((where >> 16) << 14 | (where & 0x3FFF)) % rom_->size()];
  }
  bool lost() const override { return s.lost; }
  std::vector<ChipWrite>& writes() override { return writes_; }

  void run(uint64_t until, Watch* watch) override {
    if (watch) go(until, watch);
    else go(until, static_cast<Watch*>(nullptr));
  }

  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    for (int k = 0x10; k <= 0x1D; ++k) if (k != 0x17) out.push_back({0, uint16_t(k), s.psg[k]});
    return out;
  }
  uint32_t note(const ChipWrite& w, uint8_t* r) const override { return heard(w, r); }
  double height(uint32_t note, bool& fine) const override {
    fine = true;
    const int channel = int(note >> 16), period = int(note & 0x3FF);
    if (channel < 1 || channel > 3 || period == 0) return -1;
    return 69 + 12 * std::log2(clock_ / 32 / period / 440);
  }
  bool silent(const uint8_t* r) const override { return (r[0x18] & 15) == 15 && (r[0x19] & 15) == 15 && (r[0x1A] & 15) == 15 && (r[0x1B] & 15) == 15; }

  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const override;

  // What a write does to the chip as the search sees it; a note when one begins (channel << 16 | period).
  static uint32_t heard(const ChipWrite& w, uint8_t* r) {
    if (w.where >= 0x10 && w.where < 0x20) {
      r[w.where] = w.value;
      return 0;
    }
    if (w.where == 1) {
      r[0x1D] = w.value;
      return 0;
    }
    if (w.where != 0) return 0;
    const uint8_t v = w.value;
    const int reg = v & 0x80 ? (v >> 4) & 7 : r[0x1C] & 7;
    if (v & 0x80) r[0x1C] = uint8_t(reg);
    if (reg & 1) {
      // Loudness: a note begins when a silent channel sounds, or grows much louder at once (a game's own envelope only
      // ever takes it down step by step).
      const int channel = reg >> 1, was = r[0x18 + channel] & 15, now = v & 15;
      r[0x18 + channel] = uint8_t(now);
      // (The noise channel's drums are left out: with only eight sounds, every song's beat would look like every
      // other's, and a new song like the old one going on underneath. They are still in the music, of course.)
      if (now >= 15 || !(was == 15 || was - now >= 4) || channel == 3) return 0;
      return uint32_t(channel + 1) << 16 | uint32_t(periodOf(r, channel));
    }
    if (reg == 6) {
      r[0x16] = v & 7;
      return 0;
    }
    // A tone comes in two bytes, the low part first: the note is the second one (the other channels' notes are kept apart).
    const int channel = reg >> 1;
    if (v & 0x80) {
      r[0x10 + 2 * channel] = v & 15;
      return 0;
    }
    const int before = r[0x20 + 2 * channel] | r[0x21 + 2 * channel] << 8;
    r[0x11 + 2 * channel] = v & 0x3F;
    const int now = periodOf(r, channel);
    r[0x20 + 2 * channel] = uint8_t(now), r[0x21 + 2 * channel] = uint8_t(now >> 8);
    return now != before && (r[0x18 + channel] & 15) < 15 ? uint32_t(channel + 1) << 16 | uint32_t(now) : 0;
  }

private:
  std::shared_ptr<const std::vector<uint8_t>> rom_;
  std::vector<ChipWrite> writes_;
  Core s;
  int kind_;
  const uint64_t lines_;
  const double clock_;
  const bool late_;
  size_t banks_ = 1;
  bool codemasters_ = false;
  bool still_ = false;
  int hands_ = 0;
  bool hold_ = false, held_ = false;  // the banks stay while a function of the recipe runs; one runs now

  bool banked(uint32_t function) const {
    const uint16_t a = uint16_t(function);
    if (kind_ == kSg || a >= 0xC000 || (function >> 16) >= 0xFFE) return false;
    return codemasters_ || a >= 0x400;
  }
  uint64_t mapperNow() const { return uint64_t(s.slot[0]) | uint64_t(s.slot[1]) << 8 | uint64_t(s.slot[2]) << 16 | uint64_t(s.control) << 24; }
  void mapperTo(uint64_t m) { s.slot[0] = uint8_t(m), s.slot[1] = uint8_t(m >> 8), s.slot[2] = uint8_t(m >> 16), s.control = uint8_t(m >> 24); }
  uint32_t functionAt(uint16_t pc) const {
    if (pc >= 0xC000) return 0xFFFu << 16 | pc;
    if (kind_ == kSg || (pc < 0x400 && !codemasters_)) return pc;
    const int slot = pc >> 14;
    if (slot == 2 && (s.control & 8)) return 0xFFEu << 16 | pc;
    return uint32_t(s.slot[slot] % banks_) << 16 | pc;
  }
  void registersTo(uint8_t* r) const { r[0] = s.a, r[1] = s.f, r[2] = s.b, r[3] = s.c, r[4] = s.d, r[5] = s.e, r[6] = s.h, r[7] = s.l; }
  uint16_t ramAt(uint16_t a) const { return uint16_t(0xC000 | (a & (kind_ == kSg ? 0x3FF : 0x1FFF))); }

  uint8_t fromBank(int bank, uint16_t a) const {
    const size_t at = (size_t(bank) % banks_) << 14 | (a & 0x3FFF);
    return at < rom_->size() ? (*rom_)[at] : 0xFF;
  }
  uint8_t get(uint16_t a) {
    if (a >= 0xC000) return s.ram[ramAt(a) & 0x1FFF];
    if (kind_ == kSg) return a < rom_->size() ? (*rom_)[a] : 0xFF;
    if (a < 0x400 && !codemasters_) return (*rom_)[a];
    const int slot = a >> 14;
    if (slot == 2 && (s.control & 8)) return s.sram[((s.control >> 2) & 1) << 14 | (a & 0x3FFF)];
    return fromBank(s.slot[slot], a);
  }
  void put(uint16_t a, uint8_t v) {
    if (a >= 0xC000) {
      s.ram[ramAt(a) & 0x1FFF] = v;
      // Sega's bank registers lie under the last four bytes of RAM's mirror.
      if (a >= 0xFFFC && kind_ != kSg && !codemasters_ && !held_) {
        if (a == 0xFFFC) s.control = v;
        else s.slot[a - 0xFFFD] = v;
      }
      return;
    }
    if (kind_ == kSg) return;
    if (held_ && !(a >= 0x8000 && (s.control & 8))) return;
    if (a >= 0x8000 && (s.control & 8)) {
      s.sram[((s.control >> 2) & 1) << 14 | (a & 0x3FFF)] = v;
      return;
    }
    if (codemasters_) {
      if (a == 0x0000) s.slot[0] = v;
      else if (a == 0x4000) s.slot[1] = v;
      else if (a == 0x8000) s.slot[2] = v;
    } else if (a == 0xA000) {
      s.slot[2] = v;  // (Korean cartridges)
    }
  }

  bool interrupt() const { return ((s.status & 0x80) && (s.vdp[1] & 0x20)) || (s.lineIrq && (s.vdp[0] & 0x10) && kind_ != kSg); }

  void press() {
    // Nobody is there at first; then somebody presses button 1 (Start on the Game Gear), then button 2, now and then.
    const uint64_t frame = s.clock / (kLine * lines_);
    uint8_t pad = 0;
    if (frame > 700 && hands_ != kNobody) {
      const uint64_t t = (frame - 700) % 240;
      if (t < 8) pad = 1;
      else if (t >= 120 && t < 128) pad = 2;
    }
    s.pad = pad;
  }
  void lines() {
    while (s.clock >= s.line0 + kLine) {
      s.line0 += kLine;
      s.line = uint16_t((s.line + 1) % lines_);
      if (s.line <= 192) {
        if (--s.counter < 0) s.counter = s.vdp[10], s.lineIrq = true;
      } else {
        s.counter = s.vdp[10];
      }
      // (Late: a line's interrupt may come right before the picture's, and Spider-Man counts its pictures by that one; the beam's
      // place is seen at 192, and Bartman waits for it.)
      if (s.line == (late_ ? 193 : 192)) s.status |= 0x80, press();
    }
  }

  uint8_t in(uint8_t port) {
    if (kind_ == kGg && port < 7) {
      // Nobody at the other end of the link: lines that listen are up, the others stand as the game put them (Mortal Kombat II
      // looks for that), and the way it was told to work can be read back (Pac-Attack waits for it).
      if (port == 0) return uint8_t((s.pad & 1 ? 0 : 0x80) | 0x40);
      if (port == 1) return uint8_t((s.cable[1] & ~(s.cable[2] & 0x7F)) | (s.cable[2] & 0x7F));
      return port == 4 || port == 6 ? 0xFF : s.cable[port];
    }
    switch (port & 0xC1) {
      case 0x40: return uint8_t(lines_ == kLines ? s.line <= 0xDA ? s.line : s.line - 6 : s.line <= 0xF2 ? s.line : s.line - 57);
      case 0x41: return uint8_t((s.clock - s.line0) * 171 / kLine);
      case 0x80: s.latch = 0; return s.buffer;
      case 0x81: {
        const uint8_t v = uint8_t(s.status | 0x1F);
        s.status = 0, s.lineIrq = false, s.latch = 0;
        return v;
      }
      case 0xC0: {
        const uint8_t pressed = kind_ == kGg ? (s.pad & 2 ? 0x10 : 0) : (s.pad & 1 ? 0x10 : 0) | (s.pad & 2 ? 0x20 : 0);
        return uint8_t(0xFF & ~pressed);
      }
      case 0xC1: {
        // (A Master System sold abroad reads back the TH lines it was told to put out: how games learn where they are.)
        uint8_t v = 0xFF;
        if (!(s.io & 0x02) && !(s.io & 0x20)) v &= 0xBF;
        if (!(s.io & 0x08) && !(s.io & 0x80)) v &= 0x7F;
        return v;
      }
      default: return 0xFF;
    }
  }
  void out(uint8_t port, uint8_t v) {
    if (kind_ == kGg && port < 7) {
      if (port == 6) writes_.push_back({s.clock, 1, v}), s.psg[0x1D] = v;
      else if (port == 5) s.cable[5] = v & 0xF8;
      else if (port && port != 4) s.cable[port] = v;
      return;
    }
    switch (port & 0xC1) {
      case 0x01: s.io = v; return;
      case 0x40: case 0x41:
        writes_.push_back({s.clock, 0, v});
        heard({s.clock, 0, v}, s.psg);
        return;
      case 0x80: s.latch = 0, s.buffer = v; return;
      case 0x81:
        if (!s.latch) {
          s.first = v, s.latch = 1;
        } else {
          s.latch = 0;
          if ((v >> 6) == 2) s.vdp[v & 15] = s.first;
        }
        return;
      default: return;
    }
  }

  void push(uint16_t v) {
    s.sp = uint16_t(s.sp - 2);
    put(uint16_t(s.sp + 1), uint8_t(v >> 8)), put(s.sp, uint8_t(v));
  }

  template <class W> void go(uint64_t until, W* watch) { z80::run(*this, s, until, watch); }
  template <class M, class R, class W> friend void z80::run(M& host, R& s, uint64_t until, W* watch);

public:
  static constexpr uint64_t kZ80Line = kLine;
  static constexpr uint16_t kZ80Rest = kRest;
  bool z80Still() const { return still_; }
  static bool ramHere(uint16_t a) { return a >= 0xC000; }
  uint32_t cartridgeAt(uint16_t a) const { return functionAt(a); }
  static bool soundAt(uint16_t, uint8_t) { return false; }
  static bool soundPort(uint8_t port) { return (port & 0xC0) == 0x40; }
  static uint64_t timeOf(uint64_t clock) { return clock; }
};

// --- The file that comes out ----------------------------------------------------------------------------------------

std::vector<uint8_t> SegaMachine::vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const {
  uint8_t st[0x20] = {};
  const bool gg = kind_ == kGg;
  auto memory = [&](const ChipWrite& w, std::vector<uint8_t>& out) {
    auto chip = [&](uint8_t v) { out.push_back(0x50), out.push_back(v); };
    if (w.where == 0) {
      chip(w.value);
    } else if (w.where == 1) {
      if (gg) out.push_back(0x4F), out.push_back(w.value);
    } else if (w.where >= 0x10 && w.where < 0x20) {
      // The chip as it stood: put in all at once when the last of it is known.
      st[w.where] = w.value;
      if (w.where == 0x1D) {
        for (int c = 0; c < 3; ++c) {
          chip(uint8_t(0x80 | c << 5 | (st[0x10 + 2 * c] & 15))), chip(uint8_t(st[0x11 + 2 * c] & 0x3F));
          chip(uint8_t(0x90 | c << 5 | (st[0x18 + c] & 15)));
        }
        chip(uint8_t(0xE0 | (st[0x16] & 7))), chip(uint8_t(0xF0 | (st[0x1B] & 15)));
        if (gg) out.push_back(0x4F), out.push_back(st[0x1D]);
      }
    }
    return true;
  };
  auto out = vgmOf(standing, writes, from, until, loop, clock_, 0x0C, uint32_t(clock_), 0x50, memory);
  // How its noise is made: the Sega chip's taps and width, or the TI chip's in the SG-1000.
  const unsigned taps = kind_ == kSg ? 0x0003 : 0x0009;
  out[0x28] = uint8_t(taps), out[0x29] = uint8_t(taps >> 8), out[0x2A] = kind_ == kSg ? 15 : 16, out[0x2B] = 0;
  return out;
}

} // namespace

std::unique_ptr<ChipMachine> segaMasterSystem(std::shared_ptr<const std::vector<uint8_t>> rom, int kind, bool pal, bool late) {
  if (!rom || rom->size() < 0x2000 || rom->size() > (8 << 20)) return nullptr;
  return std::make_unique<SegaMachine>(std::move(rom), kind, pal, late);
}

} // namespace gamemusic
