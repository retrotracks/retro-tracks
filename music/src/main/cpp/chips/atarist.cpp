// Atari ST: the computer with 1 MB, its operating system (the user's own file) and a disk drive. The disk is started as at home,
// without picture or sound, and what the program writes to the sound chip (Yamaha's YM2149) is watched: see watch.h.
// The writes the search sees: 0 to 13 the chip's registers, 0xE00 and 0xF00 a note (as on an MSX).
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <numeric>
#include <set>

#include "boardcore.h"
#include "m68000.h"
#include "stdisk.h"
#include "watch.h"

namespace gamemusic {
namespace {

constexpr double kStClock = 8021247.0;
constexpr uint64_t kStNever = ~uint64_t(0);
constexpr uint32_t kStRam = 0x100000;
constexpr uint64_t kStLine = 512, kStFrame = 313 * 512, kStFrame60 = 263 * 508;       // 50 pictures a second
constexpr uint64_t kStTurn = 1604249;                         // the disk: five turns a second
constexpr double kStMs = kStClock / 1000;

struct StTimer {
  uint8_t control, data, live, count;  // data: for the next round, live: this one's
  uint64_t base;                       // when this round began, in 65536ths of a clock
  uint64_t next;                       // when it is over; kStNever = nobody asks
};

enum class Fd : uint8_t { Idle, Spin, Step, Settle, Find, Id, Mark, Data, Index, Whole, End };

struct StCore : M68Core {
  uint64_t event, frameAt, lineAt;     // what comes next; when this picture began; the next line's interrupt
  uint32_t frame;
  bool vbl, asks;                      // the picture's interrupt waits; the timer chip asks
  uint8_t video[0x10], shifter[0x40], memory;
  uint32_t base;                       // where this picture is shown from
  uint8_t mfp[24];
  uint16_t ier, ipr, isr, imr;         // the higher byte: A
  StTimer timer[4];
  uint8_t select, ay[16];
  Squares squares;
  uint32_t gates;                      // notes begun
  uint64_t sampled;                    // a recording is played by changing the volumes: when the last one was, ...
  uint32_t row, rows, toldAt;          // ... what the last 32 were, how many there have been, at which one was told last
  uint64_t heardAt;
  // The keyboard's processor.
  uint8_t aciaControl, aciaData, aciaHeld[64], told[12];
  bool aciaFull;
  int held, need, have, skip;
  uint64_t keyAt;                      // the next byte comes
  uint8_t mouse, stick, joy[2], down;  // which ways it reports; what is pressed; the key that is down
  uint8_t midi;
  // The way from the disk into memory.
  uint16_t dmaMode, dmaCount;
  uint32_t dmaAt;
  uint8_t fifo[16], dmaStatus;
  int fifoMany, dmaIn;
  // The drive's controller.
  Fd fd;
  uint8_t command, status, track, sector, data, heads[2], marks, id[6];
  uint8_t inside, changing;             // which disk is in the first drive; one that is on its way in, + 1
  uint64_t changed;                    // when that began
  uint16_t read_[4][2][86];            // the sectors that were read, of every disk
  uint64_t news;                       // when one was read for the first time
  bool intrq, inward, motor;
  uint64_t fdAt, motorOff, talked;     // when the present wait is over; ...; the last command
  double cellAt, cellTime;             // when the next cell passes
  uint32_t cell, turns, bytes, size, window, noise;
  uint16_t shift, sum;
  int cells;
  uint32_t asking;                     // since which picture somebody presses keys
  uint32_t tuneFrom, tuneLast;         // the pictures a tune began in and was last heard in
  uint8_t ram[kStRam];
};

struct StLoaded {
  uint64_t file;
  std::vector<uint8_t> state;
};
std::mutex stLoadedLock;
std::vector<StLoaded> stLoadedLately;

class AtariSt final : public M68000<AtariSt, StCore> {
public:
  AtariSt(std::shared_ptr<const std::vector<uint8_t>> file, bool pal) : file_(std::move(file)), rom_(atariStRom()), line_(pal ? 512 : 508), shows_(pal ? 63 : 34) {
    if (rom_.size() != 0x30000 && rom_.size() != 0x40000) return;
    // (The program in the machine is the same everywhere; one word in it says for which country it is, and so whether 50 or 60
    // pictures a second are shown. A game from Europe may wait for ever for the 50.)
    rom_[0x1D] = pal ? 7 : 0;
    romAt_ = rom_.size() == 0x30000 ? 0xFC0000 : 0xE00000;
    // (Several disks: "STDISKS", how many, and before each its size.)
    const std::vector<uint8_t>& f = *file_;
    if (f.size() > 16 && !std::memcmp(f.data(), "STDISKS", 8)) {
      auto l = [&](size_t i) { return i + 4 <= f.size() ? size_t(f[i] | f[i + 1] << 8 | f[i + 2] << 16) | size_t(f[i + 3]) << 24 : size_t(0); };
      size_t at = 12;
      for (size_t i = 0, n = std::min<size_t>(l(8), 4); i < n; ++i) {
        const size_t size = l(at);
        at += 4;
        if (size > f.size() - at) break;
        StDisk d;
        if (stDiskFrom(std::vector<uint8_t>(f.begin() + long(at), f.begin() + long(at + size)), d)) disks_.push_back(std::move(d));
        at += size;
      }
    } else if (StDisk d; stDiskFrom(f, d)) {
      disks_.push_back(std::move(d));
    }
    good_ = !disks_.empty();
    if (good_) power();
  }
  bool good() const { return good_; }

  void power() override {
    if (!loaded_.empty()) { back(loaded_); return; }
    std::memset(static_cast<void*>(&s), 0, sizeof s);
    writes_.clear();
    std::memcpy(s.ram, rom_.data(), 8);
    // (The memory has been measured: as after the reset button.)
    put32(0x420, 0x752019F3), put32(0x43A, 0x237698AA), put32(0x51A, 0x5555AAAA), put32(0x42E, kStRam), s.ram[0x424] = s.memory = 5;
    s.aciaControl = 0, s.mouse = 8, s.stick = 0x14, s.keyAt = kStNever;
    s.fdAt = s.motorOff = kStNever, s.window = 12345, s.data = 0;
    for (StTimer& t : s.timer) t.next = kStNever;
    for (int i = 0; i < 16; ++i) s.ay[i] = i == 7 ? 0x3F : 0;
    s.lineAt = line_, s.event = 0, s.dmaStatus = 1;
    s.sr = 0x2700, s.a[7] = put(0), cyc = 0, bad_ = 0;
    jump(put(4));
    s.clock = 64;
    const uint64_t file = numberOf() ^ line_;
    {
      std::lock_guard<std::mutex> hold(stLoadedLock);
      for (const StLoaded& l : stLoadedLately) if (l.file == file) loaded_ = l.state;
    }
    if (!loaded_.empty()) { back(loaded_); return; }
    boot();
    keep(loaded_);
    std::lock_guard<std::mutex> hold(stLoadedLock);
    if (stLoadedLately.size() >= 4) stLoadedLately.erase(stLoadedLately.begin());
    stLoadedLately.push_back({file, loaded_});
  }

  uint64_t clock() const override { return s.clock; }
  double clocksASecond() const override { return kStClock; }
  double clocksAFrame() const override { return double(frame()); }
  void sit(int hands, int) override { hands_ = hands; }
  int hands() const override { return hands_; }
  void keep(std::vector<uint8_t>& state) const override {
    state.resize(sizeof s);
    std::memcpy(state.data(), static_cast<const void*>(&s), sizeof s);
  }
  void back(const std::vector<uint8_t>& state) override {
    if (state.size() == sizeof s) std::memcpy(static_cast<void*>(&s), state.data(), sizeof s);
    writes_.clear();
  }
  void run(uint64_t until, Watch* watch) override {
    see_ = watch;
    if (watch && watch->player) near(watch->player);
    go(until);
    see_ = nullptr;
  }
  void rest() override {
    s.pc = kRest, s.stopped = false;
    setSR(fS | 0x0300);
  }
  bool resting() const override { return s.pc == kRest; }
  void still(bool on) override { still_ = on; }
  bool arrive(uint32_t function, uint64_t most) override {
    for (const uint64_t until = s.clock + most; s.clock < until && !s.lost;) {
      if (s.pc == function) return s.a[7] += 4, true;
      run(s.clock + 1, nullptr);
    }
    return false;
  }
  bool call(uint32_t function, const uint8_t* r, uint64_t highs, uint64_t most) override {
    if (highs >> 58) return false;
    if (tracing && tracing->player) near(tracing->player);
    const uint32_t before = s.a[7];
    if (highs >> 57 & 1) {
      s.a[7] -= 8;
      for (uint32_t i = 0; i < 8; ++i) s.ram[(s.a[7] + i) & (kStRam - 1)] = r[i];
    } else {
      for (int i = 0; i < 8; ++i) s.d[i] = (s.d[i] & 0xFFFF0000u) | r[i] | (highs >> 56 & 1 && i < 7 ? uint32_t(highs >> (8 * i) & 0xFF) << 8 : 0);
    }
    s.stopped = false;
    cyc = 0;
    push32(kRest);
    const uint32_t sp = s.a[7];
    jump(function);
    s.clock += cyc;
    const uint64_t until = s.clock + most;
    while (s.clock < until && !s.lost) {
      see_ = tracing;
      go(s.clock + 1);
      see_ = nullptr;
      if (s.pc == kRest && s.a[7] >= sp + 4) return s.a[7] = before, true;
    }
    return false;
  }
  void place(uint8_t* registers, int, int number) const override {
    for (int i = 0; i < 4; ++i) registers[i] = uint8_t(uint32_t(number) >> (8 * (3 - i)));
  }
  // Places are 16 bits wide in the search: those of the 64 KB around the player.
  int often() const override { return 7; }
  void near(uint32_t player) override { window_ = (player & 0xFFFFFF) - 0x8000; }
  uint32_t placeOf(uint16_t place) const { return (window_ + uint16_t(place - uint16_t(window_))) & (kStRam - 1); }
  void poke(uint16_t place, uint8_t v) override { s.ram[placeOf(place)] = v; }
  uint8_t peek(uint16_t place) const override { return s.ram[placeOf(place)]; }
  int registers() const override { return 8; }
  std::vector<int> handed(uint32_t where, int in) const override;
  uint32_t twin(uint32_t function) const override { return function; }
  std::vector<uint64_t> twins(uint32_t, uint64_t) override { return {}; }
  uint8_t cartridge(uint32_t where) const override { return s.ram[where & (kStRam - 1)]; }
  bool wideTables() const override { return true; }
  int loose() const override { return 2; }
  bool lost() const override { return s.lost; }
  std::vector<ChipWrite>& writes() override { return writes_; }
  double pace() const override {
    for (const StTimer& t : s.timer) if (t.next != kStNever && period(t) > 2000 * 65536.0) return period(t) / 65536;
    return 0;
  }

  bool chip(const ChipWrite& w) const override { return w.where < 14 || w.where >= 0xE00; }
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
  void heard(const ChipWrite& w) override {
    if (w.where < 14) s.ay[w.where] = w.value;
  }
  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    for (int i = 0; i < 13; ++i) out.push_back({0, uint16_t(i), s.ay[i]});
    if ((s.ay[8] | s.ay[9] | s.ay[10]) & 16) out.push_back({0, 13, s.ay[13]});
    return out;
  }
  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const override {
    auto memory = [](const ChipWrite& w, std::vector<uint8_t>& out) {
      if (w.where < 14) out.insert(out.end(), {0xA0, uint8_t(w.where), w.value});
      return true;
    };
    auto out = vgmOf(standing, writes, from, until, loop, kStClock, 0x74, uint32_t(kStClock / 4 + 0.5), 0xA0, memory);
    out[0x78] = 0x10, out[0x79] = 1;  // (a YM2149)
    return out;
  }

  // --- For the processor ---
  uint32_t functionAt(uint32_t pc) const { return pc; }
  uint8_t stacked(int at) const { return s.ram[(s.a[7] + uint32_t(at)) & (kStRam - 1)]; }
  void looked(uint32_t a, int n) {
    if (a >= kStRam) return;
    wild += a < 0x100;
    if (a - window_ < 0x10000) for (int i = 0; i < n; ++i) see_->read(uint16_t(a + uint32_t(i)));
    if (see_->wide) for (int i = 0; i < n; ++i) see_->cartridge(a + uint32_t(i));
  }
  void wrote(uint32_t a, uint32_t v, int n) {
    if (a < kStRam) {
      if (a - window_ >= 0x10000) return;
      see_->now = s.clock;
      for (int i = 0; i < n; ++i) see_->write(uint16_t(a + uint32_t(i)), uint8_t(v >> (8 * (n - 1 - i))));
    } else if ((a & 0xFFFF00) == 0xFF8800 && ((a & 2) || n == 4) && s.select < 14) {
      see_->now = s.clock;
      see_->sound();
    }
  }
  void reset() {}
  void excepted(int vector, uint32_t at) {
    if (faults_ <= 0 || vector == 9 || s.pc >= romAt_) return;
    char why[60];
    std::snprintf(why, sizeof why, "FAULT %d, %06X, handler %06X,", vector, at, put(uint32_t(vector) * 4));
    --faults_, trail(why);
  }

  uint8_t read8(uint32_t a) {
    if (a < kStRam) return a < 0x800 && !(s.sr & fS) ? fault(2, a, true), uint8_t(0) : s.ram[a];
    if (a >= romAt_ && a < romAt_ + rom_.size()) return rom_[a - romAt_];
    if (a >= 0xFF8000 && (s.sr & fS)) return in(a);
    if (a < 0x400000 || (a >= 0xFA0000 && a < 0xFC0000)) return 0xFF;
    return fault(2, a, true), uint8_t(0);
  }
  uint16_t read16(uint32_t a) {
    if (a < kStRam && (a >= 0x800 || (s.sr & fS))) return uint16_t(s.ram[a] << 8 | s.ram[a + 1]);
    if (a >= romAt_ && a < romAt_ + rom_.size()) return uint16_t(rom_[a - romAt_] << 8 | rom_[a - romAt_ + 1]);
    if ((a & 0xFFFFFE) == 0xFF8604 && (s.sr & fS)) return dmaRead();
    if ((a & 0xFFFFFE) == 0xFF8606 && (s.sr & fS)) return uint16_t((s.dmaStatus & 1) | (s.dmaCount ? 2 : 0));
    const uint16_t high = read8(a);
    return uint16_t(high << 8 | read8(a + 1));
  }
  void write8(uint32_t a, uint8_t v) {
    if (a < kStRam) {
      if (a < 8 || (a < 0x800 && !(s.sr & fS))) return fault(2, a, false);
      s.ram[a] = v;
    } else if (a >= 0xFF8000 && (s.sr & fS)) {
      out(a, v);
    } else if (a >= 0x400000) {
      fault(2, a, false);
    }
  }
  void write16(uint32_t a, uint16_t v) {
    if (a < kStRam && a >= 0x800) { s.ram[a] = uint8_t(v >> 8), s.ram[a + 1] = uint8_t(v); return; }
    if ((a & 0xFFFFFE) == 0xFF8604 && (s.sr & fS)) return dmaWrite(v);
    if ((a & 0xFFFFFE) == 0xFF8606 && (s.sr & fS)) return dmaChoose(v);
    if ((a & 0xFFFF00) == 0xFF8800) return write8(a, uint8_t(v >> 8));  // (the chip hangs at the upper half of the bus)
    write8(a, uint8_t(v >> 8));
    if (!bad_) write8(a + 1, uint8_t(v));
  }

private:
  std::shared_ptr<const std::vector<uint8_t>> file_;
  std::vector<uint8_t> rom_;
  uint64_t line_, shows_;  // clocks a line; the first line of the picture
  uint64_t frame() const { return line_ == 512 ? kStFrame : kStFrame60; }
  uint32_t romAt_ = 0xFC0000, window_ = 0;
  std::vector<StDisk> disks_;
  std::vector<uint8_t> loaded_;
  std::vector<ChipWrite> writes_;
  bool good_ = false, still_ = false, loading_ = false;
  int hands_ = 0;
  // The desktop: which program is to be started there.
  std::vector<StFile> programs_;
  int choice_ = -1;
  uint64_t deskAt_ = kStNever;  // since when the desktop is there
  bool began_ = false;

  uint64_t numberOf() const {
    uint64_t h = 0xCBF29CE484222325ull ^ file_->size();
    for (const uint8_t b : *file_) h = (h ^ b) * 0x100000001B3ull;
    return h;
  }
  void put32(uint32_t a, uint32_t v) { for (int i = 0; i < 4; ++i) s.ram[a + uint32_t(i)] = uint8_t(v >> (24 - 8 * i)); }
  uint32_t put(uint32_t a) const { return uint32_t(s.ram[a]) << 24 | uint32_t(s.ram[a + 1]) << 16 | uint32_t(s.ram[a + 2]) << 8 | s.ram[a + 3]; }

  // --- What is asked of the chips ---
  uint8_t in(uint32_t a) {
    if (a < 0xFF8800) {
      if (a >= 0xFF8240 && a < 0xFF8280) return s.shifter[a - 0xFF8240];
      switch (a) {
        case 0xFF8001: return s.memory;
        case 0xFF8201: case 0xFF8203: case 0xFF820A: return s.video[a & 15];
        case 0xFF8205: return uint8_t(shown() >> 16);
        case 0xFF8207: return uint8_t(shown() >> 8);
        case 0xFF8209: return uint8_t(shown());
        case 0xFF8604: return uint8_t(dmaRead() >> 8);
        case 0xFF8605: return uint8_t(dmaRead());
        case 0xFF8606: return 0;
        case 0xFF8607: return uint8_t((s.dmaStatus & 1) | (s.dmaCount ? 2 : 0));
        case 0xFF8609: return uint8_t(s.dmaAt >> 16);
        case 0xFF860B: return uint8_t(s.dmaAt >> 8);
        case 0xFF860D: return uint8_t(s.dmaAt);
        default: return 0xFF;
      }
    }
    if (a < 0xFF8900) return a & 3 ? 0xFF : s.select == 14 || s.select < 14 ? s.ay[s.select & 15] : 0xFF;
    if (a >= 0xFFFA00 && a < 0xFFFA40) return a & 1 ? mfpRead(int(a - 0xFFFA00) >> 1) : uint8_t(0xFF);
    if (a >= 0xFFFC00 && a < 0xFFFE00) {
      if (a >= 0xFFFC20) return 0xFF;
      switch (a & 6) {
        case 0: return uint8_t(2 | (s.aciaFull ? 1 : 0) | (s.aciaFull && (s.aciaControl & 0x80) ? 0x80 : 0));
        case 2:
          s.aciaFull = false, lines();
          return s.aciaData;
        case 4: return 2;
        default: return 0;
      }
    }
    return fault(2, a, true), uint8_t(0);
  }
  void out(uint32_t a, uint8_t v) {
    if (a < 0xFF8800) {
      if (a >= 0xFF8240 && a < 0xFF8260) { s.shifter[a - 0xFF8240] = a & 1 ? v & 0x77 : v & 7; return; }
      switch (a) {
        case 0xFF8001: s.memory = v; break;
        case 0xFF8201: case 0xFF8203: case 0xFF820A: s.video[a & 15] = v; break;
        case 0xFF8260: s.shifter[0x20] = v & 3; break;
        case 0xFF8605: dmaWrite(v); break;
        case 0xFF8607: dmaChoose(uint16_t((s.dmaMode & 0xFF00) | v)); break;
        case 0xFF8606: dmaChoose(uint16_t((s.dmaMode & 0xFF) | v << 8)); break;
        case 0xFF8609: s.dmaAt = (s.dmaAt & 0x00FFFF) | uint32_t(v) << 16; break;
        case 0xFF860B: s.dmaAt = (s.dmaAt & 0xFF00FF) | uint32_t(v) << 8; break;
        case 0xFF860D: s.dmaAt = (s.dmaAt & 0xFFFF00) | v; break;
        default: break;
      }
      return;
    }
    if (a < 0xFF8900) {
      if (a & 1) return;
      if (!(a & 2)) s.select = v;
      else if (s.select < 16) sound(s.select, v);
      return;
    }
    if (a >= 0xFFFA00 && a < 0xFFFA40) {
      if (a & 1) mfpWrite(int(a - 0xFFFA00) >> 1, v);
      return;
    }
    if (a >= 0xFFFC00 && a < 0xFFFE00) {
      if (a >= 0xFFFC20) return;
      if ((a & 7) == 0) s.aciaControl = v, lines();
      else if ((a & 7) == 2) keyboard(v);
      return;
    }
    fault(2, a, false);
  }
  // Which place is shown at this moment: programs wait for a line of the picture.
  uint32_t shown() const {
    const uint64_t in = (s.clock + cyc - s.frameAt) % frame(), line = in / line_, x = in % line_;
    if (line < shows_) return s.base;
    if (line >= shows_ + 200) return s.base + 32000;
    return s.base + uint32_t(line - shows_) * 160 + (x < 56 ? 0u : x >= 376 ? 160u : uint32_t(x - 56) / 2 & ~1u);
  }

  // --- Sound ---
  void sound(uint8_t reg, uint8_t v) {
    static const uint8_t bits[16] = {0xFF, 15, 0xFF, 15, 0xFF, 15, 31, 0xFF, 31, 31, 31, 0xFF, 0xFF, 15, 0xFF, 0xFF};
    s.ay[reg] = v & bits[reg];
    if (reg >= 14) return;
    writes_.push_back({s.clock, reg, uint8_t(v & bits[reg])});
    s.squares.dirty = s.clock + 1;
    if (reg < 8 || reg > 10) return;
    // Recordings: volumes written thousands of times a second. They have no notes; so that the search can follow one and see where it
    // starts over, places in it are told that are known by what lies right before them.
    if (s.clock - s.sampled > 24000) s.row = s.rows = s.toldAt = 0;
    s.sampled = s.clock, ++s.rows;
    s.row = s.row << 1 ^ (uint32_t(s.ay[reg]) * 4 + reg + 1) * 2654435761u >> 7;
    if (s.rows > 600 && s.rows > s.toldAt + 1500 && (s.row >> 12 & 0xFFF) == 0x5A5) s.toldAt = s.rows, tell(3, uint16_t(0x8000 | (s.row * 2654435761u >> 17)));
  }
  void tell(int voice, uint16_t pitch) {
    if (!s.tuneLast || s.frame > s.tuneLast + 100) s.tuneFrom = s.frame;
    s.tuneLast = s.frame;
    writes_.push_back({s.clock, 0xE00, uint8_t(pitch >> 8)}), writes_.push_back({s.clock, uint16_t(0xF00 | voice), uint8_t(pitch)});
    ++s.gates, s.heardAt = s.clock;
  }

  // --- The timers and interrupts (68901) ---
  static double tick(int control) {
    static const int by[8] = {0, 4, 10, 16, 50, 64, 100, 200};
    return by[control & 7] * (kStClock / 2457600) * 65536;
  }
  static double period(const StTimer& t) { return tick(t.control) * (t.live ? t.live : 256); }
  static int channel(int timer) { return timer == 0 ? 13 : timer == 1 ? 8 : timer == 2 ? 5 : 4; }
  bool counts(const StTimer& t) const { return t.control >= 1 && t.control <= 7; }
  // When a timer's round is over, where its interrupt is wanted.
  void plan(int i) {
    StTimer& t = s.timer[i];
    if (!counts(t) || !(s.ier >> channel(i) & 1)) { t.next = kStNever; return; }
    const uint64_t now = s.clock << 16, p = uint64_t(period(t));
    if (now >= t.base + p) t.base += (now - t.base) / p * p;
    t.next = t.base + p;
    s.event = std::min(s.event, (t.next >> 16) + 1);
  }
  void plans() { for (int i = 0; i < 4; ++i) plan(i); }
  uint8_t left(int i) const {
    const StTimer& t = s.timer[i];
    if (!counts(t)) return t.count;
    const uint64_t now = (s.clock + cyc) << 16;
    const double in = std::fmod(double(now - std::min(now, t.base)), period(t));
    return uint8_t(int(t.live ? t.live : 256) - int(in / tick(t.control)));
  }
  void control(int i, uint8_t v) {
    StTimer& t = s.timer[i];
    if (v == t.control) return;
    const uint8_t stood = left(i);
    if (counts(t)) t.count = stood;
    const uint8_t was = t.control;
    t.control = v;
    if (counts(t)) {
      // (It goes on from where it stood.)
      t.live = t.data;
      const int whole = t.live ? t.live : 256, at = t.count ? t.count : 256;
      t.base = (s.clock << 16) - uint64_t(tick(v) * std::max(0, whole - at));
      if (!was) t.base += 4 * 65536;
    }
    plan(i);
  }
  void timerData(int i, uint8_t v) {
    StTimer& t = s.timer[i];
    t.data = v;
    if (!t.control) t.count = t.live = v;
    else if (t.next == kStNever) t.live = v;
  }
  void over(int i) {
    StTimer& t = s.timer[i];
    t.base = t.next, t.live = t.data;
    t.next = t.base + uint64_t(period(t));
    pend(channel(i));
  }
  void pend(int ch) {
    if (s.ier >> ch & 1) s.ipr = uint16_t(s.ipr | 1 << ch), weigh();
  }
  void weigh() {
    const uint16_t wants = s.ipr & s.imr;
    s.asks = wants && (std::bit_width(wants) > std::bit_width(s.isr));
  }
  int answered() {
    const int ch = std::bit_width(uint16_t(s.ipr & s.imr)) - 1;
    s.ipr = uint16_t(s.ipr & ~(1 << ch));
    if (s.mfp[11] & 8) s.isr = uint16_t(s.isr | 1 << ch);
    weigh();
    return (s.mfp[11] & 0xF0) | ch;
  }
  // The lines from outside: bit 7 a color screen, 5 the disk's controller, 4 the keyboard (0 = asks).
  uint8_t outside() const { return uint8_t(0x80 | 0x40 | 0x08 | 0x06 | (s.intrq ? 0 : 0x20) | (s.aciaFull && (s.aciaControl & 0x80) ? 0 : 0x10)); }
  void lines() {
    const uint8_t now = outside(), was = s.mfp[0];
    s.mfp[0] = now;
    for (const auto& [bit, ch] : {std::pair{5, 7}, std::pair{4, 6}}) {
      const bool a = was >> bit & 1, b = now >> bit & 1, rising = s.mfp[1] >> bit & 1;
      if (a != b && b == rising) pend(ch);
    }
  }
  uint8_t mfpRead(int r) {
    switch (r) {
      case 0: return uint8_t((outside() & ~s.mfp[2]) | (s.mfp[23] & s.mfp[2]));
      case 3: return uint8_t(s.ier >> 8);
      case 4: return uint8_t(s.ier);
      case 5: return uint8_t(s.ipr >> 8);
      case 6: return uint8_t(s.ipr);
      case 7: return uint8_t(s.isr >> 8);
      case 8: return uint8_t(s.isr);
      case 9: return uint8_t(s.imr >> 8);
      case 10: return uint8_t(s.imr);
      case 12: return s.timer[0].control;
      case 13: return s.timer[1].control;
      case 14: return uint8_t(s.timer[2].control << 4 | s.timer[3].control);
      case 15: case 16: case 17: case 18: return left(r - 15);
      case 21: return 0;
      case 22: return 0x80;
      default: return r < 23 ? s.mfp[r] : 0xFF;
    }
  }
  void mfpWrite(int r, uint8_t v) {
    switch (r) {
      case 0: s.mfp[23] = v; return;
      case 3: s.ier = uint16_t((s.ier & 0xFF) | v << 8), s.ipr &= s.ier, weigh(), plans(); return;
      case 4: s.ier = uint16_t((s.ier & 0xFF00) | v), s.ipr &= s.ier, weigh(), plans(); return;
      case 5: s.ipr &= uint16_t(v << 8 | 0xFF), weigh(); return;
      case 6: s.ipr &= uint16_t(0xFF00 | v), weigh(); return;
      case 7: s.isr &= uint16_t(v << 8 | 0xFF), weigh(); return;
      case 8: s.isr &= uint16_t(0xFF00 | v), weigh(); return;
      case 9: s.imr = uint16_t((s.imr & 0xFF) | v << 8), weigh(); return;
      case 10: s.imr = uint16_t((s.imr & 0xFF00) | v), weigh(); return;
      case 11:
        s.mfp[11] = v;
        if (!(v & 8)) s.isr = 0, weigh();
        return;
      case 12: control(0, v & 15); return;
      case 13: control(1, v & 15); s.event = 0; return;
      case 14: control(2, v >> 4 & 7), control(3, v & 7); return;
      case 15: case 16: case 17: case 18: timerData(r - 15, v); return;
      default: if (r < 23) s.mfp[r] = v; return;
    }
  }

  // --- The keyboard, the mouse and the sticks: a processor of their own at the end of a cable ---
  static constexpr uint64_t kByte = 10267;  // clocks a byte takes
  void say(std::initializer_list<uint8_t> row, uint64_t wait = 0) {
    if (s.held + int(row.size()) > 40) return;
    for (const uint8_t v : row) s.aciaHeld[s.held++] = v;
    if (s.keyAt == kStNever) s.keyAt = s.clock + kByte + wait, s.event = std::min(s.event, s.keyAt);
  }
  void keyboard(uint8_t v) {
    if (s.skip) { --s.skip; return; }
    if (!s.have) {
      switch (v) {
        case 0x07: case 0x17: case 0x80: s.need = 1; break;
        case 0x0A: case 0x0B: case 0x0C: case 0x21: case 0x22: s.need = 2; break;
        case 0x20: s.need = 3; break;
        case 0x09: s.need = 4; break;
        case 0x0E: s.need = 5; break;
        case 0x19: case 0x1B: s.need = 6; break;
        default: s.need = 0; break;
      }
    }
    if (s.have < 12) s.told[s.have] = v;
    if (s.have++ < s.need) return;
    s.have = 0;
    switch (s.told[0]) {
      case 0x80: s.held = 0, s.keyAt = kStNever, s.mouse = 8, s.stick = 0x14, say({0xF1}, 400000); break;
      case 0x08: case 0x09: case 0x0A: s.mouse = s.told[0]; break;
      case 0x12: s.mouse = 0x12; break;
      case 0x14: case 0x15: s.stick = s.told[0]; break;
      case 0x17: s.stick = 0x17; break;
      case 0x1A: s.stick = 0x1A; break;
      case 0x0D: say({0xF7, 0, 0, 0, 0, 0}); break;
      case 0x16: say({0xFD, s.joy[0], s.joy[1]}); break;
      case 0x1C: say({0xFC, 0x89, 0x06, 0x01, 0x12, 0x00, 0x00}); break;
      case 0x20: s.skip = s.told[3]; break;
      default:
        if (s.told[0] >= 0x87 && s.told[0] <= 0x9A) say({0xF6, s.mouse, 0, 0, 0, 0, 0, 0});
        break;
    }
  }
  void nextKey() {
    if (s.aciaFull) { s.keyAt = s.clock + 2000; return; }  // (nobody has fetched the last one yet)
    if (!s.held) { s.keyAt = kStNever; return; }
    s.aciaData = s.aciaHeld[0], s.aciaFull = true;
    std::memmove(s.aciaHeld, s.aciaHeld + 1, size_t(--s.held));
    s.keyAt = s.held ? s.clock + kByte : kStNever;
    lines();
  }
  // Fire at a stick or button at the mouse (which share a plug), or a key.
  void fire(int stick, bool on) {
    const uint8_t now = on ? 0x80 : 0;
    if (s.joy[stick] == now) return;
    s.joy[stick] = now;
    if (stick == 1 && s.stick == 0x14) say({0xFF, now});
    if (stick == 0 && s.stick == 0x14 && s.mouse == 0x12) say({0xFE, now});
    if (s.mouse == 8) say({uint8_t(0xF8 | (on ? (stick ? 1 : 2) : 0)), 0, 0});
  }
  void key(uint8_t code) {
    if (s.down) say({uint8_t(s.down | 0x80)});
    s.down = code;
    if (code) say({code});
  }
  void press() {
    const bool asked = s.asking != 0;
    if (!asked && (loading_ || s.frame < 400 || hands_ == kNobody)) return;
    const uint32_t since = asked ? s.frame - s.asking : s.frame - 400, each = asked ? 40 : 150, turn = since / each, at = since % each;
    if (at == 8) fire(0, false), fire(1, false), key(0);
    if (at) return;
    // (A tune that has just begun is heard for a while first: Atomix begins its song after seven seconds.)
    if (!asked && s.tuneLast && s.frame < s.tuneLast + 100 && s.frame < s.tuneFrom + 1000) return;
    uint32_t l = turn % 10;
    if (!asked && hands_) {
      uint32_t h = turn * 2654435761u ^ uint32_t(hands_) * 40503u;
      h ^= h >> 13, h *= 0x5BD1E995u, h ^= h >> 15, l = h % 10;
    }
    // (Asked again and again, somebody tries what else games ask for: two players, the fifth thing, the last keys of a row, a language.)
    static const uint8_t kOthers[10] = {0, 0x06, 0x3F, 0, 0x03, 0x12, 0, 0x15, 0x04, 0x3C};
    if (asked && turn / 10 % 2 && kOthers[l]) { key(kOthers[l]); return; }
    switch (l) {
      case 0: case 3: case 6: fire(1, true); break;
      case 1: case 7: key(0x39); break;  // space
      case 2: key(0x3B); break;          // F1
      case 4: fire(0, true); break;
      case 5: key(0x1C); break;          // return
      case 8: key(0x02); break;          // 1
      default: key(0x01); break;         // escape
    }
  }

  // --- The disk's way into memory ---
  void dmaByte(uint8_t v) {
    if ((s.dmaMode & 0x100) || !s.dmaCount) return;
    s.fifo[s.fifoMany++] = v;
    if (s.fifoMany < 16) return;
    s.fifoMany = 0;
    for (int i = 0; i < 16; ++i) if (const uint32_t at = (s.dmaAt + uint32_t(i)) & 0xFFFFFF; at >= 8 && at < kStRam) s.ram[at] = s.fifo[i];
    s.dmaAt += 16, s.dmaIn += 16;
    if (s.dmaIn >= 512) s.dmaIn = 0, --s.dmaCount;
  }
  void dmaChoose(uint16_t v) {
    if ((v ^ s.dmaMode) & 0x100) s.fifoMany = s.dmaIn = 0, s.dmaCount = 0, s.dmaStatus = 1;
    s.dmaMode = v;
  }
  uint16_t dmaRead() {
    if (s.dmaMode & 0x10) return uint16_t(0xFF00 | (s.dmaCount & 0xFF));
    if (s.dmaMode & 8) return 0xFFFF;
    return uint16_t(0xFF00 | fdRead(s.dmaMode >> 1 & 3));
  }
  void dmaWrite(uint16_t v) {
    if (s.dmaMode & 0x10) s.dmaCount = v & 0xFF;
    else if (!(s.dmaMode & 8)) fdWrite(s.dmaMode >> 1 & 3, uint8_t(v));
  }

  // --- The drive and its controller (WD1772) ---
  // Which drive is chosen; -1: none. Where a game has several disks the second one lies in the second drive.
  int drive() const { return !(s.ay[14] & 2) ? 0 : !(s.ay[14] & 4) && disks_.size() > 1 ? 1 : -1; }
  bool here() const { return drive() >= 0; }
  int disk() const { return drive() ? 1 : s.changing ? -1 : s.inside; }
  uint8_t& head() { return s.heads[drive() == 1]; }
  void change(int to) { s.changing = uint8_t(to + 1), s.changed = s.clock; }
  const StTrack& below() {
    static const StTrack none;
    return here() && disk() >= 0 && head() < 86 ? disks_[size_t(disk())].track[s.ay[14] & 1 ? 0 : 1][head()] : none;
  }
  uint8_t fdRead(int r) {
    if (r == 1) return s.track;
    if (r == 2) return s.sector;
    if (r == 3) return s.data;
    fdGo();
    uint8_t v = s.status;
    if (!(s.command & 0x80) || (s.command & 0xF0) == 0xD0) {
      v &= uint8_t(~0x46);
      if (here()) {
        // (It can't be written to. One that comes out or goes in covers the little window for a moment.)
        const double going = s.changing && !drive() ? double(s.clock - s.changed) / kStMs : -1;
        if (going < 0 || (going > 300 && going < 700)) v |= 0x40;
        if (!head()) v |= 4;
        if (s.motor && (s.clock + cyc) % kStTurn < uint64_t(3.5 * kStMs)) v |= 2;
      }
    }
    if (s.motor) v |= 0x80;
    s.intrq = false, lines();
    return v;
  }
  void fdWrite(int r, uint8_t v) {
    if (r == 1) { s.track = v; return; }
    if (r == 2) { s.sector = v; return; }
    if (r == 3) { s.data = v; return; }
    fdGo();
    s.talked = s.clock;
    if ((v & 0xF0) == 0xD0) {
      // (What it broke off goes on telling its own kind of news; only a drive at rest tells of the disk in it: Archipelagos.)
      if (s.status & 1) s.status &= uint8_t(~1);
      else s.status = 0, s.command = v;
      s.fd = Fd::Idle, s.fdAt = kStNever;
      s.motorOff = s.motor ? s.clock + 9 * kStTurn : kStNever;
      s.intrq = (v & 8) != 0, lines();
      return;
    }
    if (s.status & 1) return;
    s.command = v, s.status = 1, s.intrq = false, lines();
    if (std::getenv("STSAY") && std::atoi(std::getenv("STSAY")) > 1)
      std::fprintf(stderr, "%9.3f pc %06X disk %02X track %d sector %d data %d head %d side %d dma %06X x%d\n", double(s.clock) / kStClock, s.pc, v, s.track, s.sector, s.data, here() ? head() : -1, s.ay[14] & 1 ? 0 : 1, s.dmaAt, s.dmaCount);
    const bool stood = !s.motor;
    s.motor = true, s.motorOff = kStNever;
    // (The motor needs six turns to come up; here one.)
    s.fd = Fd::Spin, wait(stood && !(v & 8) ? uint64_t(200 * kStMs) : 200);
  }
  void wait(uint64_t clocks) { s.fdAt = std::max(s.fdAt == kStNever ? 0 : s.fdAt, s.clock) + clocks, s.event = std::min(s.event, s.fdAt); }
  void ended(uint8_t faults = 0) {
    s.status = uint8_t((s.status & ~1) | faults), s.fd = Fd::Idle, s.fdAt = kStNever;
    s.motorOff = s.clock + 9 * kStTurn, s.talked = s.clock;
    s.intrq = true, lines();
  }
  void seekingId() {
    const StTrack& t = below();
    s.fd = Fd::Find, s.turns = 0, s.marks = 0, s.cells = 0, s.shift = 0, s.fdAt = kStNever;
    // (Where nothing is written the head hears noise.)
    const uint32_t many = t.many ? t.many : 100000;
    s.cellTime = double(kStTurn) / many;
    s.cell = uint32_t(double(s.clock % kStTurn) / s.cellTime) % many;
    s.cellAt = double(s.clock);
    s.event = std::min(s.event, s.clock + 512);
  }
  bool nextCell(const StTrack& t) {
    const uint32_t many = t.many ? t.many : 100000;
    bool v = t.many && t.at(s.cell);
    auto noise = [&] { return (s.window = s.window * 1103515245 + 12345) >> 30 & 1; };
    if (!t.many) v = noise();
    for (const auto& [f, to] : t.loose) if ((s.cell >= f && s.cell < to) || s.cell + many < to) v = noise();
    if (++s.cell >= many) s.cell = 0, ++s.turns;
    s.cellAt += s.cellTime;
    return v;
  }
  void stepped() {
    if (!here()) return;
    if (s.inward) head() = uint8_t(std::min(85, head() + 1));
    else if (head()) --head();
  }
  void fdGo() {
    for (int guard = 0; guard < 4000 && s.fd != Fd::Idle; ++guard) {
      const uint8_t c = s.command;
      if (s.fd == Fd::Spin || s.fd == Fd::Step || s.fd == Fd::Settle || s.fd == Fd::End) {
        if (s.clock < s.fdAt) return;
        const uint64_t step = uint64_t(kStMs * (c & 2 ? (c & 1 ? 3 : 2) : (c & 1 ? 12 : 6)));
        if (s.fd == Fd::Spin) {
          if (!(c & 0x80)) {
            if (c < 0x10) s.track = 255, s.data = 0;
            s.fd = Fd::Step, s.status |= 0x20, s.bytes = 0;
          } else {
            s.fd = Fd::Settle;
            wait(c & 4 ? uint64_t(15 * kStMs) : 0);
          }
          continue;
        }
        if (s.fd == Fd::Step) {
          bool more = false;
          if (c < 0x20) {  // restore, seek
            if (c < 0x10 && here() && !head()) s.track = 0;
            if (s.track != s.data && s.bytes < 255) {
              s.inward = s.data > s.track;
              s.track = uint8_t(s.track + (s.inward ? 1 : -1)), stepped(), more = true;
              if (c < 0x10 && here() && !head()) s.track = 0;
            }
          } else if (!s.bytes) {
            if (c >= 0x40) s.inward = c < 0x60;
            if (c & 0x10) s.track = uint8_t(s.track + (s.inward ? 1 : -1));
            stepped();
            ++s.bytes, wait(step);
            continue;
          }
          if (more) { ++s.bytes, wait(step); continue; }
          if (!(c & 4)) return ended(c < 0x10 && !here() ? 0x10 : 0);
          s.fd = Fd::Settle, wait(uint64_t(15 * kStMs));
          continue;
        }
        if (s.fd == Fd::End) return ended();
        // The head is down.
        if ((c & 0xE0) == 0xA0 || (c & 0xF0) == 0xF0) return ended(0x40);  // (writing: the disk is protected)
        if (!here()) { s.fd = Fd::Index, s.fdAt = kStNever; return; }      // (no turn is ever counted there)
        seekingId();
        if ((c & 0xF0) == 0xE0) s.fd = Fd::Index;
        continue;
      }
      if (!here()) return;
      const StTrack& t = below();
      if (s.fd == Fd::Index) {  // a whole track, from the hole on
        while (s.cellAt <= double(s.clock) && !s.turns) nextCell(t);
        if (!s.turns) return;
        s.fd = Fd::Whole, s.turns = 0, s.cells = 0, s.shift = 0;
        continue;
      }
      if (s.cellAt > double(s.clock)) return;
      s.shift = uint16_t(s.shift << 1 | (nextCell(t) ? 1 : 0)), ++s.cells;
      if (guard > 3000) guard = 0;
      if (s.fd == Fd::Whole) {
        const bool mark = s.shift == 0x4489 || s.shift == 0x5224;
        // (A mark sets the count of bits right; what came before it is a byte of its own when it is more than half of one.)
        if (mark ? s.cells > 8 : s.cells >= 16) dmaByte(s.data = taken());
        if (mark || s.cells >= 16) s.cells = 0;
        if (s.turns) return fresh(15), ended();
        continue;
      }
      if (s.fd == Fd::Find || s.fd == Fd::Mark) {
        if (s.shift == 0x4489) { s.marks = uint8_t(std::min(9, s.marks + 1)), s.cells = 0; continue; }
        if (s.fd == Fd::Find && s.turns >= 6) return ended(0x10);
        if (s.cells < 16) { if (s.fd == Fd::Mark && !s.marks && ++s.bytes > 46 * 16) s.fd = Fd::Find; continue; }
        const uint8_t v = taken();
        const int marks = s.marks;
        s.cells = 0, s.marks = 0;
        if (marks < 3) continue;
        s.sum = 0xCDB4;  // (three marks)
        s.sum = stSum(s.sum, v);
        if (s.fd == Fd::Find && (v & 0xFC) == 0xFC) { s.fd = Fd::Id, s.bytes = 0; continue; }
        if (s.fd == Fd::Mark && (v & 0xFC) == 0xF8) {
          s.status = uint8_t((s.status & ~0x20) | (v & 2 ? 0 : 0x20));
          s.fd = Fd::Data, s.bytes = 0, s.size = 128u << (s.id[3] & 3);
          continue;
        }
        // (Another head between a head and its data stops nothing: X-Out has two for each piece of data.)
        if (s.fd != Fd::Mark) s.fd = Fd::Find;
        continue;
      }
      if (s.cells < 16) continue;
      s.cells = 0;
      const uint8_t v = taken();
      s.sum = stSum(s.sum, v);
      if (s.fd == Fd::Id) {
        s.id[s.bytes++] = v;
        if ((c & 0xF0) == 0xC0) dmaByte(s.data = v);
        if (s.bytes < 6) continue;
        s.bytes = 0, s.marks = 0, s.shift = 0;
        const bool right = !s.sum;
        if ((c & 0xF0) == 0xC0) { s.sector = s.id[0]; return ended(right ? 0 : 8); }
        s.fd = Fd::Find;
        if (s.id[0] != s.track || ((c & 0x80) && s.id[2] != s.sector)) continue;
        if (!right) { s.status |= 8; continue; }
        s.status &= uint8_t(~8);
        if (!(c & 0x80)) return ended();
        s.fd = Fd::Mark;
        continue;
      }
      if (s.fd == Fd::Data) {
        if (s.bytes < s.size) dmaByte(s.data = v);
        if (++s.bytes < s.size + 2) continue;
        if (s.sum) return ended(8);
        fresh(s.sector);
        if (!(c & 0x10)) return ended();
        ++s.sector;
        s.fd = Fd::Find, s.turns = 0, s.marks = 0, s.shift = 0;
        continue;
      }
    }
  }
  void fresh(int sector) {
    if (disk() < 0 || head() > 85) return;
    uint16_t& seen = s.read_[disk()][s.ay[14] & 1 ? 0 : 1][head()];
    if (!(seen >> (sector & 15) & 1)) seen = uint16_t(seen | 1 << (sector & 15)), s.news = s.clock;
  }
  uint8_t taken() const {
    uint8_t v = 0;
    for (int i = 0; i < 8; ++i) v = uint8_t(v | (s.shift >> (2 * i) & 1) << i);
    return v;
  }

  // --- The course of time ---
  void events() {
    uint64_t next = s.frameAt + frame();
    if (s.clock >= next) {
      s.frameAt = next, next += frame(), ++s.frame, s.vbl = true;
      s.base = uint32_t(s.video[1]) << 16 | uint32_t(s.video[3]) << 8;
      if (s.changing && double(s.clock - s.changed) > 1000 * kStMs) s.inside = uint8_t(s.changing - 1), s.changing = 0;
      press();
      static const uint32_t dumpAt = std::getenv("STDUMPAT") ? uint32_t(std::atoi(std::getenv("STDUMPAT")) * 50) : 0;
      if (dumpAt && !loading_ && s.frame == dumpAt) dump();
    }
    s.squares.look(s.clock, 9000, s.ay, kStClock / 4, 0, [&](int voice, uint16_t p) { tell(voice, p); });
    if (s.squares.dirty) next = std::min(next, s.squares.dirty + 9000);
    // (Its second timer can count the lines that are shown.)
    if (s.timer[1].control == 8) {
      const uint64_t in = s.clock - s.frameAt, line = in < 400 ? 0 : (in - 400) / line_ + 1;  // (lines that are over)
      uint32_t& seen = s.noise;
      const uint32_t whole = uint32_t(std::clamp<int64_t>(int64_t(line) - int64_t(shows_), 0, 200));
      if (seen > whole) seen = 0;
      for (; seen < whole; ++seen) if (--s.timer[1].count == 0) s.timer[1].count = s.timer[1].data, pend(8);
      const uint64_t shownLine = std::max<uint64_t>(shows_, line);
      if (whole < 200) next = std::min(next, s.frameAt + shownLine * line_ + 400);
    }
    for (int i = 0; i < 4; ++i) {
      StTimer& t = s.timer[i];
      if (t.next == kStNever) continue;
      for (int guard = 0; guard < 8 && s.clock << 16 >= t.next; ++guard) over(i);
      if (s.clock << 16 >= t.next) plan(i);
      next = std::min(next, (t.next >> 16) + 1);
    }
    if (s.clock >= s.keyAt) nextKey();
    next = std::min(next, s.keyAt);
    if (s.motor && s.motorOff != kStNever && s.clock >= s.motorOff) s.motor = false, s.motorOff = kStNever;
    if (s.motorOff != kStNever) next = std::min(next, s.motorOff);
    if (s.fd != Fd::Idle) {
      fdGo();
      if (s.fdAt != kStNever) next = std::min(next, s.fdAt);
      else if (s.fd != Fd::Idle && here()) next = std::min(next, s.clock + 512);
    }
    s.event = std::max(next, s.clock + 1);
  }
  // What the system's own desktop asks for on the disk. It is shown one program only, the chosen one, wherever that lies.
  void asked() {
    const uint32_t from = put((s.a[7] + 2) & (kStRam - 1));
    if (from < romAt_ || from >= romAt_ + rom_.size()) return;
    const uint32_t args = s.ram[s.a[7] & (kStRam - 1)] & 0x20 ? s.a[7] + 6 : s.other;
    if (args >= kStRam - 16) return;
    const int what = s.ram[args] << 8 | s.ram[args + 1];
    if (what != 0x3B && what != 0x3D && what != 0x4B && what != 0x4E) return;
    const uint32_t at = args + (what == 0x4B ? 4 : 2), text = put(at) & 0xFFFFFF;
    if (text >= kStRam - 64) return;
    std::string path;
    for (uint32_t k = text; s.ram[k] && path.size() < 60; ++k) path += char(s.ram[k]);
    if (std::getenv("STSAY") && std::atoi(std::getenv("STSAY")) > 1) std::fprintf(stderr, "%.3f s: GEMDOS %02X %s\n", double(s.clock) / kStClock, what, path.c_str());
    auto ends = [&](const std::string& with) { return path.size() >= with.size() && !path.compare(path.size() - with.size(), with.size(), with); };
    if (deskAt_ == kStNever || choice_ < 0) return;
    const StFile& f = programs_[size_t(choice_)];
    std::string to;
    if (what == 0x3B) to = f.folder.size() > 1 ? f.folder.substr(0, f.folder.size() - 1) : "\\";
    else if (ends(f.name) || (what == 0x4E && ends("*.*"))) to = "A:" + f.folder + f.name;
    if (what == 0x4B && ends(f.name)) began_ = true;
    if (to.empty()) return;
    const uint32_t place = kStRam - (what == 0x3B ? 0x100u : 0x80u);  // (behind the picture nobody lives)
    for (size_t k = 0; k <= to.size() && k < 0x7F; ++k) s.ram[place + k] = k < to.size() ? uint8_t(to[k]) : 0;
    for (int k = 0; k < 4; ++k) s.ram[at + uint32_t(k)] = uint8_t(place >> (24 - 8 * k));
  }
  // The mouse there, two clicks; until the program starts.
  void open() {
    auto rest = [&](double ms) { go(s.clock + uint64_t(ms * kStMs)); };
    auto move = [&](int x, int y) {
      while (x || y) {
        const int dx = std::clamp(x, -100, 100), dy = std::clamp(y, -100, 100);
        say({0xF8, uint8_t(dx), uint8_t(dy)}), rest(25), x -= dx, y -= dy;
      }
    };
    auto to = [&](int x, int y) { move(-700, -500), move(x, y); };
    auto twice = [&] {
      for (int i = 0; i < 2 && !began_; ++i) say({0xFA, 0, 0}), rest(50), say({0xF8, 0, 0}), rest(50);
      for (int i = 0; i < 30 && !began_; ++i) rest(20);
      // (The disk is read; or a question stands there, which Return answers.)
      while (!began_ && !s.lost && double(s.clock - std::min(s.clock, s.talked)) < 400 * kStMs) rest(20);
      if (!began_) key(0x1C), rest(60), key(0), rest(60);
    };
    twice();
    for (int turn = 0; turn < 2 && !began_ && !s.lost; ++turn) {
      to(36, 24), twice();
      for (int y = 36; y < 190 && !began_ && !s.lost; y += 22)
        for (int x = turn ? 36 : 84; x < 320 && !began_ && !s.lost; x += turn ? 40 : 60) to(x, y), twice();
    }
    if (std::getenv("STSAY")) std::fprintf(stderr, "%.1f s: from the desktop %s\n", double(s.clock) / kStClock, began_ ? programs_[size_t(choice_)].name.c_str() : "nothing begins");
    choice_ = -1;
  }
  void go(uint64_t until) {
    while (s.clock < until && !s.lost) {
      if (choice_ >= 0 && loading_) {
        if (s.pc == put(0x84)) asked();
        // (The desktop draws. A program that starts by itself does so before it is there.)
        else if (deskAt_ == kStNever && s.pc == put(0x88) && put((s.a[7] + 2) & (kStRam - 1)) - romAt_ < rom_.size()) deskAt_ = s.clock;
      }
      if (s.clock >= s.event) events();
      const int mask = s.sr >> 8 & 7;
      if (!still_) {
        if (s.asks && mask < 6) interrupted(6, answered());
        else if (s.vbl && mask < 4) s.vbl = false, interrupted(4, 28);
        else if (mask < 2 && s.clock >= s.lineAt) s.lineAt = s.clock - (s.clock - s.frameAt) % line_ + line_, interrupted(2, 26);
      }
      if (s.stopped || s.pc == kRest) {
        uint64_t to = std::min(until, s.event);
        if (!still_ && mask < 2 && !(s.asks || s.vbl)) to = std::min(to, s.lineAt);
        s.clock = std::max(s.clock + 4, to);
        continue;
      }
      if (steps_ && s.clock >= steps_ && s.clock < steps_ + stepsLong_) std::fprintf(stderr, "%.6f %06X: %04X %04X %02X%02X %02X%02X sr %04X d0-3 %08X %08X %08X %08X a0-2 %06X %06X %06X sp %06X d4-7 %08X %08X %08X %08X\n", double(s.clock) / kStClock, s.pc, s.ir, s.irc, peekAt(s.pc + 4), peekAt(s.pc + 5), peekAt(s.pc + 6), peekAt(s.pc + 7), s.sr, s.d[0], s.d[1], s.d[2], s.d[3], s.a[0], s.a[1], s.a[2], s.a[7], s.d[4], s.d[5], s.d[6], s.d[7]);
      if (trace_ || faults_ > 0) trail_[trails_++ & 0xFFFF] = {s.pc, s.sr, s.d[0], s.a[0], s.a[7], s.a[1], s.a[2], s.d[1]};
      step();
      if (trace_ && s.lost) trace_ = false, trail("lost");
    }
  }
  void trail(const char* why) const {
    // (Loops once only; STTRAIL=<n>: from so many steps before.)
    const uint32_t n = std::getenv("STTRAIL") ? uint32_t(std::atoi(std::getenv("STTRAIL"))) : 24;
    std::vector<uint32_t> last(48);
    size_t k = 0;
    for (uint32_t i = trails_ > n ? trails_ - n : 0; i < trails_; ++i) {
      const auto& t = trail_[i & 0xFFFF];
      if (n > 24 && std::find(last.begin(), last.end(), t[0]) != last.end()) continue;
      last[k++ % last.size()] = t[0];
      std::fprintf(stderr, "%06X: %02X%02X %02X%02X %02X%02X sr %04X d0 %08X d1 %08X a0 %06X a1 %06X a2 %06X sp %06X\n", t[0], peekAt(t[0]), peekAt(t[0] + 1), peekAt(t[0] + 2), peekAt(t[0] + 3), peekAt(t[0] + 4), peekAt(t[0] + 5), t[1], t[2], t[7], t[3], t[5], t[6], t[4]);
    }
    std::fprintf(stderr, "%s at %.3f s, pc %06X\n", why, double(s.clock) / kStClock, s.pc);
  }
  bool trace_ = std::getenv("STLOST") != nullptr;
  // (STSTEPS=<s>, STLONG=<s>: every step from there on, for so long.)
  uint64_t steps_ = std::getenv("STSTEPS") ? uint64_t(std::atof(std::getenv("STSTEPS")) * kStClock) : 0;
  uint64_t stepsLong_ = std::getenv("STLONG") ? uint64_t(std::atof(std::getenv("STLONG")) * kStClock) : kStClock / 100;
  // (STEXC=<n>: the first so many faults of the program, and what led there.)
  int faults_ = std::getenv("STEXC") ? std::atoi(std::getenv("STEXC")) : 0;
  std::vector<std::array<uint32_t, 8>> trail_ = std::vector<std::array<uint32_t, 8>>(trace_ || faults_ > 0 ? 0x10000 : 1);
  uint32_t trails_ = 0;
  uint8_t peekAt(uint32_t a) const { return a < kStRam ? s.ram[a] : a >= romAt_ && a < romAt_ + rom_.size() ? rom_[a - romAt_] : 0xFF; }

  // --- Switching it on ---
  // The disk starts by itself. When it has been quiet for a while and something plays, that is the moment everything begins from;
  // where nothing plays, somebody presses fire and a few keys.
  void boot() {
    // (The disk to begin with: the first that can start by itself, or has a program.)
    for (size_t i = 0; i < disks_.size() && programs_.empty(); ++i) {
      const std::vector<uint8_t> first = stSector(disks_[i], 0, 0, 1);
      uint32_t sum = 0;
      for (size_t k = 0; k + 1 < first.size(); k += 2) sum += uint32_t(first[k] << 8 | first[k + 1]);
      programs_ = stPrograms(disks_[i]);
      s.inside = uint8_t(i);
      if (!first.empty() && (sum & 0xFFFF) == 0x1234) break;
      if (programs_.empty() && i + 1 == disks_.size()) s.inside = 0;
    }
    if (std::getenv("STSAY")) for (const StFile& f : programs_) std::fprintf(stderr, "program %s%s, %u bytes\n", f.folder.c_str(), f.name.c_str(), f.size);
    std::vector<uint8_t> cold, best;
    keep(cold);
    choice_ = programs_.empty() ? -1 : 0;
    started();
    // (Another one, where the first made no music or didn't want to run.)
    if (began_ && !sang_ && programs_.size() > 1) {
      keep(best);
      bool lost = s.lost;
      for (size_t i = 1; i < programs_.size() && i < 4; ++i) {
        back(cold);
        choice_ = int(i);
        started();
        if (!s.lost && (sang_ || lost)) lost = false, keep(best);
        if (sang_ && !s.lost) break;
      }
      back(best);
    }
    if (!std::getenv("STDUMPAT")) dump();
    beginTime();
    loading_ = false;
  }
  void dump() const {  // (for study)
    if (const char* to = std::getenv("STDUMP")) if (std::FILE* f = std::fopen(to, "wb")) {
      const uint8_t shown[4] = {s.video[1], s.video[3], 0, s.shifter[0x20]};
      std::fwrite(s.ram, 1, sizeof s.ram, f), std::fwrite(shown, 1, 4, f), std::fwrite(s.shifter, 1, 32, f), std::fclose(f);
    }
  }
  bool sang_ = false;
  void started() {
    loading_ = true, sang_ = began_ = false, deskAt_ = kStNever;
    const char* told = std::getenv("STSAY");
    const uint64_t most = s.clock + uint64_t(420 * kStClock);
    std::vector<uint8_t> stood;
    uint64_t when = kStNever, second = 0;
    uint32_t gates = 0;
    int asked = 0;
    bool waited = false;
    s.talked = s.news = std::max(s.news, s.clock + uint64_t(4 * kStClock));
    while (s.clock < most && !s.lost) {
      go(s.clock + 20000);
      if (told && s.clock / uint64_t(kStClock) != second) {
        second = s.clock / uint64_t(kStClock);
        if (second % 5 == 0 || std::atoi(told) > 2)
          std::fprintf(stderr, "%4d s pc %06X sr %04X head %d gates %u talked %.1f ier %04X imr %04X vbl %06X\n", int(second), s.pc, s.sr, s.heads[0], s.gates, double(s.talked) / kStClock, s.ier, s.imr, put(0x70));
      }
      if (const char* stop = std::getenv("STSTOP"); stop && double(s.clock) > std::atof(stop) * kStClock) break;
      if (choice_ >= 0 && deskAt_ != kStNever && s.clock > std::max(s.talked, deskAt_) + uint64_t(1.5 * kStClock) && s.pc >= romAt_) {
        open();
        when = kStNever, waited = false, s.talked = s.news = s.clock;
        continue;
      }
      if (s.news != when && s.clock > s.news && double(s.clock - s.news) > 0.5 * kStClock && s.fd == Fd::Idle) when = s.news, gates = s.gates, keep(stood);
      if (s.news != when || s.clock < s.news || double(s.clock - s.news) < 9 * kStClock) continue;
      if (s.gates - gates < 6 && !waited) {
        waited = true;
        const uint64_t patience = s.clock + uint64_t(16 * kStClock), before = s.news;
        while (s.clock < patience && !s.lost && s.gates - gates < 6 && s.news == before) go(s.clock + 20000);
        if (!s.lost && s.news != before) { when = kStNever, waited = false; continue; }
        if (!s.lost && s.gates - gates >= 6) break;
      }
      // Nothing plays, nothing new comes from the disk: it waits for a key, or for another disk.
      bool on = false;
      if (s.gates - gates < 6 && ++asked < 8 * int(disks_.size())) for (size_t d = 0; d < disks_.size() && !on; ++d) {
        back(stood);
        if (d) {
          change(int((s.inside + d) % disks_.size()));
          go(s.clock + uint64_t(1.5 * kStClock));
          if (told) std::fprintf(stderr, "%.1f s: disk %d in\n", double(s.clock) / kStClock, s.inside + 1);
        }
        const uint64_t before = when;
        s.asking = std::max(1u, s.frame + 1);
        const uint64_t patience = s.clock + uint64_t(20 * kStClock);
        while (s.clock < patience && !s.lost && s.gates - gates < 6 && (s.news == before || double(s.clock - s.news) < 0.3 * kStClock)) go(s.clock + 20000);
        s.asking = 0, fire(0, false), fire(1, false), key(0);
        on = !s.lost && (s.news != before || s.gates - gates >= 6);
      }
      if (on && s.gates - gates < 6) { when = kStNever, waited = false; continue; }
      if (!on) back(stood);
      break;
    }
    if (std::getenv("STLOOP")) steps_ = uint64_t(std::atof(std::getenv("STLOOP")) * kStClock), stepsLong_ = kStClock / 20;
    if (told) std::fprintf(stderr, "loaded at %.1f s, pc %06X, gates %u, lost %d\n", double(s.clock) / kStClock, s.pc, s.gates, s.lost);
    sang_ = s.gates - gates >= 6;
  }
  // Time begins now.
  void beginTime() {
    const uint64_t zero = s.frameAt;
    auto less = [&](uint64_t& t) { if (t != kStNever) t -= std::min(t, zero); };
    // (The disk's angle goes on from here: nothing is being read at this moment.)
    for (StTimer& t : s.timer) {
      if (t.next != kStNever) t.next -= std::min(t.next, zero << 16);
      const uint64_t gone = t.base < zero << 16 && counts(t) ? uint64_t(std::fmod(double((s.clock << 16) - t.base), period(t))) : 0;
      if (t.base >= zero << 16) t.base -= zero << 16;
      else t.base = ((s.clock - zero) << 16) - std::min((s.clock - zero) << 16, gone);
    }
    less(s.lineAt), less(s.frameAt), less(s.keyAt), less(s.motorOff), less(s.talked), less(s.news), less(s.changed), less(s.sampled), less(s.heardAt), less(s.squares.dirty), less(s.fdAt);
    if (s.fd != Fd::Idle && s.fdAt == kStNever) s.cellAt = std::max(0.0, s.cellAt - double(zero));
    s.clock -= zero, s.event = s.clock, s.frame = s.tuneFrom = s.tuneLast = 0;
    plans();
    writes_.clear();
  }
};

// What the program hands to a function in a data register right before it calls it (MOVEQ, MOVE #), or puts on the stack, or writes to
// a place as a constant.
std::vector<int> AtariSt::handed(uint32_t where, int in) const {
  std::vector<int> all;
  const bool stacked = in >= 16;
  if (in >= 8 && !stacked) return all;
  const uint8_t* b = s.ram;
  const size_t end = kStRam;
  auto w = [&](size_t i) -> uint32_t { return i + 1 < end ? uint32_t(b[i] << 8 | b[i + 1]) : 0; };
  auto l = [&](size_t i) -> uint32_t { return w(i) << 16 | w(i + 2); };
  const uint32_t to = in < 0 ? placeOf(uint16_t(where)) : where & 0xFFFFFF;
  for (size_t i = 0x808; i + 8 <= end; i += 2) {
    const uint32_t op = w(i);
    if (in < 0) {
      if (op == 0x13FC && (l(i + 4) & 0xFFFFFF) == to) all.push_back(int(w(i + 2) & 0xFF));
      else if (op == 0x33FC && ((l(i + 4) + 1) & 0xFFFFFF) == to) all.push_back(int(w(i + 2) & 0xFF));
      else if (op == 0x33FC && (l(i + 4) & 0xFFFFFF) == to) all.push_back(int(w(i + 2) >> 8));
      else if ((op & 0xFFF8) == 0x13C0 && (l(i + 2) & 0xFFFFFF) == to && (w(i - 2) & 0xF100) == 0x7000 && ((w(i - 2) >> 9) & 7) == (op & 7)) all.push_back(int(w(i - 2) & 0xFF));
      continue;
    }
    uint32_t target = ~0u;
    if (op == 0x4EB9 || op == 0x4EF9) target = l(i + 2) & 0xFFFFFF;
    else if (op == 0x4EB8 || op == 0x4EF8) target = w(i + 2);
    else if (op == 0x4EBA || op == 0x4EFA || op == 0x6100 || op == 0x6000) target = uint32_t(i + 2 + uint32_t(int32_t(int16_t(w(i + 2))))) & 0xFFFFFF;
    else if ((op & 0xFF00) == 0x6100 || (op & 0xFF00) == 0x6000) target = uint32_t(i + 2 + uint32_t(int32_t(int8_t(op & 0xFF)))) & 0xFFFFFF;
    if (target != to) continue;
    if (stacked) {
      const uint32_t one = w(i - 2), two = w(i - 4), three = w(i - 6);
      const bool wide = in == 19;
      if (two == (wide ? 0x4878u : 0x3F3Cu)) all.push_back(int(one & 0xFF));
      else if (wide && three == 0x2F3C && !two) all.push_back(int(one & 0xFF));
      else if ((one & 0xFFF8) == (wide ? 0x2F00u : 0x3F00u) && (two & 0xF100) == 0x7000 && ((two >> 9) & 7) == (one & 7)) all.push_back(int(two & 0xFF));
      else if (one == (wide ? 0x42A7u : 0x4267u)) all.push_back(0);
      continue;
    }
    for (size_t back = 2; back <= 6; back += 2) {
      const uint32_t q = w(i - back);
      if ((q & 0xF100) == 0x7000 && int((q >> 9) & 7) == in) { all.push_back(int(q & 0xFF)); break; }
      if (back == 4 && (q == (0x103Cu | uint32_t(in) << 9) || q == (0x303Cu | uint32_t(in) << 9))) { all.push_back(int(w(i - 2) & 0xFF)); break; }
      if (back == 6 && q == (0x203Cu | uint32_t(in) << 9)) { all.push_back(int(w(i - 2) & 0xFF)); break; }
      if (back == 2 && (q & 0xFFF8) == (0x4280u | uint32_t(in)) && int(q & 7) == in) { all.push_back(0); break; }  // CLR.L Dx
    }
  }
  std::sort(all.begin(), all.end());
  all.erase(std::unique(all.begin(), all.end()), all.end());
  return all;
}

}  // namespace

std::vector<uint8_t>& atariStRom() {
  static std::vector<uint8_t> all;
  return all;
}
std::unique_ptr<ChipMachine> atariSt(std::shared_ptr<const std::vector<uint8_t>> disk, bool pal) {
  if (!disk) return nullptr;
  auto machine = std::make_unique<AtariSt>(std::move(disk), pal);
  if (!machine->good()) return nullptr;
  return machine;
}

// Songs that are recordings, played by changing the volumes thousands of times a second: no function can be asked for them by a
// number, so the game is left to begin them itself, from the moment it was loaded on.
ChipFinds atariStRecordings(ChipMachine& m, const std::function<bool()>& more, const std::function<void(const std::string&)>& say) {
  ChipFinds finds;
  const double second = m.clocksASecond();
  m.still(false), m.sit(0, 0), m.power();
  struct Part { double from, to; std::vector<std::pair<double, uint32_t>> places; };
  std::vector<Part> parts;
  uint8_t registers[64] = {};
  double step = 0;
  int many = 0, stood[3] = {-1, -1, -1};
  while (double(m.clock()) < 260 * second && !m.lost() && more()) {
    m.run(m.clock() + uint64_t(second), nullptr);
    for (const ChipWrite& w : m.writes()) {
      const double at = double(w.time) / second;
      // (A tenth of a second in which the volumes change a hundred times. Many go on writing the same ones once it is over.)
      if (at - step > 0.1) step = at, many = 0;
      if (w.where >= 8 && w.where <= 10 && w.value != stood[w.where - 8] && (stood[w.where - 8] = w.value, ++many == 100)) {
        if (parts.empty() || at - parts.back().to > 0.7) parts.push_back({step, at, {}});
        else parts.back().to = at;
      }
      const uint32_t n = m.note(w, registers);
      if (n >> 16 == 4 && !parts.empty()) parts.back().places.emplace_back(at - parts.back().from, n);
    }
    m.writes().clear();
  }
  std::vector<std::set<uint32_t>> known;
  for (const Part& p : parts) {
    const double span = p.to - p.from;
    if (span < 8 || finds.songs.size() >= 8) continue;
    std::set<uint32_t> places;
    for (const auto& [at, what] : p.places) places.insert(what);
    bool had = false;
    for (const auto& k : known) {
      size_t both = 0;
      for (const uint32_t x : places) both += k.count(x);
      had = had || both * 10 >= places.size() * 6;
    }
    ChipRecipe r;
    r.once = true, r.warm = uint64_t(std::max(0.0, p.from - 0.05) * second);
    ChipSong s;
    s.notes = s.music = true, s.number = 1;
    double start = 0, round = 0;
    const double before = p.from - double(r.warm) / second;
    if (span > 16 && chipRound(p.places, start, round) && round > 6) s.loop = std::max(0.0, before + start), s.seconds = s.loop + round;
    else s.seconds = std::min(180.0, before + span + 0.3);
    if (say) say("a recording from " + std::to_string(p.from) + " s, " + std::to_string(span) + " s, " + std::to_string(places.size()) + " places" + (s.loop >= 0 ? ", starts over after " + std::to_string(round) : "") + (had ? ", known" : ""));
    if (say && std::getenv("CHIPEACH")) {
      std::string row;
      for (const auto& [at, what] : p.places) { char t[32]; std::snprintf(t, sizeof t, " %.2f:%04X", at, unsigned(what & 0xFFFF)); row += t; }
      say(row);
    }
    if (had) continue;
    known.push_back(std::move(places));
    finds.recipes.push_back(r), finds.songs.push_back({s});
  }
  return finds;
}

}  // namespace gamemusic
