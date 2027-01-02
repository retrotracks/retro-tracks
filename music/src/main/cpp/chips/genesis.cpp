// A Sega Genesis / Mega Drive without picture, for watching what a game does with its sound chips (watch.h). Which of its
// two processors plays the music is found out first, by listening for a while (Z80 when it starts most of the notes):
//   the 68000: its calls, its 64 KB of RAM (0xFF0000 + the address the search sees) and its writes to the sound chips or
//   into the Z80's memory, where many games' sound programs take their orders; the Z80 runs beside it untouched;
//   the Z80: its calls, its 8 KB of RAM (the address the search sees), its writes to the chips; the 68000 runs the game
//   beside it unwatched, and stands still while the Z80 rests or is called by hand.
// The Z80 (z80.h) runs line by line behind the 68000. Of the video chip only its interrupts, its counters and the way it
// takes commands are kept; of the pads, a player who now and then presses Start.
//
// With a 32X in it (mode 8): mars.h, which answers for the cartridge slot from then on.
//
// Writes to the chips (`where`): 0x1000 | register (the YM2612's first half), 0x1100 | register (its second half),
// 0x1200 the SN76489 (the byte sent). standing(): below 64 the chips as the search sees them (note()); 0x2000 | half <<
// 8 | register the YM2612's registers and 0x2210 + k the SN76489's, for the file. As the search sees them:
//   r[ch] block and the F-number's top, r[0x06 + ch] its low byte (channels 0 to 5); r[0x0C + half] the top part that
//   waits for its low byte; r[0x0F] the sixth channel plays samples; r[0x10..0x25] the SN76489 as on the Master System;
//   r[0x26 + ch] which of the channel's operators are keyed on.
#include "mars.h"
#include "watch.h"
#include "z80.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>

namespace gamemusic {

namespace {

constexpr double kClockPal = 53203424.0 / 7;
constexpr double kClock = 53693175.0 / 7;   // the 68000's: the machine's clock
constexpr double kZClock = 53693175.0 / 15; // the Z80's and the SN76489's
constexpr uint32_t kFm = 7670454;           // the YM2612's, as the file names it
constexpr uint64_t kLines = 262;
constexpr uint32_t kRest = 0xFFFFFE;        // (odd: no program runs there)
inline uint64_t lineStart(uint64_t n) { return n * 3420 / 7; }

enum : uint16_t { fC = 1, fV = 2, fZ = 4, fN = 8, fX = 16, fS = 0x2000 };

inline uint32_t maskOf(int sz) { return sz == 0 ? 0xFFu : sz == 1 ? 0xFFFFu : 0xFFFFFFFFu; }
inline uint32_t msbOf(int sz) { return sz == 0 ? 0x80u : sz == 1 ? 0x8000u : 0x80000000u; }

int periodOf(const uint8_t* r, int channel) { return (r[0x11 + 2 * channel] & 0x3F) << 4 | (r[0x10 + 2 * channel] & 15); }

// The SN76489 as the search sees it (as on the Master System, its notes on channels 7 to 9; the noise left out).
uint32_t psgNote(uint8_t v, uint8_t* r) {
  const int reg = v & 0x80 ? (v >> 4) & 7 : r[0x1C] & 7;
  if (v & 0x80) r[0x1C] = uint8_t(reg);
  if (reg & 1) {
    const int channel = reg >> 1, was = r[0x18 + channel] & 15, now = v & 15;
    r[0x18 + channel] = uint8_t(now);
    if (now >= 15 || !(was == 15 || was - now >= 4) || channel == 3) return 0;
    return uint32_t(channel + 7) << 16 | uint32_t(periodOf(r, channel));
  }
  if (reg == 6) {
    r[0x16] = v & 7;
    return 0;
  }
  const int channel = reg >> 1;
  if (v & 0x80) {
    r[0x10 + 2 * channel] = v & 15;
    return 0;
  }
  const int before = r[0x20 + 2 * channel] | r[0x21 + 2 * channel] << 8;
  r[0x11 + 2 * channel] = v & 0x3F;
  const int now = periodOf(r, channel);
  r[0x20 + 2 * channel] = uint8_t(now), r[0x21 + 2 * channel] = uint8_t(now >> 8);
  return now != before && (r[0x18 + channel] & 15) < 15 ? uint32_t(channel + 7) << 16 | uint32_t(now) : 0;
}

struct Z80Regs {
  uint8_t a, f, b, c, d, e, h, l;
  uint8_t a2, f2, b2, c2, d2, e2, h2, l2;
  uint16_t ix, iy, pc, sp;
  uint8_t i, r, im;
  bool iff1, iff2, halt, lost;
  uint8_t soon;
  uint64_t clock;  // 3,579,545 a second
  uint64_t line0;  // when its present line began
};

struct State {
  // The 68000.
  uint32_t d[8], a[8], pc, other;  // other: the stack pointer not in use
  uint16_t sr;
  bool stopped, lost;
  uint64_t clock, lines;           // lines: how many have begun since it was switched on
  // The video chip.
  uint8_t vdp[32];
  uint8_t code;
  bool pending, fill, vint, hint, zint, vblank;
  int hcount, asked;
  // The sound chips.
  uint8_t ym[2][256], latch[2], dac, ymStatus, keys[6];
  uint64_t timerA, timerB;         // when they run out next; 0 = stopped
  uint8_t psg[0x40];
  // The Z80 and its bus.
  Z80Regs z;
  bool busreq, reset;
  uint16_t bank;
  // The pads, the cartridge.
  uint8_t ioData[3], ioCtrl[3], pad, sramOn, banks[8];
  uint8_t ram[0x10000], zram[0x2000], sram[0x10000];
  // Acclaim's memory for scores: its two wires (the console's end and its own), and how far a byte has come.
  struct { bool on, clock, wire, says, busy, asked, reads; uint8_t bits, byte, stage; uint16_t at; } save;
};

class Genesis;

// The Z80's side of the machine, as z80.h needs it.
struct ZHost {
  Genesis& g;
  uint32_t& wild;
  static constexpr uint64_t kZ80Line = 228;
  static constexpr uint16_t kZ80Rest = 0xFFFF;
  uint8_t get(uint16_t a);
  void put(uint16_t a, uint8_t v);
  uint8_t in(uint8_t) { return 0xFF; }
  void out(uint8_t, uint8_t) {}
  void push(uint16_t v);
  uint32_t functionAt(uint16_t pc) const { return pc; }
  static bool ramHere(uint16_t a) { return a < 0x4000; }
  static uint16_t ramAt(uint16_t a) { return a & 0x1FFF; }
  uint32_t cartridgeAt(uint16_t a) const;
  bool soundAt(uint16_t a, uint8_t v) const;
  static bool soundPort(uint8_t) { return false; }
  static uint64_t timeOf(uint64_t clock) { return clock * 15 / 7; }
  void registersTo(uint8_t* r) const;
  uint64_t mapperNow() const { return 0; }
  bool interrupt() const;
  void lines();
  bool z80Still() const;
};

class Genesis final : public ChipMachine {
public:
  // mode: 0 = by listening first, 1 = the 68000 is watched, 2 = the Z80; and 4: a European console (50 pictures a second),
  // which cartridges for Europe only ask for before they begin; and 8: with a 32X; and 16: the finer points of the console,
  // for games that never sound without them (ChipRecipe::late): what no 68000 knows (lines A and F, and other instructions
  // there are none of) calls the program's own function for it, by which some games do their work and others are guarded;
  // boards with a memory for scores that is asked bit by bit (Acclaim's), without which they stop; programs written for the
  // Mega-CD's memory; a Japanese console for what was not sold in America; the picture's interrupt a moment after its mark
  // is seen (Pac-Man 2 waits for the mark); and somebody with every button at hand.
  explicit Genesis(std::shared_ptr<const std::vector<uint8_t>> rom, int mode = 0)
      : rom_(std::move(rom)), late_(mode & 16), pal_(mode & 4), lines_(mode & 4 ? 313 : kLines), clock_(mode & 4 ? kClockPal : kClock) {
    if (mode & 8) mars_ = std::make_unique<Mars>(rom_, writes_, pal_);
    mode &= 3;
    const auto& b = *rom_;
    big_ = b.size() > 0x400000;
    // Where it was sold: what the version register says (abroad / at home).
    bool japan = false, abroad = false, america = false;
    if (b.size() >= 0x200) {
      for (int i = 0x1F0; i < 0x1F3; ++i) {
        const char c = char(b[size_t(i)]);
        japan = japan || c == 'J', abroad = abroad || c == 'U' || c == 'E', america = america || c == 'U';
      }
      if (!japan && !abroad) {
        const char c = char(b[0x1F0]);
        const int bits = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 4;
        japan = (bits & 1) && !(bits & 12), abroad = !japan;
      }
      // Its own memory for saved games, where the head names it.
      if (b[0x1B0] == 'R' && b[0x1B1] == 'A') {
        auto be32 = [&](size_t at) { return uint32_t(b[at] << 24 | b[at + 1] << 16 | b[at + 2] << 8 | b[at + 3]); };
        const uint32_t from = be32(0x1B4), to = be32(0x1B8);
        if (from < to && to - from < 0x20000 && from >= 0x100000) sramStart_ = from & ~1u, sramEnd_ = to | 1u, sramOver_ = from < b.size() && !(mars_ && b[0x1B2] == 0xE8);  // (E8: a memory chip on two wires, always there)
      }
    }
    version_ = pal_ ? 0xE0 : late_ && japan && !america ? 0x20 : abroad || !japan ? 0xA0 : 0x20;
    if (late_ && b.size() >= 0x200) {
      const std::string number(b.begin() + 0x180, b.begin() + 0x18E);
      for (const char* it : {"81406", "081276", "081586", "81476", "81576"}) if (number.find(it) != std::string::npos) board_ = number.find("81476") != std::string::npos || number.find("81576") != std::string::npos ? 2 : 1;
      const uint32_t start = uint32_t(b[4] << 24 | b[5] << 16 | b[6] << 8 | b[7]);
      if (b.size() <= 0x40000 && start >= 0x200000 && start < 0x240000) board_ = 3;
      if (number.find("4076") != std::string::npos) board_ = 4;
      // (A memory for saved games the head says nothing of: Buck Rogers.)
      if (!board_ && !sramEnd_ && !mars_ && b.size() <= 0x200000) sramStart_ = 0x200000, sramEnd_ = 0x20FFFF;
    }
    power();
    zWatch_ = mode == 2 || (mode == 0 && z80Plays());
  }

  void power() override {
    std::memset(&s, 0, sizeof s);
    if (mars_) mars_->power();
    s.sr = 0x2700;
    s.a[7] = read32(0), s.pc = read32(4) & 0xFFFFFF;
    s.reset = true;
    s.ioData[0] = s.ioData[1] = s.ioData[2] = 0x7F;
    for (int i = 0; i < 8; ++i) s.banks[i] = uint8_t(i);
    s.psg[0x18] = s.psg[0x19] = s.psg[0x1A] = s.psg[0x1B] = 15;
    // (After a reset the YM2612's voices are heard on both sides: some games never say so themselves.)
    for (auto& half : s.ym) for (int c = 0; c < 3; ++c) half[0xB4 + c] = 0xC0;
    std::memset(s.sram, 0xFF, sizeof s.sram);
    s.save.says = true;
    if (board_ == 3 && cd_.empty()) cd_.resize(0x40000);
    if (board_ == 3) std::copy(rom_->begin(), rom_->end(), cd_.begin());
    s.hcount = 0;
    writes_.clear();
    keys68_ = keysZ_ = 0;
  }

  uint64_t clock() const override { return s.clock; }
  double clocksASecond() const override { return clock_; }
  double clocksAFrame() const override { return 3420.0 * double(lines_) / 7; }
  void keep(std::vector<uint8_t>& state) const override {
    state.resize(sizeof s + (mars_ ? mars_->stateSize() : cd_.size()));
    std::memcpy(state.data(), &s, sizeof s);
    if (mars_) mars_->keep(state.data() + sizeof s);
    else std::copy(cd_.begin(), cd_.end(), state.begin() + sizeof s);
  }
  void back(const std::vector<uint8_t>& state) override {
    if (state.size() == sizeof s + (mars_ ? mars_->stateSize() : cd_.size())) {
      std::memcpy(&s, state.data(), sizeof s);
      if (mars_) mars_->back(state.data() + sizeof s);
      else std::copy(state.begin() + sizeof s, state.end(), cd_.begin());
    }
    writes_.clear();
  }
  void rest() override {
    if (zWatch_) {
      // The game stands still; the Z80 waits for its interrupt, free of the 68000.
      s.pc = kRest, s.stopped = false;
      setSR(fS | 0x0700);
      s.busreq = s.reset = false;
      s.z.pc = ZHost::kZ80Rest, s.z.iff1 = s.z.iff2 = true, s.z.halt = true, s.z.soon = 0;
      return;
    }
    s.pc = kRest, s.stopped = false;
    setSR(fS);
    s.vdp[1] |= 0x20;  // (the picture's interrupt, which runs the player)
  }
  int mode() const { return zWatch_ ? 2 : 1; }
  std::string told() const {
    char text[80];
    std::snprintf(text, sizeof text, "68000 %06X sr %04X%s, ", s.pc, s.sr, s.lost ? " LOST" : "");
    return text + (mars_ ? mars_->told() : std::string());
  }
  bool resting() const override { return zWatch_ ? s.z.pc == ZHost::kZ80Rest : s.pc == kRest; }
  void still(bool on) override { still_ = on; }
  void sit(int hands, int) override { hands_ = hands; }
  int hands() const override { return hands_; }
  bool arrive(uint32_t function, uint64_t most) override {
    if (zWatch_) return false;
    for (const uint64_t until = s.clock + most; s.clock < until && !s.lost;) {
      if (functionAt(s.pc) == function) return s.a[7] += 4, true;
      run(s.clock + 1, nullptr);
    }
    return false;
  }
  bool call(uint32_t function, const uint8_t* r, uint64_t highs, uint64_t most) override {
    if (zWatch_) return callZ(function, r, most);
    const uint32_t before = s.a[7], five = s.a[5];
    // (A5 as the program sets it before it calls: ChipMachine::Stored::base.)
    const bool based = highs >> 59 & 1;
    if (based) s.a[5] = uint32_t(r[4]) << 24 | uint32_t(r[5]) << 16 | uint32_t(r[6]) << 8 | r[7];
    if (highs >> 57 & 1) {
      // (A C function: what it is given lies on the stack, eight bytes of it.)
      s.a[7] -= 8;
      for (uint32_t i = 0; i < 8; ++i) s.ram[(s.a[7] + i) & 0xFFFF] = r[i];
    } else {
      for (int i = 0; i < 8; ++i) s.d[i] = (s.d[i] & 0xFFFF0000u) | r[i] | (highs >> 56 & 1 && i < 7 ? uint32_t(highs >> (8 * i) & 0xFF) << 8 : 0);
    }
    s.stopped = false;
    cyc = 0;
    push32(kRest);
    s.clock += cyc;
    const uint32_t sp = s.a[7];
    s.pc = function & 0xFFFFFF;
    const uint64_t until = s.clock + most;
    while (s.clock < until && !s.lost) {
      run(s.clock + 1, tracing);
      if (s.pc == kRest && s.a[7] >= sp + 4) return s.a[7] = before, s.a[5] = based ? five : s.a[5], true;
    }
    return false;
  }
  // (The 68000's: the whole address, the first long word on the stack.)
  void place(uint8_t* registers, int in, int number) const override {
    if (zWatch_) return ChipMachine::place(registers, in, number);
    for (int i = 0; i < 4; ++i) registers[i] = uint8_t(uint32_t(number) >> (8 * (3 - i)));
  }
  bool stored(Stored& out) const override;
  void poke(uint16_t address, uint8_t value) override {
    if (zWatch_) s.zram[address & 0x1FFF] = value;
    else s.ram[address] = value;
  }
  uint8_t peek(uint16_t address) const override { return zWatch_ ? s.zram[address & 0x1FFF] : s.ram[address]; }
  int registers() const override { return 8; }
  std::vector<int> handed(uint32_t where, int in) const override;
  uint32_t twin(uint32_t function) const override { return function; }
  std::vector<uint64_t> twins(uint32_t, uint64_t) override { return {}; }
  uint8_t cartridge(uint32_t where) const override { return (*rom_)[where % rom_->size()]; }
  bool wideTables() const override { return mode() != 2; }
  // GEMS, the sound program of Sega of America, used by most studios there: the Z80 does everything by itself. The 68000 puts
  // orders into a ring of 64 bytes (FF, which order, its bytes) and moves the end of it on (36; the Z80's own place in it is 37).
  // Order 0B told it where in the cartridge its instruments and songs lie; the songs begin with a table of their distances.
  bool tells() const override { return tells_; }
  bool mailbox(Mailbox& box) const override {
    const uint8_t* z = s.zram;
    if (z[0] != 0xF3 || z[1] != 0xED || z[2] != 0x56 || z[3] != 0x31) return false;
    uint32_t ring = 0, places = 0;
    for (uint32_t a = 0x40; a < 0x1F00; ++a) {
      // Takes a byte: ld a,(37); cp b; jr z; ld b,0; ld c,a; ld hl,ring.
      if (!ring && z[a] == 0x3A && z[a + 1] == 0x37 && !z[a + 2] && z[a + 3] == 0xB8 && z[a + 4] == 0x28 && z[a + 6] == 0x06 && !z[a + 7] && z[a + 8] == 0x4F && z[a + 9] == 0x21) ring = z[a + 10] | z[a + 11] << 8;
      // Order 0B: ld hl,places; ld b,12; call; ld (hl),a; inc hl; djnz.
      if (!places && z[a] == 0x21 && z[a + 3] == 0x06 && z[a + 4] == 0x0C && z[a + 5] == 0xCD && z[a + 8] == 0x77 && z[a + 9] == 0x23 && z[a + 10] == 0x10) places = z[a + 1] | z[a + 2] << 8;
    }
    if (!ring || !places || ring + 64 > 0x2000 || places + 12 > 0x2000) return false;
    const auto& rom = *rom_;
    const uint32_t list = inRom(z[places + 6] | z[places + 7] << 8 | uint32_t(z[places + 8]) << 16);
    if (!list || list + 2 >= rom.size()) return false;
    const uint32_t first = rom[list] | rom[list + 1] << 8;
    if (first < 2 || first & 1 || first > 1024 || list + first >= rom.size()) return false;
    box.place = 0xA00000 | ring, box.list = list, box.voices.clear();
    std::set<uint32_t> known;
    for (uint32_t n = 0; n < std::min(first / 2, 256u); ++n) {
      const uint32_t at = list + (rom[list + 2 * n] | rom[list + 2 * n + 1] << 8);
      if (at >= rom.size() || rom[at] > 16) return false;
      box.voices.push_back(known.insert(at).second ? rom[at] : 0);  // (the same song under a second number: once is enough)
    }
    return true;
  }
  void order(uint32_t place, int number) override {
    s.busreq = s.reset = false;
    // Stop everything: order 16, where it is known (cp 16; jp z), else 12 (stop a song) with FF for all of them. Begin one: 10.
    static const uint8_t stop[] = {0xFE, 0x16, 0xCA};
    const bool knows = std::search(s.zram, s.zram + 0x1F00, stop, stop + 3) != s.zram + 0x1F00;
    std::vector<int> bytes = {0xFF, knows ? 0x16 : 0x12};
    if (!knows) bytes.push_back(0xFF);
    bytes.insert(bytes.end(), {0xFF, 0x10, number});
    for (const int v : bytes) {
      s.zram[((place & 0x1FFF) + (s.zram[0x36] & 63)) & 0x1FFF] = uint8_t(v);
      s.zram[0x36] = (s.zram[0x36] + 1) & 63;
    }
  }
  bool lost() const override { return s.lost; }
  void whole(bool on) override { if (mars_) mars_->loud = on; }
  std::vector<ChipWrite>& writes() override { return writes_; }

  void run(uint64_t until, Watch* watch) override {
    watch_ = watch, see_ = zWatch_ ? nullptr : watch;
    go(until);
    syncZ(s.clock);
    watch_ = see_ = nullptr;
  }

  std::vector<ChipWrite> standing() const override;
  uint32_t note(const ChipWrite& w, uint8_t* r) const override;
  bool chip(const ChipWrite& w) const override { return w.where >= 0x1000 && w.where <= 0x1200; }
  double height(uint32_t note, bool& fine) const override {
    fine = true;
    const int ch = int(note >> 16), p = int(note & 0xFFFF);
    if (ch >= 1 && ch <= 6) {
      const int block = (p >> 11) & 7, fnum = p & 0x7FF;
      if (!fnum) return -1;
      return 69 + 12 * std::log2(fnum * std::ldexp(1.0, block) * (clock_ / 144) / double(1 << 21) / 440);
    }
    if (ch >= 7 && ch <= 9) {
      const int period = p & 0x3FF;
      return period ? 69 + 12 * std::log2(kZClock / 32 / period / 440) : -1;
    }
    return -1;
  }
  void heard(const ChipWrite& w) override {
    if (w.where == 0x1200) {
      psgNote(w.value, s.psg);
    } else if (w.where >= 0x1000 && w.where < 0x1200) {
      const int half = (w.where >> 8) & 1, reg = w.where & 0xFF;
      s.ym[half][reg] = w.value;
      if (!half && reg == 0x28 && (w.value & 3) != 3) s.keys[(w.value & 4 ? 3 : 0) + (w.value & 3)] = uint8_t(w.value >> 4);
    }
  }
  bool silent(const uint8_t* r) const override {
    for (int ch = 0; ch < 6; ++ch) if (r[0x26 + ch]) return false;
    return (r[0x18] & 15) == 15 && (r[0x19] & 15) == 15 && (r[0x1A] & 15) == 15 && (r[0x1B] & 15) == 15;
  }
  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const override;

  // --- The Z80's side (ZHost) ----------------------------------------------------------------------------------------
  State s;
  uint8_t zRead(uint16_t a) {
    if (a < 0x4000) return s.zram[a & 0x1FFF];
    if (a < 0x6000) return ymStatus(zTime());
    if (a < 0x8000) return 0xFF;
    return read8(uint32_t(s.bank) << 15 | (a & 0x7FFF));
  }
  void zWrite(uint16_t a, uint8_t v) {
    fromZ_ = true;
    zPut(a, v);
    fromZ_ = false;
  }
  void zPut(uint16_t a, uint8_t v) {
    if (a < 0x4000) {
      s.zram[a & 0x1FFF] = v;
    } else if (a < 0x6000) {
      ym(a & 2 ? 1 : 0, a & 1, v, zTime());
    } else if (a < 0x6100) {
      s.bank = uint16_t(((s.bank >> 1) | (v & 1) << 8) & 0x1FF);
    } else if (a >= 0x7F10 && a < 0x7F18) {
      if (a & 1) psg(v, zTime());
    } else if (a >= 0x8000) {
      write8(uint32_t(s.bank) << 15 | (a & 0x7FFF), v);
    }
  }

private:
  std::shared_ptr<const std::vector<uint8_t>> rom_;
  std::unique_ptr<Mars> mars_;  // the 32X, where there is one
  std::vector<ChipWrite> writes_;
  Watch* watch_ = nullptr;  // the one given to run()
  Watch* see_ = nullptr;    // the 68000's (none when the Z80 is watched)
  bool still_ = false, big_ = false, sramOver_ = false, zWatch_ = false, fromZ_ = false;
  int hands_ = 0;
  const bool late_;         // the finer points
  int board_ = 0;           // 1 and 2: Acclaim's, whose memory for scores is asked bit by bit (2: a bigger one); 3: in the Mega-CD's memory; 4: Sega's small one
  std::vector<uint8_t> cd_;
  uint32_t wrong_ = 0;      // instructions there are none of
  uint32_t spare_ = 0;  // (what the Z80 reads counts only when it is the one watched)
  bool tells_ = false;  // the 68000 put something into the Z80's RAM
  std::map<uint16_t, std::set<uint8_t>> told_;  // what the 68000 wrote into the Z80's RAM while it ran (more than 16: no number)
  uint64_t keys68_ = 0, keysZ_ = 0;  // notes begun by each, four to a key, one to a volume of the SN76489
  uint32_t sramStart_ = 0, sramEnd_ = 0;
  uint8_t version_ = 0xA0;
  const bool pal_;
  const uint64_t lines_;
  const double clock_;
  uint64_t cyc = 0;    // the present instruction's clocks
  uint32_t opAt_ = 0;  // where it began

  uint64_t zTime() const { return s.z.clock * 15 / 7; }

  // --- The Z80 beside it ---------------------------------------------------------------------------------------------
  void syncZ(uint64_t when) {
    const uint64_t target = when * 7 / 15;
    auto& z = s.z;
    if (target <= z.clock) return;
    if (s.busreq || s.reset || z.lost) {
      z.clock = target, z.line0 = target - target % 228;
      return;
    }
    ZHost host{*this, zWatch_ ? wild : spare_};
    z80::run(host, z, target, zWatch_ ? watch_ : tracingOther);
  }
  bool callZ(uint32_t function, const uint8_t* r, uint64_t most) {
    auto& z = s.z;
    z.a = r[0], z.f = r[1], z.b = r[2], z.c = r[3], z.d = r[4], z.e = r[5], z.h = r[6], z.l = r[7];
    z.halt = false;
    s.busreq = s.reset = false;
    ZHost host{*this, zWatch_ ? wild : spare_};
    host.push(ZHost::kZ80Rest);
    const uint16_t sp = z.sp;
    z.pc = uint16_t(function);
    const uint64_t until = z.clock + most * 7 / 15;
    bool back = false;
    while (z.clock < until && !z.lost) {
      z80::run(host, z, z.clock + 1, tracing);
      if (z.pc == ZHost::kZ80Rest && z.sp >= uint16_t(sp + 2)) {
        z.halt = true, z.iff1 = z.iff2 = true;
        back = true;
        break;
      }
    }
    // (The 68000 stood still meanwhile.)
    s.clock = std::max(s.clock, zTime());
    return back;
  }
  // Whether the Z80 begins most of the notes, from power on for half a minute (once for each cartridge).
  bool z80Plays() const {
    uint64_t print = rom_->size() * 2 + pal_;
    for (size_t i = 0; i < rom_->size(); i += 4093) print = (print ^ (*rom_)[i]) * 0x100000001B3ull;
    static std::mutex lock;
    static std::map<uint64_t, bool> known;
    {
      std::lock_guard guard(lock);
      if (auto k = known.find(print); k != known.end()) return k->second;
    }
    auto probe = std::make_unique<Genesis>(rom_, pal_ ? 5 : 1);
    for (int second = 0; second < 30 && !probe->s.lost; ++second) {
      probe->writes_.clear();
      probe->run(probe->s.clock + uint64_t(clock_), nullptr);
    }
    const bool z = probe->keysZ_ > probe->keys68_;
    std::lock_guard guard(lock);
    known[print] = z;
    return z;
  }
  void bus(bool request, bool reset) {
    syncZ(s.clock);
    const bool held = s.reset;
    s.busreq = request, s.reset = reset;
    if (held && !reset) {
      // Out of its reset: from the beginning.
      const uint64_t clock = s.z.clock, line0 = s.z.line0;
      std::memset(&s.z, 0, sizeof s.z);
      s.z.clock = clock, s.z.line0 = line0, s.z.sp = 0xFFFF, s.z.a = s.z.f = 0xFF;
    }
  }

  // --- The sound chips -----------------------------------------------------------------------------------------------
  uint64_t periodA() const { return uint64_t(1024 - ((s.ym[0][0x24] << 2) | (s.ym[0][0x25] & 3))) * 144; }
  uint64_t periodB() const { return uint64_t(256 - s.ym[0][0x26]) * 16 * 144; }
  std::vector<double> chipTimers() const override {
    std::vector<double> v;
    if ((s.ym[0][0x27] & 5) == 5) v.push_back(double(periodA()));
    if ((s.ym[0][0x27] & 10) == 10) v.push_back(double(periodB()));
    return v;
  }
  void timers(uint64_t t) {
    const uint8_t control = s.ym[0][0x27];
    if (s.timerA && t >= s.timerA) {
      const uint64_t p = periodA();
      s.timerA += ((t - s.timerA) / p + 1) * p;
      if (control & 4) s.ymStatus |= 1;
    }
    if (s.timerB && t >= s.timerB) {
      const uint64_t p = periodB();
      s.timerB += ((t - s.timerB) / p + 1) * p;
      if (control & 8) s.ymStatus |= 2;
    }
  }
  uint8_t ymStatus(uint64_t t) {
    timers(t);
    return s.ymStatus & 3;
  }
  void ym(int half, bool data, uint8_t v, uint64_t t) {
    if (!data) {
      s.latch[half] = v;
      return;
    }
    const uint8_t reg = s.latch[half], old = s.ym[half][reg];
    s.ym[half][reg] = v;
    if (half == 0) {
      if (reg >= 0x24 && reg <= 0x26) return;  // (its timers: nothing that is heard)
      if (reg == 0x27) {
        timers(t);
        if ((v & 1) && !(old & 1)) s.timerA = t + periodA();
        else if (!(v & 1)) s.timerA = 0;
        if ((v & 2) && !(old & 2)) s.timerB = t + periodB();
        else if (!(v & 2)) s.timerB = 0;
        if (v & 0x10) s.ymStatus &= ~1;
        if (v & 0x20) s.ymStatus &= ~2;
        if ((v & 0xC0) == (old & 0xC0)) return;
      }
      if (reg == 0x2A) {
        if (v == s.dac) return;  // (a sample that stays where it was: thousands of them)
        s.dac = v;
      }
      if (reg == 0x2B && v == old) return;  // (some set it again with every sample)
      if (reg == 0x28 && (v & 3) != 3) {
        s.keys[(v & 4 ? 3 : 0) + (v & 3)] = uint8_t(v >> 4);
        if (v >> 4) (fromZ_ ? keysZ_ : keys68_) += 4;
      }
    }
    writes_.push_back({t, uint16_t(0x1000 | half << 8 | reg), v});
  }
  void psg(uint8_t v, uint64_t t) {
    writes_.push_back({t, 0x1200, v});
    if ((v & 0x90) == 0x90 && (v & 15) < 15) ++(fromZ_ ? keysZ_ : keys68_);
    psgNote(v, s.psg);
  }

  // --- The video chip and the pads -----------------------------------------------------------------------------------
  uint16_t status() const {
    uint16_t v = uint16_t(0x3600 | pal_);
    if (s.vint) v |= 0x80;
    if (s.vblank || !(s.vdp[1] & 0x40)) v |= 0x08;
    if (s.clock - lineStart(s.lines) > 400) v |= 0x04;
    return v;
  }
  uint16_t vdpRead(uint32_t a) {
    switch (a & 0x1C) {
      case 0x00: s.pending = false; return 0;
      case 0x04: s.pending = false; return status();
      default: {
        const int line = int(s.lines % lines_), v = pal_ ? line > 0x102 ? line - 0x103 + 0x1CA : line : line > 0xEA ? line - 6 : line;
        const int h = int((s.clock - lineStart(s.lines)) * 0xE4 / 489);
        return uint16_t((v & 0xFF) << 8 | (h & 0xFF));
      }
    }
  }
  void vdpWrite(uint32_t a, uint16_t v) {
    if (!(a & 4)) {
      s.pending = false, s.fill = false;
      return;
    }
    if (s.pending) {
      s.pending = false;
      s.code = uint8_t((s.code & 3) | ((v >> 2) & 0x3C));
      if ((s.code & 0x20) && (s.vdp[1] & 0x10) && (s.vdp[23] >> 6) == 2) s.fill = true;
    } else if ((v & 0xC000) == 0x8000) {
      s.vdp[(v >> 8) & 0x1F] = uint8_t(v);
    } else {
      s.code = uint8_t((s.code & 0x3C) | (v >> 14)), s.pending = true;
    }
  }
  uint8_t padRead(int port) const {
    const uint8_t ctrl = s.ioCtrl[port], out = s.ioData[port];
    const bool th = (ctrl & 0x40) ? (out & 0x40) != 0 : true;
    const uint8_t b = port == 0 ? s.pad : 0;  // up down left right B C A Start
    const uint8_t v = th ? uint8_t(0x40 | (~b & 0x3F)) : uint8_t((~(b >> 2) & 0x30) | (~b & 0x03));
    return uint8_t((out & ctrl & 0xFF) | (v & ~ctrl & 0x7F) | (out & 0x80));
  }
  uint8_t ioRead(uint32_t a) const {
    switch ((a & 0x1F) >> 1) {
      case 0: return version_;
      case 1: return padRead(0);
      case 2: return padRead(1);
      case 3: return padRead(2);
      case 4: return s.ioCtrl[0];
      case 5: return s.ioCtrl[1];
      case 6: return s.ioCtrl[2];
      default: return 0;
    }
  }
  // A memory on two wires (I2C, 24C02 and its bigger sisters): begins when the data wire falls while the clock stands high,
  // ends when it rises; a bit goes with each rise of the clock, and every ninth is the answer "heard".
  void saveWires(bool clock, bool wire) {
    auto& e = s.save;
    if (e.clock && clock && e.wire != wire) {
      e.busy = !wire, e.bits = e.byte = e.stage = 0, e.says = true, e.asked = e.reads = false;
    } else if (e.busy && clock && !e.clock) {
      if (e.bits < 8) {
        if (!e.reads) e.byte = uint8_t(e.byte << 1 | (wire && e.says));
        ++e.bits;
      } else if (e.reads) {
        if (wire) e.busy = false, e.says = true;  // (no more)
        else ++e.at;
      }
    } else if (e.busy && !clock && e.clock) {
      if (e.bits == 8 && !e.asked) {
        e.asked = true;
        if (e.reads) {
          e.says = true;  // (the console answers)
        } else {
          e.says = false;
          if (e.stage == 0 && board_ == 4) {  // (24C01, Sega's: the place at once)
            e.at = e.byte >> 1, e.stage = e.byte & 1 ? 9 : 3;
          } else if (e.stage == 0) {
            if ((e.byte & 0xF0) != 0xA0) { e.busy = false, e.says = true; }
            else if (e.byte & 1) e.stage = 9;
            else e.stage = 1, e.at = uint16_t(board_ == 2 ? 0 : (e.byte >> 1 & 7) << 8);
          } else if (e.stage == 1 && board_ == 2) e.at = uint16_t((e.byte & 0x1F) << 8), e.stage = 2;
          else if (e.stage <= 2) e.at = uint16_t((e.at & 0xFF00) | e.byte), e.stage = 3;
          else s.sram[e.at] = e.byte, e.at = uint16_t((e.at & ~31) | ((e.at + 1) & 31));
        }
      } else if (e.bits == 8) {
        e.bits = 0, e.asked = false, e.says = true;
        if (e.stage == 9) e.reads = true, e.stage = 10;
        if (e.reads) e.byte = s.sram[e.at], e.says = e.byte >> 7;
      } else if (e.reads) {
        e.says = (e.byte >> (7 - e.bits)) & 1;
      }
    }
    e.clock = clock, e.wire = wire;
  }
  void ioWrite(uint32_t a, uint8_t v) {
    if (!(a & 1)) return;
    const int reg = int((a & 0x1F) >> 1);
    if (reg >= 1 && reg <= 3) s.ioData[reg - 1] = v;
    else if (reg >= 4 && reg <= 6) s.ioCtrl[reg - 4] = v;
  }
  void press() {
    // Nobody is there at first; then somebody presses Start, then A, now and then.
    const uint64_t frame = s.lines / lines_;
    uint8_t pad = 0;
    if (hands_ == kNobody) {
    } else if (late_) {  // (somebody who is in more of a hurry, and tries every button)
      static constexpr uint8_t kTurns[] = {0x80, 0x40, 0x20, 0x10, 0x80, 0x02, 0x40, 0x08};  // Start A C B Start down A right
      if (frame > 300 && (frame - 300) % 60 < 8) pad = kTurns[(frame - 300) / 60 % 8];
    } else if (frame > 700) {
      const uint64_t t = (frame - 700) % 240;
      if (t < 8) pad = 0x80;
      else if (t >= 120 && t < 128) pad = 0x40;
    }
    s.pad = pad;
  }
  void newLine() {
    syncZ(lineStart(s.lines + 1));
    ++s.lines;
    const int line = int(s.lines % lines_);
    if (mars_) mars_->asleep = zWatch_ && s.pc == kRest, mars_->run(lineStart(s.lines)), mars_->line(line >= 224, line == 224);
    if (line == 0) s.vblank = false;
    if (line <= 224) {
      if (--s.hcount < 0) {
        s.hcount = s.vdp[10];
        if (s.vdp[0] & 0x10) s.hint = true;
      }
    } else {
      s.hcount = s.vdp[10];
    }
    if (line == 224) s.vblank = s.vint = s.zint = true, press();
    else if (line == 225) s.zint = false;
  }

  // --- The 68000's bus -----------------------------------------------------------------------------------------------
  uint8_t romAt(uint32_t a) const {
    if (big_) a = uint32_t(s.banks[(a >> 19) & 7]) << 19 | (a & 0x7FFFF);
    return (*rom_)[a % rom_->size()];
  }
  bool sramAt(uint32_t a) const { return sramEnd_ && a >= sramStart_ && a <= sramEnd_ && (s.sramOn || !sramOver_); }
  bool slot(uint32_t a) const { return mars_ && mars_->mine(a) && !(a < 0x400000 && sramAt(a)); }  // the 32X answers there
  uint8_t zFrom68(uint32_t a) {
    const uint32_t off = a & 0xFFFF;
    if (off < 0x4000) return s.zram[off & 0x1FFF];
    if (off < 0x6000) return ymStatus(s.clock);
    return 0xFF;
  }
  void zFrom68Write(uint32_t a, uint8_t v) {
    const uint32_t off = a & 0xFFFF;
    // (What the game tells the Z80's program while it runs, place by place: the numbers its songs go by.)
    if (zWatch_ && off < 0x4000 && !s.reset) {
      auto& seen = told_[uint16_t(off & 0x1FFF)];
      if (seen.size() <= 16) seen.insert(v);
    }
    if (!zWatch_ && off < 0x4000) {
      tells_ = true;
      if (see_) see_->now = s.clock, see_->told();
    }
    if (off < 0x4000) s.zram[off & 0x1FFF] = v;
    else if (off < 0x6000) ym(off & 2 ? 1 : 0, off & 1, v, s.clock);
    else if (off < 0x6100) s.bank = uint16_t(((s.bank >> 1) | (v & 1) << 8) & 0x1FF);
    else if (off >= 0x7F10 && off < 0x7F18 && (off & 1)) psg(v, s.clock);
  }
  // The bus itself: nothing watched, no clocks counted.
  uint8_t read8(uint32_t a) {
    a &= 0xFFFFFF;
    if (slot(a)) return mars_->read8(a, s.clock);
    if (board_ && a >= 0x200000 && a < 0x400000 && (board_ == 3 || s.save.on)) return board_ == 3 ? cd_[a & 0x3FFFF] : a & 1 ? uint8_t(s.save.wire && s.save.says) : s.save.clock;
    if (board_ == 4 && a == 0x200001) return uint8_t(s.save.clock << 1 | (s.save.wire && s.save.says));
    if (a < 0x400000) return sramAt(a) ? s.sram[(a - sramStart_) & 0xFFFF] : romAt(a);
    if (a >= 0xE00000) return s.ram[a & 0xFFFF];
    if ((a & 0xE00000) == 0xC00000) {
      if ((a & 0x1F) >= 0x10) return 0xFF;
      const uint16_t v = vdpRead(a);
      return uint8_t(a & 1 ? v : v >> 8);
    }
    if (a >= 0xA00000 && a < 0xA10000) return zFrom68(a);
    if (a >= 0xA10000 && a < 0xA10020) return ioRead(a);
    // (The bus's state in one bit; the rest is what the processor just fetched: some games test the wrong bit.)
    if ((a & 0xFFFF00) == 0xA11100) return uint8_t(a & 1 ? read16(s.pc) : ((read16(s.pc) >> 8) & 0xFE) | (s.busreq ? 0 : 1));
    return a >= 0xA11000 && a < 0xA12000 ? 0 : 0xFF;
  }
  uint16_t read16(uint32_t a) {
    a &= 0xFFFFFE;
    if (slot(a)) return mars_->read16(a, s.clock);
    if (board_ && a >= 0x200000 && a < 0x400000 && (board_ == 3 || board_ == 4 || s.save.on)) return uint16_t(read8(a) << 8 | read8(a + 1));
    if (a < 0x400000 && !sramAt(a)) return uint16_t(romAt(a) << 8 | romAt(a + 1));
    if (a >= 0xE00000) return uint16_t(s.ram[a & 0xFFFF] << 8 | s.ram[(a + 1) & 0xFFFF]);
    if ((a & 0xE00000) == 0xC00000) return (a & 0x1F) < 0x10 ? vdpRead(a) : 0xFFFF;
    if (a >= 0xA00000 && a < 0xA10000) {
      const uint8_t v = zFrom68(a);
      return uint16_t(v << 8 | v);
    }
    if (a >= 0xA10000 && a < 0xA10020) {
      const uint8_t v = ioRead(a + 1);
      return uint16_t(v << 8 | v);
    }
    if ((a & 0xFFFF00) == 0xA11100) return uint16_t((read16(s.pc) & 0xFEFF) | (s.busreq ? 0 : 0x100));
    return uint16_t(read8(a) << 8 | read8(a + 1));
  }
  uint32_t read32(uint32_t a) { return uint32_t(read16(a)) << 16 | read16(a + 2); }
  void write8(uint32_t a, uint8_t v) {
    a &= 0xFFFFFF;
    if (a >= 0xE00000) {
      s.ram[a & 0xFFFF] = v;
    } else if (slot(a)) {
      mars_->write8(a, v, s.clock);
    } else if (board_ && a >= 0x200000 && a < 0x400000) {
      if (board_ == 3) cd_[a & 0x3FFFF] = v;
      else if (board_ == 4) { if (a & 1) saveWires(v & 2, v & 1); }
      else if (a & 1) saveWires(s.save.clock, v & 1);
      else saveWires(v & 1, s.save.wire);
    } else if (a < 0x400000) {
      if (sramAt(a)) s.sram[(a - sramStart_) & 0xFFFF] = v;
    } else if ((a & 0xE00000) == 0xC00000) {
      const uint32_t port = a & 0x1F;
      if (port >= 0x10 && port < 0x18) {
        if (a & 1) psg(v, s.clock);
      } else if (port < 0x08) {
        vdpWrite(a, uint16_t(v << 8 | v));
      }
    } else if (a >= 0xA00000 && a < 0xA10000) {
      zFrom68Write(a, v);
    } else if (a >= 0xA10000 && a < 0xA10020) {
      ioWrite(a, v);
    } else if (a == 0xA11100) {
      bus(v & 1, s.reset);
    } else if (a == 0xA11200) {
      bus(s.busreq, !(v & 1));
    } else if (a == 0xA130F1) {
      s.sramOn = v & 1;
    } else if (big_ && a >= 0xA130F3 && a <= 0xA130FF && (a & 1)) {
      s.banks[(a & 0xF) >> 1] = v & 0x3F;
    }
  }
  void write16(uint32_t a, uint16_t v) {
    a &= 0xFFFFFE;
    if (a >= 0xE00000) {
      s.ram[a & 0xFFFF] = uint8_t(v >> 8), s.ram[(a + 1) & 0xFFFF] = uint8_t(v);
    } else if ((a & 0xE00000) == 0xC00000) {
      const uint32_t port = a & 0x1F;
      if (port >= 0x10 && port < 0x18) psg(uint8_t(v), s.clock);
      else if (port < 0x08) vdpWrite(a, v);
    } else if (a >= 0xA00000 && a < 0xA10000) {
      zFrom68Write(a, uint8_t(v >> 8));
    } else if (a >= 0xA10000 && a < 0xA10020) {
      ioWrite(a + 1, uint8_t(v));
    } else if (a == 0xA11100) {
      bus((v >> 8) & 1, s.reset);
    } else if (a == 0xA11200) {
      bus(s.busreq, !((v >> 8) & 1));
    } else if (slot(a)) {
      mars_->write16(a, v, s.clock);
    } else if ((board_ == 1 || board_ == 2) && a >= 0x200000 && a < 0x400000) {
      s.save.on = !(v & 1);  // (a whole word says which of the two is there: the memory, or the rest of the cartridge)
    } else {
      write8(a, uint8_t(v >> 8)), write8(a + 1, uint8_t(v));
    }
  }

  // The same, as the program uses it: clocks counted, and watched (what goes through the stack is not).
  void looked(uint32_t a, int n) {
    if (zWatch_) return;
    a &= 0xFFFFFF;
    if (a >= 0xE00000) {
      if (see_) for (int i = 0; i < n; ++i) see_->read(uint16_t(a + uint32_t(i)));
    } else if (a < 0x400000) {
      // (What is read of the cartridge is not told: the search looks for tables of two-byte places in it, and a 68000's
      // are four bytes, the other way round.)
      wild += a < 0x200;  // (the vectors and the head: no song lies there)
      if (see_ && see_->wide) for (int i = 0; i < n; ++i) see_->cartridge(a + uint32_t(i));
    } else if (mars_ && a >= 0x880000 && a < 0xA00000) {
      const uint32_t at = uint32_t(mars_->placeOf(a));
      wild += at < 0x200;
      if (see_ && see_->wide) for (int i = 0; i < n; ++i) see_->cartridge(at + uint32_t(i));
    } else if (a < 0xA00000 && !(mars_ && a >= 0x840000)) {
      ++wild;
    }
  }
  // Where in the cartridge an address of the 68000's lies.
  uint32_t inRom(uint32_t a) const {
    const int64_t at = mars_ ? mars_->placeOf(a & 0xFFFFFF) : -1;
    return at >= 0 ? uint32_t(at) : a & 0xFFFFFF;
  }
  void wrote(uint32_t a, uint32_t v, int n) {
    if (!see_) return;
    a &= 0xFFFFFF;
    if (a >= 0xE00000) {
      see_->now = s.clock;
      for (int i = 0; i < n; ++i) see_->write(uint16_t(a + uint32_t(i)), uint8_t(v >> (8 * (n - 1 - i))));
    } else if ((a >= 0xA00000 && a < 0xA08000) || ((a & 0xE00000) == 0xC00000 && (a & 0x1F) >= 0x10 && (a & 0x1F) < 0x18)) {
      see_->now = s.clock;
      see_->sound();
    }
  }
  uint8_t rb(uint32_t a, bool stack = false) {
    cyc += 4;
    if (!stack) looked(a, 1);
    return read8(a);
  }
  uint16_t rw(uint32_t a, bool stack = false) {
    cyc += 4;
    if (!stack) looked(a, 2);
    return read16(a);
  }
  uint32_t rl(uint32_t a, bool stack = false) {
    const uint32_t h = rw(a, stack);
    return h << 16 | rw(a + 2, stack);
  }
  void wb(uint32_t a, uint8_t v, bool stack = false) {
    cyc += 4;
    if (!stack) wrote(a, v, 1);
    write8(a, v);
  }
  void ww(uint32_t a, uint16_t v, bool stack = false) {
    cyc += 4;
    if (!stack) wrote(a, v, 2);
    write16(a, v);
  }
  void wl(uint32_t a, uint32_t v, bool stack = false) { ww(a, uint16_t(v >> 16), stack), ww(a + 2, uint16_t(v), stack); }
  uint16_t fetch() {
    const uint16_t v = read16(s.pc);
    s.pc += 2, cyc += 4;
    return v;
  }
  uint32_t fetch32() {
    const uint32_t h = fetch();
    return h << 16 | fetch();
  }
  void push16(uint16_t v) { s.a[7] -= 2, ww(s.a[7], v, true); }
  void push32(uint32_t v) { s.a[7] -= 4, wl(s.a[7], v, true); }
  uint16_t pop16() {
    const uint16_t v = rw(s.a[7], true);
    s.a[7] += 2;
    return v;
  }
  uint32_t pop32() {
    const uint32_t v = rl(s.a[7], true);
    s.a[7] += 4;
    return v;
  }

  // --- The 68000 -----------------------------------------------------------------------------------------------------
  uint32_t functionAt(uint32_t pc) const { return (pc & 0xFFFFFF) >= 0xE00000 ? 0xFF0000 | (pc & 0xFFFF) : pc & 0xFFFFFF; }
  void registersTo(uint8_t* r) const { for (int i = 0; i < 8; ++i) r[i] = uint8_t(s.d[i]); }
  // Their second bytes (of the last one there is no room): many a song's number has two. Bit 56 says that they are there.
  uint64_t highs() const {
    uint64_t v = uint64_t(1) << 56;
    for (int i = 0; i < 7; ++i) v |= uint64_t(uint8_t(s.d[i] >> 8)) << (8 * i);
    return v;
  }
  void entered(bool interrupt) {
    if (!see_) return;
    uint8_t r[kRegisters];
    registersTo(r);
    see_->now = s.clock;
    for (int i = 0; i < kRegisters; ++i) see_->given[i] = interrupt ? 0 : s.ram[(s.a[7] + 4 + uint32_t(i)) & 0xFFFF];
    see_->enter(functionAt(s.pc), s.a[7], interrupt, r, highs());
  }
  void jumped() {
    if (!see_) return;
    uint8_t r[kRegisters];
    registersTo(r);
    see_->now = s.clock;
    for (int i = 0; i < kRegisters; ++i) see_->given[i] = s.ram[(s.a[7] + 4 + uint32_t(i)) & 0xFFFF];
    see_->jump(functionAt(s.pc), s.a[7], r, highs());
  }
  void returned() {
    if (see_) see_->now = s.clock, see_->left(s.a[7]);
  }
  void setA(int n, uint32_t v) {
    if (n == 7 && see_ && v != s.a[7]) see_->switched(s.a[7], v);
    s.a[n] = v;
  }
  void setSR(uint16_t v) {
    v &= 0xA71F;
    if ((v ^ s.sr) & fS) std::swap(s.a[7], s.other);
    s.sr = v;
  }
  bool test(int cc) const {
    const bool c = s.sr & fC, v = s.sr & fV, z = s.sr & fZ, n = s.sr & fN;
    switch (cc) {
      case 0: return true;
      case 1: return false;
      case 2: return !c && !z;
      case 3: return c || z;
      case 4: return !c;
      case 5: return c;
      case 6: return !z;
      case 7: return z;
      case 8: return !v;
      case 9: return v;
      case 10: return !n;
      case 11: return n;
      case 12: return n == v;
      case 13: return n != v;
      case 14: return !z && n == v;
      default: return z || n != v;
    }
  }
  void logic(uint32_t v, int sz) {
    v &= maskOf(sz);
    s.sr = uint16_t((s.sr & ~(fN | fZ | fV | fC)) | (v & msbOf(sz) ? fN : 0) | (v ? 0 : fZ));
  }
  // dst + src (+ X); `x`: ADDX, which keeps Z when the result is 0.
  uint32_t add(uint32_t src, uint32_t dst, int sz, bool x = false) {
    const uint32_t m = maskOf(sz), n = msbOf(sz);
    src &= m, dst &= m;
    const uint64_t wide = uint64_t(src) + dst + (x && (s.sr & fX) ? 1 : 0);
    const uint32_t r = uint32_t(wide) & m;
    uint16_t f = uint16_t(s.sr & ~(fX | fN | fZ | fV | fC));
    if (wide > m) f |= fC | fX;
    if (~(src ^ dst) & (r ^ dst) & n) f |= fV;
    if (r & n) f |= fN;
    if (x) f |= r ? 0 : (s.sr & fZ);
    else if (!r) f |= fZ;
    s.sr = f;
    return r;
  }
  // dst - src (- X); kind 0 SUB, 1 CMP (X left alone), 2 SUBX (Z kept when the result is 0).
  uint32_t sub(uint32_t src, uint32_t dst, int sz, int kind = 0) {
    const uint32_t m = maskOf(sz), n = msbOf(sz);
    src &= m, dst &= m;
    const uint64_t take = uint64_t(src) + (kind == 2 && (s.sr & fX) ? 1 : 0);
    const uint32_t r = uint32_t(uint64_t(dst) - take) & m;
    uint16_t f = uint16_t(s.sr & ~(fN | fZ | fV | fC | (kind == 1 ? 0 : fX)));
    if (take > dst) f |= kind == 1 ? fC : fC | fX;
    if ((src ^ dst) & (r ^ dst) & n) f |= fV;
    if (r & n) f |= fN;
    if (kind == 2) f |= r ? 0 : (s.sr & fZ);
    else if (!r) f |= fZ;
    s.sr = f;
    return r;
  }
  uint8_t bcdAdd(uint8_t src, uint8_t dst) {
    uint32_t r = (src & 15u) + (dst & 15u) + (s.sr & fX ? 1u : 0u);
    if (r > 9) r += 6;
    r += (src & 0xF0u) + (dst & 0xF0u);
    const bool c = r > 0x99;
    if (c) r -= 0xA0;
    s.sr = uint16_t((s.sr & ~(fX | fC | fN)) | (c ? fX | fC : 0) | (r & 0x80 ? fN : 0));
    if (r & 0xFF) s.sr &= ~fZ;
    return uint8_t(r);
  }
  uint8_t bcdSub(uint8_t src, uint8_t dst) {
    uint32_t r = (dst & 15u) - (src & 15u) - (s.sr & fX ? 1u : 0u);
    if (r > 9) r -= 6;
    r += (dst & 0xF0u) - (src & 0xF0u);
    const bool c = r > 0x99;
    if (c) r += 0xA0;
    s.sr = uint16_t((s.sr & ~(fX | fC | fN)) | (c ? fX | fC : 0) | (r & 0x80 ? fN : 0));
    if (r & 0xFF) s.sr &= ~fZ;
    return uint8_t(r);
  }

  // An operand: a data register, an address register, a place in memory, or a value.
  struct Ea {
    int kind;   // 0 Dn, 1 An, 2 memory, 3 a value
    uint32_t at;
    bool stack;
  };
  uint32_t indexed(uint32_t base) {
    const uint16_t ext = fetch();
    const int r = (ext >> 12) & 7;
    uint32_t x = ext & 0x8000 ? s.a[r] : s.d[r];
    if (!(ext & 0x800)) x = uint32_t(int32_t(int16_t(x)));
    cyc += 2;
    return base + uint32_t(int32_t(int8_t(ext))) + x;
  }
  Ea ea(int mode, int reg, int sz) {
    const uint32_t step = sz == 0 ? (reg == 7 ? 2u : 1u) : sz == 1 ? 2u : 4u;
    switch (mode) {
      case 0: return {0, uint32_t(reg), false};
      case 1: return {1, uint32_t(reg), false};
      case 2: return {2, s.a[reg], reg == 7};
      case 3: {
        const uint32_t at = s.a[reg];
        s.a[reg] += step;
        return {2, at, reg == 7};
      }
      case 4:
        s.a[reg] -= step, cyc += 2;
        return {2, s.a[reg], reg == 7};
      case 5: {
        const uint32_t base = s.a[reg];
        return {2, base + uint32_t(int32_t(int16_t(fetch()))), reg == 7};
      }
      case 6: return {2, indexed(s.a[reg]), reg == 7};
      default:
        switch (reg) {
          case 0: return {2, uint32_t(int32_t(int16_t(fetch()))), false};
          case 1: return {2, fetch32(), false};
          case 2: {
            const uint32_t base = s.pc;
            return {2, base + uint32_t(int32_t(int16_t(fetch()))), false};
          }
          case 3: {
            const uint32_t base = s.pc;
            return {2, indexed(base), false};
          }
          case 4: {
            if (sz == 2) return {3, fetch32(), false};
            const uint16_t v = fetch();
            return {3, sz == 0 ? v & 0xFFu : v, false};
          }
          default:
            s.lost = true;
            return {3, 0, false};
        }
    }
  }
  uint32_t get(const Ea& e, int sz) {
    switch (e.kind) {
      case 0: return s.d[e.at] & maskOf(sz);
      case 1: return s.a[e.at] & maskOf(sz);
      case 2: return sz == 0 ? rb(e.at, e.stack) : sz == 1 ? rw(e.at, e.stack) : rl(e.at, e.stack);
      default: return e.at & maskOf(sz);
    }
  }
  void set(const Ea& e, int sz, uint32_t v) {
    switch (e.kind) {
      case 0: s.d[e.at] = (s.d[e.at] & ~maskOf(sz)) | (v & maskOf(sz)); break;
      case 1: setA(int(e.at), sz == 1 ? uint32_t(int32_t(int16_t(v))) : v); break;
      case 2:
        if (sz == 0) wb(e.at, uint8_t(v), e.stack);
        else if (sz == 1) ww(e.at, uint16_t(v), e.stack);
        else wl(e.at, v, e.stack);
        break;
      default: break;
    }
  }
  uint32_t immediate(int sz) { return sz == 2 ? fetch32() : sz == 1 ? fetch() : fetch() & 0xFFu; }

  void exception(int vector, uint32_t back, bool call) {
    const uint16_t old = s.sr;
    setSR(uint16_t((s.sr | fS) & ~0x8000));
    push32(back), push16(old);
    s.pc = read32(uint32_t(vector) * 4) & 0xFFFFFF;
    cyc += 26;
    if (call) entered(false);
  }
  void interruptAt(int level) {
    if (level == 6) s.vint = false;
    else s.hint = false;
    s.stopped = false;
    const uint16_t old = s.sr;
    setSR(uint16_t(((s.sr | fS) & ~0x8700) | level << 8));
    cyc = 0;
    push32(s.pc), push16(old);
    s.pc = read32(0x60 + uint32_t(level) * 4) & 0xFFFFFF;
    s.clock += cyc + 30;
    entered(true);
  }
  bool privileged() {
    if (s.sr & fS) return true;
    exception(8, opAt_, false);
    return false;
  }

  void go(uint64_t until) {
    while (s.clock < until && !s.lost) {
      while (s.clock >= lineStart(s.lines + 1)) newLine();
      if (!still_ || zWatch_) {
        const int mask = (s.sr >> 8) & 7;
        if (late_) {
          // The processor asks for interrupts while it still does the last instruction but one, and the picture's chip, told
          // that one is taken, takes back its highest, whichever the processor meant (Fatal Rewind counts on both).
          const bool v = s.vint && (s.vdp[1] & 0x20) && !(s.lines % lines_ == 224 && s.clock - lineStart(s.lines) < 32), h = s.hint && (s.vdp[0] & 0x10);
          const int asked = s.asked;
          s.asked = v ? 6 : h ? 4 : 0;
          if (asked > mask && s.asked >= asked) {
            const bool both = v && asked == 4;
            interruptAt(asked);
            if (both) s.vint = false, s.hint = true;
            s.asked = 0;
          }
        } else if (s.vint && (s.vdp[1] & 0x20) && mask < 6) interruptAt(6);
        else if (s.hint && (s.vdp[0] & 0x10) && mask < 4) interruptAt(4);
      }
      if (s.stopped || s.pc == kRest) {
        s.clock = std::max(s.clock + 1, std::min(until, lineStart(s.lines + 1)));
        continue;
      }
      step();
    }
  }

  void step() {
    cyc = 0;
    opAt_ = s.pc;
    if ((s.pc & 1) || (s.pc >= 0x400000 && s.pc < 0xE00000 && !(mars_ && s.pc >= 0x840000 && s.pc < 0xA00000))) {
      s.lost = true;  // (no program runs there)
      return;
    }
    const uint16_t op = fetch();
    switch (op >> 12) {
      case 0x0: line0(op); break;
      case 0x1: move(op, 0); break;
      case 0x2: move(op, 2); break;
      case 0x3: move(op, 1); break;
      case 0x4: line4(op); break;
      case 0x5: line5(op); break;
      case 0x6: branch(op); break;
      case 0x7:
        if (op & 0x100) s.lost = true;
        else s.d[(op >> 9) & 7] = uint32_t(int32_t(int8_t(op))), logic(s.d[(op >> 9) & 7], 2);
        break;
      case 0x8: line8(op); break;
      case 0x9: addSub(op, true); break;
      case 0xB: lineB(op); break;
      case 0xC: lineC(op); break;
      case 0xD: addSub(op, false); break;
      case 0xE: shift(op); break;
      default:  // (line A and line F: no Genesis game asks for them, but Zaxxon's Motherbase does)
        if (mars_ || late_) exception(op >> 12 == 10 ? 10 : 11, opAt_, false);
        else s.lost = true;
        break;
    }
    // (An instruction there is none of: the program's own function for it.)
    if (s.lost && late_ && read32(0x10) < 0x400000 && !(read32(0x10) & 1) && ++wrong_ < 100000) s.lost = false, exception(4, opAt_, false);
    s.clock += cyc;
  }

  void bitOp(int type, uint32_t number, int mode, int reg) {
    if (mode == 0) {
      const uint32_t bit = 1u << (number & 31), v = s.d[reg];
      s.sr = uint16_t((s.sr & ~fZ) | (v & bit ? 0 : fZ));
      if (type == 1) s.d[reg] = v ^ bit;
      else if (type == 2) s.d[reg] = v & ~bit;
      else if (type == 3) s.d[reg] = v | bit;
      cyc += 2;
      return;
    }
    const uint32_t bit = 1u << (number & 7);
    const Ea e = ea(mode, reg, 0);
    const uint32_t v = get(e, 0);
    s.sr = uint16_t((s.sr & ~fZ) | (v & bit ? 0 : fZ));
    if (type == 1) set(e, 0, v ^ bit);
    else if (type == 2) set(e, 0, v & ~bit);
    else if (type == 3) set(e, 0, v | bit);
  }
  void line0(uint16_t op) {
    const int mode = (op >> 3) & 7, reg = op & 7, sz = (op >> 6) & 3;
    if (op & 0x100) {
      if (mode == 1) {
        // MOVEP: every other byte.
        const int dn = (op >> 9) & 7, opm = (op >> 6) & 7;
        const uint32_t at = s.a[reg] + uint32_t(int32_t(int16_t(fetch())));
        switch (opm) {
          case 4: s.d[dn] = (s.d[dn] & 0xFFFF0000u) | uint32_t(rb(at)) << 8 | rb(at + 2); break;
          case 5: s.d[dn] = uint32_t(rb(at)) << 24 | uint32_t(rb(at + 2)) << 16 | uint32_t(rb(at + 4)) << 8 | rb(at + 6); break;
          case 6: wb(at, uint8_t(s.d[dn] >> 8)), wb(at + 2, uint8_t(s.d[dn])); break;
          default: wb(at, uint8_t(s.d[dn] >> 24)), wb(at + 2, uint8_t(s.d[dn] >> 16)), wb(at + 4, uint8_t(s.d[dn] >> 8)), wb(at + 6, uint8_t(s.d[dn])); break;
        }
        return;
      }
      bitOp(sz, s.d[(op >> 9) & 7], mode, reg);
      return;
    }
    const int kind = (op >> 9) & 7;
    if (kind == 4) {
      const uint32_t number = fetch() & 0xFF;
      bitOp(sz, number, mode, reg);
      return;
    }
    if (kind == 0 || kind == 1 || kind == 5) {
      auto apply = [&](uint32_t a, uint32_t b) { return kind == 0 ? a | b : kind == 1 ? a & b : a ^ b; };
      if ((op & 0xFF) == 0x3C) {  // to CCR
        const uint32_t v = fetch() & 0x1F;
        s.sr = uint16_t((s.sr & 0xFF00) | (apply(s.sr & 0x1F, v) & 0x1F));
        return;
      }
      if ((op & 0xFF) == 0x7C) {  // to SR
        const uint16_t v = fetch();
        if (privileged()) setSR(uint16_t(apply(s.sr, v)));
        return;
      }
      if (sz == 3) {
        s.lost = true;
        return;
      }
      const uint32_t imm = immediate(sz);
      const Ea e = ea(mode, reg, sz);
      const uint32_t v = apply(get(e, sz), imm);
      set(e, sz, v), logic(v, sz);
      return;
    }
    if (kind == 2 || kind == 3 || kind == 6) {
      if (sz == 3) {
        s.lost = true;
        return;
      }
      const uint32_t imm = immediate(sz);
      const Ea e = ea(mode, reg, sz);
      const uint32_t v = get(e, sz);
      if (kind == 2) set(e, sz, sub(imm, v, sz));
      else if (kind == 3) set(e, sz, add(imm, v, sz));
      else sub(imm, v, sz, 1);
      return;
    }
    s.lost = true;
  }
  void move(uint16_t op, int sz) {
    const int dm = (op >> 6) & 7, dr = (op >> 9) & 7;
    const Ea src = ea((op >> 3) & 7, op & 7, sz);
    const uint32_t v = get(src, sz);
    if (dm == 1) {
      setA(dr, sz == 1 ? uint32_t(int32_t(int16_t(v))) : v);
      return;
    }
    const Ea dst = ea(dm, dr, sz);
    set(dst, sz, v), logic(v, sz);
  }
  void movem(uint16_t op, bool toMemory) {
    const int mode = (op >> 3) & 7, reg = op & 7, sz = op & 0x40 ? 2 : 1;
    const uint32_t step = sz == 2 ? 4 : 2;
    const uint16_t mask = fetch();
    const bool stack = reg == 7 && mode >= 2 && mode <= 6;
    if (toMemory) {
      if (mode == 4) {
        uint32_t at = s.a[reg];
        const uint32_t before[16] = {s.d[0], s.d[1], s.d[2], s.d[3], s.d[4], s.d[5], s.d[6], s.d[7], s.a[0], s.a[1], s.a[2], s.a[3], s.a[4], s.a[5], s.a[6], s.a[7]};
        for (int i = 0; i < 16; ++i) {
          if (!(mask >> i & 1)) continue;
          at -= step;
          const uint32_t v = before[15 - i];
          if (sz == 2) wl(at, v, stack);
          else ww(at, uint16_t(v), stack);
        }
        s.a[reg] = at;
        return;
      }
      uint32_t at = ea(mode, reg, sz).at;
      for (int i = 0; i < 16; ++i) {
        if (!(mask >> i & 1)) continue;
        const uint32_t v = i < 8 ? s.d[i] : s.a[i - 8];
        if (sz == 2) wl(at, v, stack);
        else ww(at, uint16_t(v), stack);
        at += step;
      }
      return;
    }
    uint32_t at = mode == 3 ? s.a[reg] : ea(mode, reg, sz).at;
    for (int i = 0; i < 16; ++i) {
      if (!(mask >> i & 1)) continue;
      const uint32_t v = sz == 2 ? rl(at, stack) : uint32_t(int32_t(int16_t(rw(at, stack))));
      if (i < 8) s.d[i] = v;
      else if (mode != 3 || i - 8 != reg) setA(i - 8, v);  // (the one it goes along with gets its own value below)
      at += step;
    }
    if (mode == 3) s.a[reg] = at;
  }
  void line4(uint16_t op) {
    const int mode = (op >> 3) & 7, reg = op & 7, sz = (op >> 6) & 3;
    if (op & 0x100) {
      if ((op & 0x1C0) == 0x1C0) {  // LEA
        const Ea e = ea(mode, reg, 2);
        setA((op >> 9) & 7, e.at);
        return;
      }
      if ((op & 0x1C0) == 0x180) {  // CHK
        const Ea e = ea(mode, reg, 1);
        const int32_t bound = int16_t(get(e, 1)), v = int16_t(s.d[(op >> 9) & 7]);
        if (v < 0 || v > bound) {
          s.sr = uint16_t((s.sr & ~fN) | (v < 0 ? fN : 0));
          exception(6, s.pc, false);
        }
        return;
      }
      s.lost = true;
      return;
    }
    switch ((op >> 8) & 0xF) {
      case 0x0:
        if (sz == 3) {  // MOVE from SR
          set(ea(mode, reg, 1), 1, s.sr);
        } else {  // NEGX
          const Ea e = ea(mode, reg, sz);
          set(e, sz, sub(get(e, sz), 0, sz, 2));
        }
        return;
      case 0x2:
        if (sz == 3) {
          s.lost = true;
        } else {  // CLR
          const Ea e = ea(mode, reg, sz);
          set(e, sz, 0), logic(0, sz);
        }
        return;
      case 0x4:
        if (sz == 3) {  // MOVE to CCR
          const uint32_t v = get(ea(mode, reg, 1), 1);
          s.sr = uint16_t((s.sr & 0xFF00) | (v & 0x1F));
        } else {  // NEG
          const Ea e = ea(mode, reg, sz);
          set(e, sz, sub(get(e, sz), 0, sz));
        }
        return;
      case 0x6:
        if (sz == 3) {  // MOVE to SR
          const uint32_t v = get(ea(mode, reg, 1), 1);
          if (privileged()) setSR(uint16_t(v));
        } else {  // NOT
          const Ea e = ea(mode, reg, sz);
          const uint32_t v = ~get(e, sz);
          set(e, sz, v), logic(v, sz);
        }
        return;
      case 0x8:
        if (sz == 0) {  // NBCD
          const Ea e = ea(mode, reg, 0);
          set(e, 0, bcdSub(uint8_t(get(e, 0)), 0));
        } else if (sz == 1) {
          if (mode == 0) {  // SWAP
            s.d[reg] = s.d[reg] << 16 | s.d[reg] >> 16;
            logic(s.d[reg], 2);
          } else {  // PEA
            const uint32_t at = ea(mode, reg, 2).at;
            push32(at);
          }
        } else if (mode == 0) {  // EXT
          if (sz == 2) s.d[reg] = (s.d[reg] & 0xFFFF0000u) | uint16_t(int16_t(int8_t(s.d[reg]))), logic(s.d[reg], 1);
          else s.d[reg] = uint32_t(int32_t(int16_t(s.d[reg]))), logic(s.d[reg], 2);
        } else {
          movem(op, true);
        }
        return;
      case 0xA:
        if (op == 0x4AFC) {
          s.lost = true;
        } else if (sz == 3) {  // TAS
          const Ea e = ea(mode, reg, 0);
          const uint32_t v = get(e, 0);
          logic(v, 0), set(e, 0, v | 0x80);
        } else {  // TST
          logic(get(ea(mode, reg, sz), sz), sz);
        }
        return;
      case 0xC:
        if (sz >= 2) movem(op, false);
        else s.lost = true;
        return;
      case 0xE:
        if (sz == 1) {
          switch (mode) {
            case 0: case 1: exception(32 + (op & 15), s.pc, true); return;  // TRAP
            case 2: {  // LINK
              const int32_t d = int16_t(fetch());
              push32(s.a[reg]);
              s.a[reg] = s.a[7];
              setA(7, s.a[7] + uint32_t(d));
              return;
            }
            case 3:  // UNLK
              setA(7, s.a[reg]);
              s.a[reg] = pop32();
              return;
            case 4: if (privileged()) s.other = s.a[reg]; return;  // MOVE An, USP
            case 5: if (privileged()) s.a[reg] = s.other; return;  // MOVE USP, An
            case 7: s.lost = true; return;
            default:
              switch (op & 7) {
                case 0: if (privileged()) cyc += 128; return;  // RESET
                case 1: return;                                // NOP
                case 2: {                                      // STOP
                  const uint16_t v = fetch();
                  if (privileged()) setSR(v), s.stopped = true;
                  return;
                }
                case 3:  // RTE
                  if (privileged()) {
                    const uint16_t v = pop16();
                    s.pc = pop32() & 0xFFFFFF;
                    setSR(v);
                    returned();
                  }
                  return;
                case 5: s.pc = pop32() & 0xFFFFFF, returned(); return;  // RTS
                case 6: if (s.sr & fV) exception(7, s.pc, false); return;  // TRAPV
                case 7: {  // RTR
                  const uint16_t v = pop16();
                  s.sr = uint16_t((s.sr & 0xFF00) | (v & 0x1F));
                  s.pc = pop32() & 0xFFFFFF;
                  returned();
                  return;
                }
                default: s.lost = true; return;
              }
          }
        }
        if (sz == 2) {  // JSR
          const uint32_t to = ea(mode, reg, 2).at;
          push32(s.pc);
          s.pc = to & 0xFFFFFF;
          entered(false);
          return;
        }
        if (sz == 3) {  // JMP
          s.pc = ea(mode, reg, 2).at & 0xFFFFFF;
          jumped();
          return;
        }
        s.lost = true;
        return;
      default:
        s.lost = true;
        return;
    }
  }
  void line5(uint16_t op) {
    const int sz = (op >> 6) & 3, mode = (op >> 3) & 7, reg = op & 7;
    if (sz == 3) {
      const int cc = (op >> 8) & 15;
      if (mode == 1) {  // DBcc
        const uint32_t base = s.pc;
        const int32_t d = int16_t(fetch());
        if (!test(cc)) {
          const uint16_t c = uint16_t(s.d[reg] - 1);
          s.d[reg] = (s.d[reg] & 0xFFFF0000u) | c;
          if (c != 0xFFFF) s.pc = base + uint32_t(d);
          cyc += 2;
        }
        return;
      }
      set(ea(mode, reg, 0), 0, test(cc) ? 0xFF : 0);  // Scc
      return;
    }
    uint32_t q = (op >> 9) & 7;
    if (!q) q = 8;
    if (mode == 1) {  // ADDQ / SUBQ to an address register: all of it, no flags
      setA(reg, op & 0x100 ? s.a[reg] - q : s.a[reg] + q);
      cyc += 4;
      return;
    }
    const Ea e = ea(mode, reg, sz);
    const uint32_t v = get(e, sz);
    set(e, sz, op & 0x100 ? sub(q, v, sz) : add(q, v, sz));
  }
  void branch(uint16_t op) {
    const int cc = (op >> 8) & 15;
    const uint32_t base = s.pc;
    int32_t d = int8_t(op & 0xFF);
    if (!d) d = int16_t(fetch());
    if (cc == 1) {  // BSR
      push32(s.pc);
      s.pc = (base + uint32_t(d)) & 0xFFFFFF;
      entered(false);
      return;
    }
    if (test(cc)) s.pc = (base + uint32_t(d)) & 0xFFFFFF, cyc += 2;
  }
  // AND, OR: with a data register, either way.
  void andOr(uint16_t op, bool isAnd) {
    const int dn = (op >> 9) & 7, opm = (op >> 6) & 7, sz = opm & 3;
    const Ea e = ea((op >> 3) & 7, op & 7, sz);
    const uint32_t v = isAnd ? get(e, sz) & s.d[dn] : get(e, sz) | s.d[dn];
    if (opm < 4) s.d[dn] = (s.d[dn] & ~maskOf(sz)) | (v & maskOf(sz));
    else set(e, sz, v);
    logic(v, sz);
  }
  void line8(uint16_t op) {
    const int dn = (op >> 9) & 7, opm = (op >> 6) & 7, mode = (op >> 3) & 7, reg = op & 7;
    if (opm == 3 || opm == 7) {
      const uint32_t div = get(ea(mode, reg, 1), 1);
      if (!div) {
        exception(5, s.pc, false);
        return;
      }
      if (opm == 3) {  // DIVU
        const uint32_t q = s.d[dn] / div, r = s.d[dn] % div;
        cyc += 136;
        if (q > 0xFFFF) {
          s.sr = uint16_t((s.sr & ~fC) | fV | fN);
          return;
        }
        s.d[dn] = r << 16 | q;
      } else {  // DIVS
        const int64_t a = int32_t(s.d[dn]), b = int16_t(div), q = a / b, r = a % b;
        cyc += 156;
        if (q < -32768 || q > 32767) {
          s.sr = uint16_t((s.sr & ~fC) | fV | fN);
          return;
        }
        s.d[dn] = uint32_t(uint16_t(r)) << 16 | uint16_t(q);
      }
      s.sr = uint16_t((s.sr & ~(fN | fZ | fV | fC)) | (s.d[dn] & 0x8000 ? fN : 0) | (s.d[dn] & 0xFFFF ? 0 : fZ));
      return;
    }
    if (opm == 4 && mode < 2) {  // SBCD
      if (mode == 0) {
        s.d[dn] = (s.d[dn] & ~0xFFu) | bcdSub(uint8_t(s.d[reg]), uint8_t(s.d[dn]));
      } else {
        const uint8_t src = uint8_t(get(ea(4, reg, 0), 0));
        const Ea e = ea(4, dn, 0);
        set(e, 0, bcdSub(src, uint8_t(get(e, 0))));
      }
      return;
    }
    andOr(op, false);
  }
  void addSub(uint16_t op, bool isSub) {
    const int dn = (op >> 9) & 7, opm = (op >> 6) & 7, mode = (op >> 3) & 7, reg = op & 7;
    if (opm == 3 || opm == 7) {  // ADDA / SUBA
      const int sz = opm == 3 ? 1 : 2;
      uint32_t v = get(ea(mode, reg, sz), sz);
      if (sz == 1) v = uint32_t(int32_t(int16_t(v)));
      setA(dn, isSub ? s.a[dn] - v : s.a[dn] + v);
      cyc += 4;
      return;
    }
    const int sz = opm & 3;
    if (opm >= 4 && mode < 2) {  // ADDX / SUBX
      if (mode == 0) {
        const uint32_t r = isSub ? sub(s.d[reg], s.d[dn], sz, 2) : add(s.d[reg], s.d[dn], sz, true);
        s.d[dn] = (s.d[dn] & ~maskOf(sz)) | r;
      } else {
        const uint32_t src = get(ea(4, reg, sz), sz);
        const Ea e = ea(4, dn, sz);
        const uint32_t dst = get(e, sz);
        set(e, sz, isSub ? sub(src, dst, sz, 2) : add(src, dst, sz, true));
      }
      return;
    }
    const Ea e = ea(mode, reg, sz);
    if (opm < 4) {
      const uint32_t src = get(e, sz), r = isSub ? sub(src, s.d[dn], sz) : add(src, s.d[dn], sz);
      s.d[dn] = (s.d[dn] & ~maskOf(sz)) | r;
    } else {
      const uint32_t dst = get(e, sz);
      set(e, sz, isSub ? sub(s.d[dn], dst, sz) : add(s.d[dn], dst, sz));
    }
  }
  void lineB(uint16_t op) {
    const int dn = (op >> 9) & 7, opm = (op >> 6) & 7, mode = (op >> 3) & 7, reg = op & 7;
    if (opm == 3 || opm == 7) {  // CMPA
      const int sz = opm == 3 ? 1 : 2;
      uint32_t v = get(ea(mode, reg, sz), sz);
      if (sz == 1) v = uint32_t(int32_t(int16_t(v)));
      sub(v, s.a[dn], 2, 1);
      return;
    }
    if (opm < 3) {  // CMP
      sub(get(ea(mode, reg, opm), opm), s.d[dn], opm, 1);
      return;
    }
    const int sz = opm & 3;
    if (mode == 1) {  // CMPM
      const uint32_t src = get(ea(3, reg, sz), sz), dst = get(ea(3, dn, sz), sz);
      sub(src, dst, sz, 1);
      return;
    }
    const Ea e = ea(mode, reg, sz);  // EOR
    const uint32_t v = get(e, sz) ^ s.d[dn];
    set(e, sz, v), logic(v, sz);
  }
  void lineC(uint16_t op) {
    const int dn = (op >> 9) & 7, opm = (op >> 6) & 7, mode = (op >> 3) & 7, reg = op & 7;
    if (opm == 3) {  // MULU
      s.d[dn] = (s.d[dn] & 0xFFFF) * get(ea(mode, reg, 1), 1);
      logic(s.d[dn], 2), cyc += 54;
      return;
    }
    if (opm == 7) {  // MULS
      s.d[dn] = uint32_t(int32_t(int16_t(s.d[dn])) * int32_t(int16_t(get(ea(mode, reg, 1), 1))));
      logic(s.d[dn], 2), cyc += 54;
      return;
    }
    if (opm == 4 && mode < 2) {  // ABCD
      if (mode == 0) {
        s.d[dn] = (s.d[dn] & ~0xFFu) | bcdAdd(uint8_t(s.d[reg]), uint8_t(s.d[dn]));
      } else {
        const uint8_t src = uint8_t(get(ea(4, reg, 0), 0));
        const Ea e = ea(4, dn, 0);
        set(e, 0, bcdAdd(src, uint8_t(get(e, 0))));
      }
      return;
    }
    if (opm == 5 && mode == 0) return std::swap(s.d[dn], s.d[reg]);  // EXG
    if (opm == 5 && mode == 1) {
      const uint32_t x = s.a[dn];
      setA(dn, s.a[reg]), setA(reg, x);
      return;
    }
    if (opm == 6 && mode == 1) {
      const uint32_t x = s.d[dn];
      s.d[dn] = s.a[reg], setA(reg, x);
      return;
    }
    andOr(op, true);
  }
  uint32_t shifted(int type, bool left, uint32_t v, int count, int sz) {
    const uint32_t m = maskOf(sz), n = msbOf(sz);
    uint16_t x = uint16_t(s.sr & fX);
    bool c = false, over = false;
    v &= m;
    switch (type) {
      case 0:  // AS
        for (int i = 0; i < count; ++i) {
          if (left) {
            c = v & n;
            const uint32_t r = (v << 1) & m;
            over = over || ((r ^ v) & n);
            v = r;
          } else {
            c = v & 1, v = (v >> 1) | (v & n);
          }
        }
        if (count) x = c ? fX : 0;
        break;
      case 1:  // LS
        for (int i = 0; i < count; ++i) {
          if (left) c = v & n, v = (v << 1) & m;
          else c = v & 1, v >>= 1;
        }
        if (count) x = c ? fX : 0;
        break;
      case 2: {  // ROX
        bool xb = s.sr & fX;
        for (int i = 0; i < count; ++i) {
          if (left) c = v & n, v = ((v << 1) | (xb ? 1 : 0)) & m;
          else c = v & 1, v = (v >> 1) | (xb ? n : 0);
          xb = c;
        }
        c = xb, x = xb ? fX : 0;
        break;
      }
      default:  // RO
        for (int i = 0; i < count; ++i) {
          if (left) c = v & n, v = ((v << 1) | (c ? 1 : 0)) & m;
          else c = v & 1, v = (v >> 1) | (c ? n : 0);
        }
        break;
    }
    s.sr = uint16_t((s.sr & 0xFF00) | x | (c ? fC : 0) | (over ? fV : 0) | (v & n ? fN : 0) | (v ? 0 : fZ));
    return v;
  }
  void shift(uint16_t op) {
    const int sz = (op >> 6) & 3;
    const bool left = op & 0x100;
    if (sz == 3) {  // in memory, by one
      const Ea e = ea((op >> 3) & 7, op & 7, 1);
      set(e, 1, shifted((op >> 9) & 3, left, get(e, 1), 1, 1));
      return;
    }
    const int reg = op & 7;
    int count = (op >> 9) & 7;
    if (op & 0x20) count = int(s.d[count] & 63);
    else if (!count) count = 8;
    const uint32_t v = shifted((op >> 3) & 3, left, s.d[reg], count, sz);
    s.d[reg] = (s.d[reg] & ~maskOf(sz)) | v;
    cyc += uint64_t(2 + 2 * count + (sz == 2 ? 2 : 0));
  }

  friend struct ZHost;
};

uint8_t ZHost::get(uint16_t a) { return g.zRead(a); }
void ZHost::put(uint16_t a, uint8_t v) { g.zWrite(a, v); }
void ZHost::push(uint16_t v) {
  auto& z = g.s.z;
  z.sp = uint16_t(z.sp - 2);
  put(uint16_t(z.sp + 1), uint8_t(v >> 8)), put(z.sp, uint8_t(v));
}
void ZHost::registersTo(uint8_t* r) const {
  const auto& z = g.s.z;
  r[0] = z.a, r[1] = z.f, r[2] = z.b, r[3] = z.c, r[4] = z.d, r[5] = z.e, r[6] = z.h, r[7] = z.l;
}
bool ZHost::interrupt() const { return g.s.zint; }
bool ZHost::z80Still() const { return g.zWatch_ && g.still_; }
// (Not the samples streamed into the sixth channel, nor its switch and the timers, set again and again: thousands a
// second, from a loop that is no player.)
bool ZHost::soundAt(uint16_t a, uint8_t v) const {
  auto busy = [](uint8_t reg) { return reg >= 0x24 && reg <= 0x2B && reg != 0x28; };
  if (a == 0x7F11) return true;
  if (a < 0x4000 || a >= 0x6000) return false;
  if ((a & 3) == 0) return !busy(v);
  return !((a & 3) == 1 && busy(g.s.latch[0]));
}
uint32_t ZHost::cartridgeAt(uint16_t a) const { return a >= 0x8000 ? uint32_t(g.s.bank) << 15 | (a & 0x7FFF) : a; }
void ZHost::lines() {
  auto& z = g.s.z;
  while (z.clock >= z.line0 + kZ80Line) z.line0 += kZ80Line;
}

// What the program hands to the function `where` in a data register right before calling it (MOVEQ, MOVE #), or writes
// to the place in RAM as a constant.
std::vector<int> Genesis::handed(uint32_t where, int in) const {
  std::vector<int> all;
  const bool stacked = in >= 16 && !zWatch_;  // (as a C program does it: 19 = a long word on the stack, 17 = a short one)
  if (in >= 8 && !stacked) return all;
  if (zWatch_) {
    const uint8_t* p = s.zram;
    if (in < 0) {
      // LD A,n ; LD (place),A in the Z80's program, or the 68000 writing n there (MOVE.B #n, $A0xxxx).
      const uint32_t place = where & 0x1FFF;
      if (auto k = told_.find(uint16_t(place)); k != told_.end() && k->second.size() <= 16) all.insert(all.end(), k->second.begin(), k->second.end());
      for (size_t i = 0; i + 5 <= 0x2000; ++i) if (p[i] == 0x3E && p[i + 2] == 0x32 && (uint32_t(p[i + 3] | p[i + 4] << 8) & 0x1FFF) == place && (p[i + 4] >> 5) == 0) all.push_back(p[i + 1]);
      const auto& b = *rom_;
      const size_t end = std::min<size_t>(b.size(), 0x400000) & ~size_t(1);
      for (size_t i = 0x200; i + 8 <= end; i += 2) {
        if (b[i] != 0x13 || b[i + 1] != 0xFC) continue;
        const uint32_t at = uint32_t(b[i + 4] << 24 | b[i + 5] << 16 | b[i + 6] << 8 | b[i + 7]) & 0xFFFFFF;
        if ((at & 0xFFE000) == 0xA00000 && (at & 0x1FFF) == place) all.push_back(b[i + 3]);
      }
    } else {
      // LD r,n right before CALL where (or RST where).
      static const uint8_t load[8] = {0x3E, 0, 0x06, 0x0E, 0x16, 0x1E, 0x26, 0x2E};
      const bool restart = where < 0x40 && !(where & 7);
      for (size_t i = 2; i + 3 <= 0x2000; ++i) {
        if (!load[in] || p[i - 2] != load[in]) continue;
        if ((p[i] == 0xCD && uint32_t(p[i + 1] | p[i + 2] << 8) == where) || (restart && p[i] == (0xC7 | where))) all.push_back(p[i - 1]);
      }
    }
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    return all;
  }
  const auto& b = *rom_;
  const size_t end = std::min<size_t>(b.size(), 0x400000) & ~size_t(1);
  auto w = [&](size_t i) -> uint32_t { return i + 1 < end ? uint32_t(b[i] << 8 | b[i + 1]) : 0; };
  auto l = [&](size_t i) -> uint32_t { return w(i) << 16 | w(i + 2); };
  if (in < 0) {
    const uint32_t place = 0xFF0000 | where;
    auto ours = [&](uint32_t address) { return (address & 0xFFFFFF) >= 0xE00000 && ((address & 0xFFFF) | 0xFF0000) == place; };
    for (size_t i = 0x200; i + 8 <= end; i += 2) {
      const uint32_t op = w(i);
      if (op == 0x11FC && ours(uint32_t(int32_t(int16_t(w(i + 4)))))) all.push_back(int(w(i + 2) & 0xFF));
      else if (op == 0x13FC && ours(l(i + 4))) all.push_back(int(w(i + 2) & 0xFF));
      else if (op == 0x31FC || op == 0x33FC) {
        const uint32_t at = op == 0x31FC ? uint32_t(int32_t(int16_t(w(i + 4)))) : l(i + 4);
        if (ours(at + 1)) all.push_back(int(w(i + 2) & 0xFF));
        else if (ours(at)) all.push_back(int(w(i + 2) >> 8));
      } else if ((op & 0xFFF8) == 0x11C0 || (op & 0xFFF8) == 0x13C0) {
        // MOVEQ #n, Dx; MOVE.B Dx, (place)
        const uint32_t at = (op & 0xFFF8) == 0x11C0 ? uint32_t(int32_t(int16_t(w(i + 2)))) : l(i + 2);
        const uint32_t q = i >= 2 ? w(i - 2) : 0;
        if (ours(at) && (q & 0xF100) == 0x7000 && ((q >> 9) & 7) == (op & 7)) all.push_back(int(q & 0xFF));
      }
    }
  } else {
    const uint32_t to = where & 0xFFFFFF, inside = inRom(to);
    for (size_t i = 0x200; i + 6 <= end; i += 2) {
      const uint32_t op = w(i);
      uint32_t target = ~0u, near = ~0u;  // near: said by how far it is from here
      if (op == 0x4EB9 || op == 0x4EF9) target = l(i + 2) & 0xFFFFFF;
      else if (op == 0x4EB8 || op == 0x4EF8) target = uint32_t(int32_t(int16_t(w(i + 2)))) & 0xFFFFFF;
      else if (op == 0x4EBA || op == 0x4EFA || op == 0x6100 || op == 0x6000) near = uint32_t(i + 2 + uint32_t(int32_t(int16_t(w(i + 2))))) & 0xFFFFFF;
      else if ((op & 0xFF00) == 0x6100 || (op & 0xFF00) == 0x6000) near = uint32_t(i + 2 + uint32_t(int32_t(int8_t(op & 0xFF)))) & 0xFFFFFF;
      if (target != to && near != inside) continue;
      if (stacked) {
        const uint32_t one = w(i - 2), two = w(i - 4), three = w(i - 6);
        const bool wide = in == 19;
        if (two == (wide ? 0x4878u : 0x3F3Cu)) all.push_back(int(one & 0xFF));                                                                   // PEA n / MOVE.W #n, -(A7)
        else if (wide && three == 0x2F3C && !two) all.push_back(int(one & 0xFF));                                                                 // MOVE.L #n, -(A7)
        else if ((one & 0xFFF8) == (wide ? 0x2F00u : 0x3F00u) && (two & 0xF100) == 0x7000 && ((two >> 9) & 7) == (one & 7)) all.push_back(int(two & 0xFF));  // MOVEQ #n, Dx; MOVE Dx, -(A7)
        else if (one == (wide ? 0x42A7u : 0x4267u)) all.push_back(0);
        continue;
      }
      // The constant put into the register right before, or one short instruction before that.
      for (size_t back = 2; back <= 6 && back <= i; back += 2) {
        const uint32_t q = w(i - back);
        if ((q & 0xF100) == 0x7000 && int((q >> 9) & 7) == in) {
          all.push_back(int(q & 0xFF));
          break;
        }
        if (back == 4 && (q == (0x103Cu | uint32_t(in) << 9) || q == (0x303Cu | uint32_t(in) << 9))) {
          all.push_back(int(w(i - 2) & 0xFF));
          break;
        }
        if (back == 6 && q == (0x203Cu | uint32_t(in) << 9)) {
          all.push_back(int(w(i - 2) & 0xFF));
          break;
        }
      }
    }
  }
  std::sort(all.begin(), all.end());
  all.erase(std::unique(all.begin(), all.end()), all.end());
  return all;
}

// Electronic Arts Canada's sound program (FIFA, NBA Live, Skitchin', Rugby World Cup 95): one function starts whatever lies at
// the address it is given. A song: 2, its tempo, how many parts (16 bits); for each of them where it is from here and what it
// plays on (16 bits each). The first part follows right behind that list.
bool Genesis::stored(Stored& out) const {
  if (zWatch_ || !rom_) return false;
  const auto& b = *rom_;
  const size_t end = std::min<size_t>(b.size(), 0x400000) & ~size_t(1);
  auto w = [&](size_t i) { return size_t(b[i]) << 8 | b[i + 1]; };
  out = Stored();
  // MOVEM.L ..., -(A7) / MOVEA.L A0, A1 / ADDQ.L #1, x(A5) / OR.L x(A5), D0 / MOVE.L D0, D6; a little before it MOVEA.L 4(A7), A0.
  for (size_t i = 0x240; i + 16 <= end && !out.function; i += 2) {
    if (b[i] != 0x48 || b[i + 1] != 0xE7 || w(i + 4) != 0x2248 || w(i + 6) != 0x52AD || w(i + 10) != 0x80AD || w(i + 8) != w(i + 12) || w(i + 14) != 0x2C00) continue;
    for (size_t back = 6; back <= 0x40; back += 2) {
      if (w(i - back) != 0x206F || w(i - back + 2) != 4) continue;
      out.function = uint32_t(i - back);
      break;
    }
  }
  if (!out.function) return false;
  // What its A5 has to be: MOVEA.L #x, A5 right before one of its functions is called. (FIFA's stays the same all the time.)
  std::map<uint32_t, int> bases;
  for (size_t i = 0x200; i + 24 <= end; i += 2) {
    if (w(i) != 0x2A7C) continue;
    for (size_t k = i + 6; k <= i + 14; k += 2) {
      if (w(k) != 0x4EB9) continue;
      const uint32_t to = uint32_t(w(k + 2) << 16 | w(k + 4));
      if (to + 0x800 > out.function && to < out.function + 0x800) ++bases[uint32_t(w(i + 2) << 16 | w(i + 4))];
      break;
    }
  }
  for (const auto& [base, times] : bases) if (times >= 2 && (!out.base || times > bases[out.base])) out.base = base;
  for (size_t i = 0x200; i + 0x60 < end && out.songs.size() < 400; i += 2) {
    const size_t parts = w(i + 2);
    if (b[i] != 2 || parts < 1 || parts > 24 || w(i + 4) != 4 + 4 * parts) continue;
    size_t last = 0;
    bool good = true;
    for (size_t k = 0; k < parts && good; ++k) {
      const size_t at = w(i + 4 + 4 * k);
      good = at > last && w(i + 6 + 4 * k) < 32 && i + at < end;
      last = at;
    }
    // (Hundreds of the same shape are sounds: a part or two, over in a moment.)
    if (good && (parts >= 4 || last >= 0x200)) out.songs.push_back(int(i));
  }
  return !out.songs.empty();
}

std::vector<ChipWrite> Genesis::standing() const {
  std::vector<ChipWrite> out;
  // As the search sees them.
  for (int ch = 0; ch < 6; ++ch) {
    const int half = ch / 3, c = ch % 3;
    out.push_back({0, uint16_t(ch), s.ym[half][0xA4 + c]});
    out.push_back({0, uint16_t(0x06 + ch), s.ym[half][0xA0 + c]});
    out.push_back({0, uint16_t(0x26 + ch), s.keys[ch]});
  }
  out.push_back({0, 0x0F, uint8_t(s.ym[0][0x2B] & 0x80)});
  for (int k = 0x10; k <= 0x1D; ++k) if (k != 0x17) out.push_back({0, uint16_t(k), s.psg[k]});
  // For the file: every key up, then the YM2612's registers, then the SN76489's.
  for (const uint8_t c : {0, 1, 2, 4, 5, 6}) out.push_back({0, 0x2028, c});
  out.push_back({0, 0x2022, s.ym[0][0x22]});
  out.push_back({0, 0x2027, uint8_t(s.ym[0][0x27] & 0xC0)});
  out.push_back({0, 0x202B, s.ym[0][0x2B]});
  for (int half = 0; half < 2; ++half) {
    const uint16_t at = uint16_t(0x2000 | half << 8);
    for (int reg = 0x30; reg < 0xA0; ++reg) if ((reg & 3) != 3) out.push_back({0, uint16_t(at | reg), s.ym[half][reg]});
    for (int c = 0; c < 3; ++c) out.push_back({0, uint16_t(at | (0xA4 + c)), s.ym[half][0xA4 + c]}), out.push_back({0, uint16_t(at | (0xA0 + c)), s.ym[half][0xA0 + c]});
    if (half == 0) for (int c = 0; c < 3; ++c) out.push_back({0, uint16_t(at | (0xAC + c)), s.ym[0][0xAC + c]}), out.push_back({0, uint16_t(at | (0xA8 + c)), s.ym[0][0xA8 + c]});
    for (int reg = 0xB0; reg < 0xB7; ++reg) if ((reg & 3) != 3) out.push_back({0, uint16_t(at | reg), s.ym[half][reg]});
  }
  for (int k = 0x10; k <= 0x1D; ++k) if (k != 0x17) out.push_back({0, uint16_t(0x2200 | k), s.psg[k]});
  if (mars_) mars_->standing(out);
  return out;
}

uint32_t Genesis::note(const ChipWrite& w, uint8_t* r) const {
  if (w.where < 64) {
    r[w.where] = w.value;
    return 0;
  }
  if (w.where == 0x1200) return psgNote(w.value, r);
  if (w.where < 0x1000 || w.where >= 0x1200) return 0;
  const int half = (w.where >> 8) & 1, reg = w.where & 0xFF;
  const uint8_t v = w.value;
  if (half == 0 && reg == 0x2B) {
    r[0x0F] = v & 0x80;
    return 0;
  }
  if (reg >= 0xA4 && reg <= 0xA6) {
    r[0x0C + half] = v;
    return 0;
  }
  if (reg >= 0xA0 && reg <= 0xA2) {
    const int ch = half * 3 + reg - 0xA0;
    r[ch] = r[0x0C + half], r[0x06 + ch] = v;
    return 0;
  }
  if (half == 0 && reg == 0x28) {
    const int c = v & 7;
    if ((c & 3) == 3) return 0;
    const int ch = (c & 4 ? 3 : 0) + (c & 3);
    const uint8_t keys = uint8_t(v >> 4), was = r[0x26 + ch];
    r[0x26 + ch] = keys;
    // A note begins when its keys go down after all were up (the sixth channel playing samples has none).
    if (!keys || was || (ch == 5 && r[0x0F])) return 0;
    const int block = (r[ch] >> 3) & 7, fnum = (r[ch] & 7) << 8 | r[0x06 + ch];
    return fnum ? uint32_t(ch + 1) << 16 | uint32_t(block << 11 | fnum) : 0;
  }
  return 0;
}

std::vector<uint8_t> Genesis::vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const {
  uint8_t st[0x20] = {};
  auto memory = [&](const ChipWrite& w, std::vector<uint8_t>& out) {
    auto psg = [&](uint8_t v) { out.push_back(0x50), out.push_back(v); };
    if (w.where < 64) return true;  // (as the search sees it)
    if (w.where >= 0x1000 && w.where < 0x1200) {
      out.push_back(uint8_t(0x52 + ((w.where >> 8) & 1))), out.push_back(uint8_t(w.where)), out.push_back(w.value);
    } else if (w.where >= 0x4000) {
      // The PWM: which register, its twelve bits.
      static const uint8_t reg[4] = {0x20, 0x30, 0x40, 0x10};
      out.push_back(0xB2), out.push_back(uint8_t(reg[(w.where >> 12 & 7) - 4] | (w.where & 15))), out.push_back(w.value);
    } else if (w.where == 0x1200) {
      psg(w.value);
    } else if (w.where >= 0x2000 && w.where < 0x2200) {
      out.push_back(uint8_t(0x52 + ((w.where >> 8) & 1))), out.push_back(uint8_t(w.where)), out.push_back(w.value);
    } else if (w.where >= 0x2210 && w.where < 0x2220) {
      // The SN76489 as it stood: put in all at once when the last of it is known.
      st[w.where & 0x1F] = w.value;
      if ((w.where & 0x1F) == 0x1D) {
        for (int c = 0; c < 3; ++c) {
          psg(uint8_t(0x80 | c << 5 | (st[0x10 + 2 * c] & 15))), psg(uint8_t(st[0x11 + 2 * c] & 0x3F));
          psg(uint8_t(0x90 | c << 5 | (st[0x18 + c] & 15)));
        }
        psg(uint8_t(0xE0 | (st[0x16] & 7))), psg(uint8_t(0xF0 | (st[0x1B] & 15)));
      }
    }
    return true;
  };
  auto out = vgmOf(standing, writes, from, until, loop, clock_, 0x2C, pal_ ? 7600489 : kFm, 0x52, memory);
  const uint32_t psgClock = pal_ ? 3546893 : 3579545;
  for (int i = 0; i < 4; ++i) out[size_t(0x0C + i)] = uint8_t(psgClock >> (8 * i));
  if (mars_) for (int i = 0; i < 4; ++i) out[size_t(0x70 + i)] = uint8_t(23011361u >> (8 * i));
  out[0x28] = 0x09, out[0x29] = 0x00, out[0x2A] = 16, out[0x2B] = 0;
  return out;
}

} // namespace

std::unique_ptr<ChipMachine> genesis(std::shared_ptr<const std::vector<uint8_t>> rom, int mode) {
  if (!rom || rom->size() < 0x8000 || rom->size() > (6 << 20)) return nullptr;
  // QuackShot's second edition: half a megabyte whose second half the console finds a megabyte up (its head says where it ends).
  if (rom && rom->size() == 0x80000 && (*rom)[0x1A4] == 0 && (*rom)[0x1A5] == 0x13 && (*rom)[0x1A6] == 0xFF && (*rom)[0x1A7] == 0xFF) {
    auto wide = std::make_shared<std::vector<uint8_t>>(size_t(0x140000));
    for (size_t at = 0; at < 0x100000; at += 0x40000) std::copy_n(rom->begin(), 0x40000, wide->begin() + long(at));
    std::copy_n(rom->begin() + 0x40000, 0x40000, wide->begin() + 0x100000);
    rom = std::move(wide);
  }
  return std::make_unique<Genesis>(std::move(rom), mode);
}
// Sold in Europe only: letters, or one digit whose bits are Japan, Japan (50), America, Europe.
bool genesisPal(const std::vector<uint8_t>& rom) {
  if (rom.size() < 0x200) return false;
  std::string said;
  for (int i = 0x1F0; i < 0x1F3; ++i) if (std::isalnum(rom[size_t(i)])) said += char(rom[size_t(i)]);
  if (said == "E") return true;
  if (said.size() != 1 || said == "J" || said == "U") return false;
  const char c = said[0];
  const int bits = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 4;
  return (bits & 8) && !(bits & 5);
}
std::string genesisTold(const ChipMachine& m) { return static_cast<const Genesis&>(m).told(); }
int genesisMode(const ChipMachine& m) { return static_cast<const Genesis&>(m).mode(); }

} // namespace gamemusic
