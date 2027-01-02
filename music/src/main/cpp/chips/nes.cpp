// A NES / Famicom without picture and sound, for watching what a game does with its sound chip (watch.h).
#include "watch.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <set>

namespace gamemusic {

namespace {

constexpr uint16_t kRest = 0x4100;  // an address no program lies at: here the machine waits for interrupts
constexpr uint64_t kNever = ~uint64_t(0);

struct Core {
  uint8_t a, x, y, p, sp;
  uint16_t pc;
  bool lost, nmi, late, held;
  bool soon;         // interrupts were allowed just now: one more instruction runs first
  uint16_t blanks;   // zeros met where a program should be
  uint64_t clock;                 // 1,789,773 a second
  uint64_t event;                 // when something happens next
  uint64_t frame;                 // its number
  int line;                       // the line whose end comes next, where lines are counted
  uint8_t control, mask, status, oamAt, latch, buffer;
  uint16_t video;
  uint8_t pad, strobe;
  uint8_t shift[2];
  uint8_t apu[0x20];
  uint64_t ends[5];
  uint64_t frameIrq, dmcIrq, mapIrq, mapEvery;  // when they come, kNever = not at all
  bool frameFlag, dmcFlag, mapFlag;
  uint8_t map[8];                 // everything that says which part of the cartridge is where (nes_boards.inc)
  uint8_t chr[8];                 // the pictures' banks, as the board was told
  uint8_t irq[6];                 // the cartridge's own counter of lines: latch, count, reload, on, mode, reached
  uint32_t count;                 // and of clocks
  uint8_t times[2];
  uint16_t slot[4];               // the 8 KB banks at 8000, A000, C000, E000
  uint8_t ram[0x800], extra[0x400], oam[0x100], palette[0x20], names[0x1000];
  // The Famicom Disk System (board 20): its drive, its counter of clocks, and its own sound as written.
  struct Disk {
    uint16_t reload;
    bool repeat, timer, timerFlag, diskFlag, io, motor, reset, reading, crc, ready, irq, done, scanning, head, gap, horizontal;
    uint8_t data, out;         // the byte that came from the disk, and the one to be written
    uint32_t at;               // where the head is on the side
    uint64_t timerAt, diskAt;  // when they next do something (kNever = not at all)
    uint8_t sound[0x60];       // 4040-409F
    // (With `turns_`:) which side is in; since which picture it is asked whether one is, and in which it was last; out until then.
    uint32_t side, asked, askedIn, idle;  // (idle: how often it was turned since something was read)
    uint64_t outUntil;
  } disk;
  bool put;  // the file of `sit` is in its place
};

class Famicom final : public ChipMachine {
public:
  // pal: the European console: 50 pictures a second, and a processor (with the sound chip in it) that is slower as well.
  explicit Famicom(std::shared_ptr<const std::vector<uint8_t>> file, bool pal = false) : file_(std::move(file)), pal_(pal) {
    const auto& f = *file_;
    const bool second = (f[7] & 12) == 8;
    const size_t start = 16 + (f[6] & 4 ? 512 : 0);
    size_t size = (size_t(f[4]) | (second ? size_t(f[9] & 15) << 8 : 0)) << 14;
    if (second && (f[9] & 15) == 15) size = (size_t(1) << std::min(f[4] >> 2, 24)) * ((f[4] & 3) * 2 + 1);  // (sizes no 16 KB fit)
    size = std::min(size, f.size() > start ? f.size() - start : 0);
    prg_ = f.data() + start, banks_ = std::max<size_t>(1, size >> 13);
    chr_ = size_t(f[5]) << 13, chrAt_ = start + size;
    if (chrAt_ + chr_ > f.size()) chr_ = 0;
    // (Old files carry a dumper's name where the board's number goes on.)
    const bool clean = second || (f[12] == 0 && f[13] == 0 && f[14] == 0 && f[15] == 0);
    board_ = f[6] >> 4 | (clean ? f[7] & 0xF0 : 0) | (second ? (f[8] & 15) << 8 : 0);
    part_ = second ? f[8] >> 4 : 0;
    // (The same boards under other numbers; and MMC3s with a register around them, for several games in one cartridge.)
    if (board_ == 207) board_ = 80;
    if (board_ == 37 || board_ == 47 || board_ == 115) around_ = board_, board_ = 4;
    good_ = size >= 0x2000;
    sram_.resize(0x2000), chrRam_.resize(0x2000);
    if (good_) power();
  }
  // A Disk System disk, with the Disk System's BIOS: 32 KB of memory from 6000, the BIOS at E000. turns: somebody sits there
  // and turns the disk over when the game asks for it, and what the game writes stays on the disk; else side A is in for ever,
  // and nothing can be written.
  Famicom(std::shared_ptr<const std::vector<uint8_t>> disk, const std::vector<uint8_t>& bios, bool turns) : file_(std::move(disk)) {
    board_ = 20, bios_ = bios;
    do sides_.push_back(sideOf(*file_, sides_.size()));
    while (turns && sides_.size() < 8 && sideAt(sides_.size()) + 65500 <= file_->size());
    turns_ = turns && sides_.size() > 1, keeps_ = turns;
    for (size_t k = 0; k < sides_.size(); ++k) filesOf(k);
    sram_.resize(0xA000), chrRam_.resize(0x2000);
    prg_ = sram_.data(), banks_ = 5, chr_ = 0, chrAt_ = 0;
    good_ = bios_.size() == 0x2000 && sides_[0].size() > 4000;
    if (good_) power();
  }
  bool good() const { return good_; }

  void power() override {
    std::memset(&s, 0, sizeof s);
    std::fill(sram_.begin(), sram_.end(), 0), std::fill(chrRam_.begin(), chrRam_.end(), 0);
    // (Memory is never clean when it is switched on; some games draw lots from it.)
    for (int i = 0; i < 0x800; ++i) s.ram[i] = i & 4 ? 0xFF : 0;
    if (board_ == 20) {
      std::copy(bios_.begin(), bios_.end(), sram_.begin() + 0x8000);
      if (written_) for (size_t k = 0; k < sides_.size(); ++k) sides_[k] = sideOf(*file_, k);
      written_ = false;
      s.disk.timerAt = s.disk.diskAt = kNever, s.disk.head = true;
    }
    s.sp = 0xFD, s.p = 0x24;
    s.frameIrq = s.dmcIrq = s.mapIrq = kNever;
    switch (board_) {
      case 1: case 105: case 155: s.map[0] = 0x0C; break;
      case 4: case 118: case 119: case 206: case 76: case 88: case 95: case 154: s.map[2] = 1; break;
      case 5: s.map[0] = 3, s.map[1] = s.map[2] = s.map[3] = s.map[4] = 0xFF; break;
      case 64: s.map[2] = 1, s.map[3] = 0xFF; break;
      case 153: break;  // (its first 256 KB)
      case 18: case 19: case 210: case 65: case 69: case 75: case 80: case 82: case 85: case 24: case 26: s.map[1] = 1, s.map[2] = 0xFE; break;
      default: s.map[1] = 1; break;
    }
    lay();
    s.pc = uint16_t(get(0xFFFC) | get(0xFFFD) << 8);
    plan();
    writes_.clear(), loads_.clear();
  }

  uint64_t clock() const override { return s.clock; }
  double clocksASecond() const override { return pal_ ? 1662607.03125 : 1789772.7272; }
  double clocksAFrame() const override { return pal_ ? 33247.5 : 29780.5; }
  void keep(std::vector<uint8_t>& state) const override {
    state.resize(sizeof s + sram_.size());
    std::memcpy(state.data(), &s, sizeof s);
    std::memcpy(state.data() + sizeof s, sram_.data(), sram_.size());
  }
  void back(const std::vector<uint8_t>& state) override {
    std::memcpy(&s, state.data(), sizeof s);
    std::memcpy(sram_.data(), state.data() + sizeof s, sram_.size());
    writes_.clear();
  }
  void rest() override {
    if (with_ && !s.put && with_ <= int(files_.size())) {
      const DiskFile& f = files_[size_t(with_ - 1)];
      std::copy_n(file_->begin() + long(f.at), f.size, sram_.begin() + (f.to - 0x6000));
      s.put = true;
    }
    s.pc = kRest;
    // (A disk game that never uses the picture's interrupt has named no place for it: it would run into nothing. Moonball Magic.)
    const int kind = board_ == 20 ? s.ram[0x100] >> 6 : 0;
    if (!kind || (sram_[size_t(0x7FF4 + kind * 2)] | sram_[size_t(0x7FF5 + kind * 2)] << 8) >= 0x200) s.control |= 0x80;
    if (s.sp < 0x40) s.sp = 0xE0;
    // (Asked for at once, before the game has done anything: its player finds clean memory, the whole stack and the voices switched on.)
    if (!s.clock && board_ != 20) {
      std::memset(s.ram, 0, sizeof s.ram), std::fill(sram_.begin(), sram_.end(), 0);
      s.sp = 0xFF, s.apu[0x15] = 0x0F;
    }
  }
  bool resting() const override { return s.pc == kRest; }
  void sit(int hands, int with) override { hands_ = hands, with_ = with; }
  int hands() const override { return hands_; }
  bool flags(int value) override {
    if (value >= 0) s.p = uint8_t((s.p & ~0x82) | (value & 0x80) | (value & 0xFF ? 0 : 2));
    return true;
  }
  std::vector<Load> loads() const override { return loads_; }
  std::vector<int> present() const override {
    std::vector<int> all;
    for (size_t i = 0; i < files_.size(); ++i) if (lies(files_[i])) all.push_back(int(i) + 1);
    return all;
  }
  std::pair<uint32_t, uint32_t> spot(int file) const override {
    if (file < 1 || file > int(files_.size())) return {0x6000, board_ == 20 ? 0xE000 : 0x6000};
    const DiskFile& f = files_[size_t(file - 1)];
    return {f.to, f.to + f.size};
  }
  std::vector<int> portions(bool every) const override {
    // First those that go to the place of one that is there now, then those with a place of their own.
    std::vector<int> all, rest;
    const std::vector<int> now = present();
    for (size_t i = 0; i < files_.size(); ++i) {
      const DiskFile& f = files_[i];
      if (std::find(now.begin(), now.end(), int(i) + 1) != now.end()) {
        if (every && f.size < 0x4800) rest.push_back(int(i) + 1);  // (not the main program over itself)
        continue;
      }
      const bool there = std::any_of(now.begin(), now.end(), [&](int k) {
        const DiskFile& g = files_[size_t(k - 1)];
        const uint32_t from = std::max(f.to, g.to), to = std::min(f.to + f.size, g.to + g.size);
        return to > from && (to - from) * 2 > std::min(f.size, g.size);
      });
      if (there) all.push_back(int(i) + 1);
      else if (f.to >= 0x6000 && f.size >= 64) rest.push_back(int(i) + 1);
    }
    all.insert(all.end(), rest.begin(), rest.end());
    return all;
  }
  void still(bool on) override { still_ = on; }
  void hold(bool on) override { hold_ = on; }
  bool call(uint32_t function, const uint8_t* r, uint64_t mapper, uint64_t most) override {
    const uint64_t was = mapperNow();
    s.a = r[0], s.x = r[1], s.y = r[2];
    mapperTo(mapper);
    held_ = hold_;
    push(uint8_t((kRest - 1) >> 8)), push(uint8_t(kRest - 1));
    const uint8_t sp = s.sp;
    s.pc = uint16_t(function);
    const uint64_t until = s.clock + most;
    while (s.clock < until && !s.lost) {
      tracing ? go(s.clock + 1, tracing) : go(s.clock + 1, static_cast<Watch*>(nullptr));
      if (s.pc == kRest && s.sp >= uint8_t(sp + 2)) {
        // (An interrupt may have come in between; the banks are put back as they were before.)
        held_ = false;
        mapperTo(was);
        return true;
      }
    }
    held_ = false;
    return false;
  }
  void poke(uint16_t address, uint8_t value) override { put(address, value); }
  uint8_t peek(uint16_t address) const override {
    return address < 0x2000 ? s.ram[address & 0x7FF] : address >= 0x6000 && address < (board_ == 20 ? 0xE000 : 0x8000) ? sram_[address - 0x6000] : 0;
  }
  int registers() const override { return 3; }
  std::vector<int> handed(uint32_t where, int in) const override {
    // "Load A with, jump to"; "load A with, store it at".
    const uint8_t low = uint8_t(where), high = uint8_t(where >> 8);
    const size_t bank = where >> 16, size = banks_ << 13;
    // (From the same 16 KB, or from the part that is always there.)
    const bool everywhere = in < 0 || bank >= banks_ || bank + 2 >= banks_ || banks_ <= 4;
    const size_t from = (bank & ~size_t(1)) << 13;
    static const uint8_t load[] = {0xA9, 0xA2, 0xA0}, far[] = {0x8D, 0x8E, 0x8C}, near[] = {0x85, 0x86, 0x84};
    std::vector<int> all;
    if (in > 2) return all;  // (this processor has no pairs of registers to ask by)
    for (size_t i = 8; i + 3 < size; ++i) {
      const uint8_t op = prg_[i];
      if (!everywhere && (i < from || i >= from + 0x4000) && i < size - 0x4000) continue;
      if (in < 0) {
        for (int k = 0; k < 3; ++k) {
          if (!(op == far[k] && prg_[i + 1] == low && prg_[i + 2] == high) && !(op == near[k] && !high && prg_[i + 1] == low)) continue;
          if (prg_[i - 2] == load[k]) all.push_back(prg_[i - 1]);
        }
        continue;
      }
      if (!((op == 0x20 || op == 0x4C) && prg_[i + 1] == low && prg_[i + 2] == high)) continue;
      for (size_t back = 2; back <= 8; ++back) {
        if (prg_[i - back] != load[in]) continue;
        all.push_back(prg_[i - back + 1]);
        break;
      }
    }
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    return all;
  }
  std::vector<int> asksAt(uint32_t function) const override {
    std::vector<int> all;
    if ((function & 0xFFFF) < 0x8000) return all;
    const uint32_t bank = function & 0xFF0000;
    uint32_t pc = function & 0xFFFF;
    std::set<int> set;  // (what the function itself has put somewhere is no question)
    for (int n = 0; n < 12 && pc < 0xFFF0; ++n) {
      const uint8_t op = cartridge(bank | pc), a = cartridge(bank | (pc + 1)), b = cartridge(bank | (pc + 2));
      switch (op) {
        case 0x4C: pc = uint32_t(a | b << 8); if (pc < 0x8000) return all; continue;
        case 0xA9: case 0xA2: case 0xA0: case 0x29: case 0xC9: case 0x09: case 0xE9: case 0x69: case 0xC0: case 0xE0: pc += 2; continue;
        case 0x85: case 0x86: case 0x84: set.insert(a), pc += 2; continue;
        case 0x8D: case 0x8E: case 0x8C: set.insert(a | b << 8), pc += 3; continue;
        case 0xA5: case 0xA6: case 0xA4: if (!set.count(a)) all.push_back(a); set.insert(a); if (all.size() > 1) return all; pc += 2; continue;
        case 0xAD: case 0xAE: case 0xAC:
          if (b < 8 && !set.count(a | b << 8)) all.push_back(a | b << 8);
          set.insert(a | b << 8);
          if (all.size() > 1) return all;
          pc += 3;
          continue;
        case 0xAA: case 0xA8: case 0x8A: case 0x98: case 0x0A: case 0x4A: case 0x18: case 0x38: case 0x78: case 0x48: case 0x08: case 0xEA: ++pc; continue;
        case 0xF0: case 0xD0: case 0x30: case 0x10: pc += 2; continue;  // (asked whether there is something to do)
        default: return all;
      }
    }
    return all;
  }
  uint32_t twin(uint32_t function) const override {
    const size_t at = function & 0x1FFF, bank = function >> 16, size = std::min<size_t>(32, 0x2000 - at);
    if ((function & 0xFFFF) < 0x8000 || bank >= banks_) return function;
    for (size_t b = bank & 1; b < bank; b += 2) if (!std::memcmp(prg_ + (b << 13 | at), prg_ + (bank << 13 | at), size)) return uint32_t(b << 16) | (function & 0xFFFF);
    return function;
  }
  std::vector<uint64_t> twins(uint32_t function, uint64_t mapper) override {
    std::vector<uint64_t> all;
    if ((function & 0xFFFF) < 0x8000) return all;
    const uint32_t first = twin(function);
    const uint64_t was = mapperNow();
    mapperTo(mapper);
    std::set<uint32_t> seen{functionAt(uint16_t(function))};
    for (int i = 0; i < 5; ++i) {
      const uint64_t clear = mapper & ~(uint64_t(0xFF) << (i * 8));
      for (uint64_t v = 0; v < std::min<size_t>(banks_, 256); ++v) {
        mapperTo(clear | v << (i * 8));
        const uint32_t there = functionAt(uint16_t(function));
        if (!seen.count(there) && twin(there) == first) seen.insert(there), all.push_back(mapperNow());
      }
    }
    mapperTo(was);
    return all;
  }
  uint8_t cartridge(uint32_t where) const override { return prg_[((where >> 16) % banks_) << 13 | (where & 0x1FFF)]; }
  bool lost() const override { return s.lost; }
  std::vector<ChipWrite>& writes() override { return writes_; }
  void run(uint64_t until, Watch* watch) override {
    if (watch) go(until, watch);
    else go(until, static_cast<Watch*>(nullptr));
  }

  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    auto say = [&](int where, int value) { out.push_back({0, uint16_t(where), uint8_t(value)}); };
    for (int i = 2; i < 4; ++i) out.push_back(bankWrite(i));
    say(0x15, 0x0F), say(0x17, 0x40);
    for (int i = 0; i < 0x14; ++i) {
      if (i == 9 || i == 13) continue;
      say(i, i == 0 || i == 4 || i == 0x0C ? (s.apu[i] & 0xC0) | 0x30 : i == 8 ? 0x80 : i == 0x11 ? s.apu[i] & 0x7F : s.apu[i]);
    }
    // (For the song's file alone, from kStood on: how loud the voices really stand. The search takes a voice for silent until the
    // song itself says how loud it is.)
    for (const int i : {0, 4, 8, 12}) out.push_back({0, uint16_t(kStood | i), s.apu[i]});
    if (board_ == 20) {
      // The Disk System's own voice: its wave first (written while 4089 allows it), then how it stands.
      const uint8_t* d = s.disk.sound;
      say(0x3F, 0x83), say(0x29, 0x80 | (d[0x49] & 3));
      for (int i = 0; i < 0x40; ++i) say(0x40 + i, d[i] & 0x3F);
      say(0x29, d[0x49]);
      for (const int r : {0x20, 0x24, 0x25, 0x26, 0x27, 0x2A, 0x22, 0x23}) say(r, d[r + 0x20]);
    }
    return out;
  }

  // A note is told once the writes have gone on to another voice: the two halves of a pitch come one after the other.
  // r: 20 what each voice plays, 28 to be looked at, 30 begun anew, 38 how loud.
  // The Disk System's own voice is the sixth: its loudness, pitch and switches (written 20, 22, 23, 29) are kept at 18-1B.
  uint32_t note(const ChipWrite& w, uint8_t* r) const override {
    const bool disk = board_ == 20 && w.where >= 0x20 && w.where < 0x40;
    if (w.where >= 0x20 && !disk) return 0;
    int here = w.where < 0x14 ? w.where >> 2 : -1;
    if (disk) {
      const int at = w.where == 0x20 ? 0x18 : w.where == 0x22 ? 0x19 : w.where == 0x23 ? 0x1A : w.where == 0x29 ? 0x1B : -1;
      if (at < 0) return 0;
      r[at] = w.value, here = 5, r[0x2D] = 1;
      if (w.where == 0x23) r[0x35] = 1;
    } else {
      const uint8_t was = r[w.where];
      r[w.where] = w.value;
      if (here >= 0) r[0x28 + here] = 1;
      if (here >= 0 && here < 4 && (w.where & 3) == 3) r[0x30 + here] = 1;
      if (w.where == 0x15) {
        for (int c = 0; c < 5; ++c) if (((was ^ w.value) >> c) & 1) r[0x28 + c] = 1, r[0x30 + c] = (w.value >> c) & 1;
      }
    }
    for (int c = 0; c < (board_ == 20 ? 6 : 5); ++c) {
      if (!r[0x28 + c] || c == here) continue;
      r[0x28 + c] = 0;
      const uint8_t* v = r + c * 4;
      const bool on = c == 5 ? !(r[0x1A] & 0x80) && !(r[0x1B] & 0x80) : (r[0x15] >> c) & 1;
      uint8_t pitch = 0, loud = 0;
      if (c == 5) {
        const int period = (r[0x1A] & 15) << 8 | r[0x19];
        loud = r[0x18] & 0x80 ? uint8_t(std::min(15, (r[0x18] & 0x3F) / 2)) : 8;
        if (on && loud && period) pitch = uint8_t(std::clamp<long>(std::lround(37 + 12 * std::log2(1789772.7 * period / 4194304.0 / 440)), 1, 255));
      } else if (c < 3) {
        const int period = (v[3] & 7) << 8 | v[2];
        loud = c == 2 ? (v[0] & 0x7F ? 8 : 0) : v[0] & 0x10 ? v[0] & 15 : 15;
        if (on && loud && period >= (c == 2 ? 2 : 8)) pitch = uint8_t(std::lround(133 - 12 * std::log2(double(period + 1))));
      } else if (c == 3) {
        loud = v[0] & 0x10 ? v[0] & 15 : 15;
        if (on && loud) pitch = uint8_t(1 + ((v[2] & 15) | (v[2] & 0x80) >> 3));
      } else if (on) {
        pitch = uint8_t(v[2] ? v[2] : 1), loud = 15;
      }
      const bool anew = r[0x30 + c] || loud > r[0x38 + c] + 3, same = pitch == r[0x20 + c];
      r[0x30 + c] = 0, r[0x38 + c] = loud, r[0x20 + c] = pitch;
      if (pitch && (!same || anew)) return uint32_t(c + 1) << 16 | pitch;
    }
    return 0;
  }
  double height(uint32_t note, bool& fine) const override {
    fine = false;
    const int channel = int(note >> 16);
    return (channel < 1 || channel > 3) && channel != 6 ? -1 : double(note & 0xFF) - (channel == 3 ? 12 : 0);
  }
  bool silent(const uint8_t* r) const override {
    return !(r[0x15] & 0x1F) && (board_ != 20 || (r[0x1A] & 0x80) || !((r[0x1A] & 15) << 8 | r[0x19]));
  }

  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& before, const std::vector<ChipWrite>& played, uint64_t from, uint64_t until, uint64_t loop) const override {
    // Some games say how loud a voice is only once, when the console is switched on (Arkista's Ring its triangle, The Chessmaster
    // its pulses): such a voice was missing. Where a song uses one without saying it, or says it late, it is as loud as it stood.
    std::vector<ChipWrite> standing;
    const std::vector<ChipWrite> writes = asLoudAsItStood(before, played, from, clocksASecond(), standing,
        [](int where) { return where < 0x10 && (where & 3) >= 2 ? where >> 2 : -1; }, [](int where) { return where < 0x10 && !(where & 3) ? where >> 2 : -1; });
    // Spoken words and drums come out of the cartridge: those parts go into the file as they are needed.
    uint32_t bank[4] = {};
    uint8_t at = 0, length = 0;
    std::vector<uint32_t> there(256, ~0u);  // which bank every 64 bytes from C000 on were taken from
    // (The Disk System's voice is the APU's with the top bit of its speed set.)
    return vgmOf(standing, writes, from, until, loop, clocksASecond(), 0x84, board_ == 20 ? 1789773u | 0x80000000u : pal_ ? 1662607u : 1789773u, 0xB4, [=, this](const ChipWrite& w, std::vector<uint8_t>& out) mutable {
      if (board_ == 20 && w.where >= 0x20 && w.where < 0x80) return false;
      if (w.where >= 0x100) {
        bank[w.where & 3] = uint32_t(w.value) | uint32_t(w.where >> 4 & 15) << 8;
        return true;
      }
      if (w.where == 0x12) at = w.value;
      if (w.where == 0x13) length = w.value;
      if (w.where != 0x15 || !(w.value & 0x10)) return w.where > 0x17;
      const uint32_t start = 0xC000 + at * 64u, end = std::min<uint32_t>(0x10000, (start + length * 16u + 1 + 63) & ~63u);
      bool known = true;
      for (uint32_t a = start; a < end; a += 64) {
        const uint32_t page = (a - 0xC000) >> 6, b = bank[2 + (page >> 7)];
        known = known && there[page] == b, there[page] = b;
      }
      if (known) return false;
      const uint32_t most = end - start;
      out.insert(out.end(), {0x67, 0x66, 0xC2, uint8_t(most + 2), uint8_t((most + 2) >> 8), 0, 0, uint8_t(start), uint8_t(start >> 8)});
      for (uint32_t a = start; a < end; ++a) out.push_back(prg_[((bank[(a >> 13) & 3] % banks_) << 13) | (a & 0x1FFF)]);
      return false;
    });
  }

private:
  std::shared_ptr<const std::vector<uint8_t>> file_;
  const bool pal_ = false;
  const uint8_t* prg_ = nullptr;
  size_t banks_ = 1, chr_ = 0, chrAt_ = 0;
  int board_ = 0;
  int around_ = 0;  // the board around an MMC3
  int part_ = 0;    // which kind of its board (NES 2.0's submapper)
  bool good_ = false, still_ = false;
  bool hold_ = false, held_ = false;  // the pages stay while a function of the recipe runs; one runs now
  std::vector<uint8_t> sram_, chrRam_;
  std::vector<uint8_t> bios_;                // the Disk System's
  std::vector<std::vector<uint8_t>> sides_;  // and the disk's
  bool turns_ = false, keeps_ = false, written_ = false;
  int hands_ = 0, with_ = 0;
  struct DiskFile { size_t at; uint32_t to, size; };  // a program or data file: where it lies in the image, where it goes
  std::vector<DiskFile> files_;
  std::vector<Load> loads_;
  std::vector<ChipWrite> writes_;
  Core s;

  // --- The Disk System ---
  // A side as the drive meets it: gaps between the blocks, each block after its mark (80) and before two check bytes.
  static std::vector<uint8_t> sideOf(const std::vector<uint8_t>& f, size_t which) {
    const size_t start = (f.size() >= 16 && std::memcmp(f.data(), "FDS\x1A", 4) == 0 ? 16 : 0) + 65500 * which;
    const size_t end = std::min(f.size(), start + 65500);
    std::vector<uint8_t> out(28300 / 8, 0);
    if (end < start + 56 || f[start] != 1) return {};
    for (size_t j = start; j < end;) {
      const uint8_t type = f[j];
      size_t length = 0;
      if (type == 1) length = 56;
      else if (type == 2) length = 2;
      else if (type == 3) length = 16;
      else if (type == 4 && j >= start + 3) length = 1 + size_t(f[j - 3]) + size_t(f[j - 2]) * 256;
      if (!length || j + length > end) break;
      out.push_back(0x80);
      out.insert(out.end(), f.begin() + std::ptrdiff_t(j), f.begin() + std::ptrdiff_t(j + length));
      out.push_back(0x4D), out.push_back(0x62);
      out.insert(out.end(), 976 / 8, 0);
      j += length;
    }
    if (out.size() < 65500 + 28300 / 8) out.resize(65500 + 28300 / 8, 0);
    return out;
  }
  // The files of a side that go into the main memory (not the pictures), those past its own count too.
  void filesOf(size_t which) {
    const std::vector<uint8_t>& f = *file_;
    const size_t start = sideAt(which), end = std::min(f.size(), start + 65500);
    for (size_t p = start + 58; p + 17 < end && f[p] == 3 && f[p + 16] == 4;) {
      const uint32_t to = uint32_t(f[p + 11] | f[p + 12] << 8), size = uint32_t(f[p + 13] | f[p + 14] << 8);
      if (p + 17 + size > end) break;
      if (f[p + 15] == 0 && size >= 64 && to >= 0x6000 && to + size <= 0xE000) files_.push_back({p + 17, to, size});
      p += 17 + size;
    }
  }
  bool lies(const DiskFile& f) const {  // (what changes in it are its variables)
    size_t same = 0;
    for (uint32_t i = 0; i < f.size; ++i) same += sram_[f.to - 0x6000 + i] == (*file_)[f.at + i];
    return same * 100 >= size_t(f.size) * 85;
  }
  size_t sideAt(size_t which) const { return (file_->size() >= 16 && std::memcmp(file_->data(), "FDS\x1A", 4) == 0 ? 16 : 0) + 65500 * which; }

  // The BIOS is about to compare the head of the side in the drive with the one the game asks for (its place: 0000; ten bytes
  // from the maker's number on, FF = never mind): the side it wants is the one that is in.
  void turnOver() {
    const uint16_t want = uint16_t(s.ram[0] | s.ram[1] << 8);
    for (size_t k = 0; k < sides_.size(); ++k) {
      const size_t j = (s.disk.side + k) % sides_.size(), at = sideAt(j) + 15;
      bool fits = !sides_[j].empty() && at + 10 <= file_->size();
      for (uint16_t i = 0; fits && i < 10; ++i) {
        const uint16_t a = uint16_t(want + i);
        const uint8_t b = a < 0x2000 ? s.ram[a & 0x7FF] : a >= 0x6000 ? get(a) : 0xFF;
        fits = b == 0xFF || b == (*file_)[at + i];
      }
      if (fits) { s.disk.side = uint32_t(j); return; }
    }
  }
  // Whether a disk is in. Asked for it again and again while nothing is being read, a game waits for somebody to take the disk
  // out and put another side in: after two thirds of a second that is done, and it takes three. (Some only watch the drive
  // all the time: once every side was in and nothing was read, the disk stays where it is.)
  bool diskIsIn() {
    auto& d = s.disk;
    if (!turns_) return true;
    if (s.clock < d.outUntil) return false;
    const uint32_t now = uint32_t(s.frame);
    if ((d.motor && !d.reset) || s.clock < d.outUntil + uint64_t(3 * 1789773) || now - d.askedIn > 90) d.asked = now;
    d.askedIn = now;
    if (now - d.asked < 40 || d.idle >= sides_.size()) return true;
    ++d.idle;
    d.side = uint32_t((d.side + 1) % sides_.size()), d.outUntil = s.clock + uint64_t(3 * 1789773);
    return false;
  }

  // Everything the drive and the counter did up to now.
  void diskNow() {
    auto& d = s.disk;
    for (;;) {
      const uint64_t next = std::min(d.timerAt, d.diskAt);
      if (next > s.clock) break;
      if (d.timerAt == next) {
        d.timerFlag = true;
        d.timerAt = d.repeat ? d.timerAt + uint64_t(d.reload) + 1 : kNever;
        if (!d.repeat) d.timer = false;
      } else {
        diskStep(next);
      }
    }
    s.mapFlag = d.timerFlag || d.diskFlag;
    s.mapIrq = std::min(d.timerAt, d.diskAt);
  }
  // One byte's time of the drive.
  void diskStep(uint64_t at) {
    auto& d = s.disk;
    if (!d.motor) { d.head = true, d.scanning = false, d.diskAt = kNever; return; }
    if (d.reset && !d.scanning) { d.diskAt = at + 150; return; }
    if (d.head) { d.head = false, d.at = 0, d.gap = false, d.idle = 0, d.diskAt = at + 50000, loads_.push_back({at, at}); return; }
    d.scanning = true;
    if (!loads_.empty()) loads_.back().to = at;
    bool irq = d.irq;
    if (d.reading) {
      const uint8_t b = d.at < sides_[d.side].size() ? sides_[d.side][d.at] : 0;
      if (!d.ready) d.gap = false;
      else if (b && !d.gap) d.gap = true, irq = false;
      if (d.gap) {
        d.done = true, d.data = b;
        if (irq) d.diskFlag = true;
      }
    } else {
      // (Writing. The two check bytes are never looked at here.)
      if (keeps_ && d.at < sides_[d.side].size()) sides_[d.side][d.at] = d.ready && !d.crc ? d.out : 0, written_ = true;
      d.gap = false;
      if (!d.crc) {
        d.done = true;
        if (irq) d.diskFlag = true;
      }
    }
    if (++d.at >= sides_[d.side].size()) {
      d.motor = false;
      if (irq) d.diskFlag = true;
    }
    d.diskAt = at + 150;
  }
  uint8_t diskIn(uint16_t a) {
    diskNow();
    auto& d = s.disk;
    uint8_t v = 0x40;
    if (a == 0x4030) {
      v = uint8_t((d.timerFlag ? 1 : 0) | (d.done ? 2 : 0));  // (bit 6 says the head has reached the end)
      d.done = false, d.timerFlag = d.diskFlag = false;
    } else if (a == 0x4031) {
      v = d.data, d.done = false, d.diskFlag = false;
    } else if (a == 0x4032) {
      v = diskIsIn() ? uint8_t(0x40 | (d.scanning ? 0 : 2)) : 0x47;  // (a disk is in, and may be written)
    } else if (a == 0x4033) {
      v = 0x80;
    } else if (a >= 0x4040 && a < 0x4080) {
      v = uint8_t(0x40 | (d.sound[a - 0x4040] & 0x3F));
    }
    s.mapFlag = d.timerFlag || d.diskFlag;
    return v;
  }
  void diskOut(uint16_t a, uint8_t v) {
    diskNow();
    auto& d = s.disk;
    switch (a) {
      case 0x4020: d.reload = uint16_t((d.reload & 0xFF00) | v); break;
      case 0x4021: d.reload = uint16_t((d.reload & 0xFF) | v << 8); break;
      case 0x4022:
        d.repeat = v & 1, d.timer = (v & 2) && d.io;
        d.timerAt = d.timer ? s.clock + uint64_t(d.reload) + 1 : kNever;
        if (!d.timer) d.timerFlag = false;
        break;
      case 0x4023:
        d.io = v & 1;
        if (!d.io) d.timer = false, d.timerAt = kNever, d.timerFlag = d.diskFlag = false;
        writes_.push_back({s.clock, 0x3F, v});
        break;
      case 0x4024: d.out = v, d.done = false, d.diskFlag = false; break;
      case 0x4025:
        d.motor = v & 1, d.reset = v & 2, d.reading = v & 4, d.horizontal = v & 8, d.crc = v & 0x10, d.ready = v & 0x40, d.irq = v & 0x80;
        d.diskFlag = false;
        if (!d.motor) d.head = true, d.scanning = false, d.diskAt = kNever;
        else if (d.diskAt == kNever) d.diskAt = s.clock + 1;
        break;
      default:
        if (a >= 0x4040 && a < 0x40A0) {
          d.sound[a - 0x4040] = v;
          writes_.push_back({s.clock, uint16_t(a < 0x4080 ? 0x40 + (a - 0x4040) : 0x20 + (a - 0x4080)), v});
        }
        break;
    }
    s.mapFlag = d.timerFlag || d.diskFlag;
    s.mapIrq = std::min(d.timerAt, d.diskAt);
    plan();
  }

  ChipWrite bankWrite(int i) const { return {s.clock, uint16_t(0x100 | i | (s.slot[i] >> 8 & 15) << 4), uint8_t(s.slot[i])}; }

  uint64_t mapperNow() const {
    uint64_t v = 0;
    for (int i = 8; i-- > 0;) v = v << 8 | s.map[i];
    return v;
  }
  void mapperTo(uint64_t v) {
    for (int i = 0; i < 8; ++i) s.map[i] = uint8_t(v >> (i * 8));
    lay();
  }

#include "nes_boards.inc"

  // --- Time ---
  // A picture has 262 lines of 341/3 clocks (in Europe 312 of 341/3.2); 0 is the first one seen, at 241 the picture is done.
  uint64_t frameStart() const { return uint64_t(double(s.frame) * clocksAFrame()); }
  uint64_t dots(int64_t n) const { return uint64_t(pal_ ? n * 5 / 16 : n / 3); }
  uint64_t lineEnd(int line) const { return frameStart() + dots(line * 341 + 260); }
  uint64_t done() const { return dots(241 * 341); }
  bool drawing() const { return s.mask & 0x18; }
  bool byLines() const { return board_ == 4 || board_ == 118 || board_ == 119 || board_ == 5 || board_ == 64 || board_ == 48; }

  void plan() {
    uint64_t next = s.line <= 241 ? frameStart() + done() : uint64_t(double(s.frame + 1) * clocksAFrame());
    if (byLines() && s.line < 241) next = std::min(next, lineEnd(s.line));
    s.event = std::max(std::min({next, s.frameIrq, s.dmcIrq, s.mapIrq}), s.clock);
  }

  void events() {
    if (s.frameIrq <= s.clock) s.frameFlag = true, s.frameIrq += pal_ ? 33254 : 29830;
    if (s.dmcIrq <= s.clock) s.dmcFlag = true, s.dmcIrq = kNever;
    if (board_ == 20) diskNow();
    else if (s.mapIrq <= s.clock) s.mapFlag = true, s.mapIrq = s.mapEvery ? s.mapIrq + s.mapEvery : kNever;
    if (byLines()) {
      while (s.line < 241 && lineEnd(s.line) <= s.clock) {
        if (drawing() && s.line < 240) {
          if (board_ == 5) {
            if (s.line == s.irq[0] && s.irq[0]) s.irq[5] |= 0x80, s.mapFlag = s.irq[3];
          } else {
            if (!s.irq[1] || s.irq[2]) s.irq[1] = s.irq[0], s.irq[2] = 0;
            else --s.irq[1];
            if (!s.irq[1] && s.irq[3]) s.mapFlag = true;
          }
        }
        ++s.line;
      }
    }
    if (s.line <= 241 && s.clock >= frameStart() + done()) {
      s.line = 242, s.status |= 0x80, s.irq[5] = 0;
      if (s.control & 0x80) s.nmi = true;
      press();
    }
    if (s.clock >= uint64_t(double(s.frame + 1) * clocksAFrame())) ++s.frame, s.line = 0, s.status &= 0x1F;
    plan();
  }

  void press() {
    // Nobody is there at first; then somebody presses Start and A, and waits a moment in between.
    s.pad = 0;
    if (hands_ == kNobody) return;
    if (hands_) {
      // (Somebody else: one button after the other as the lot falls, the same every time. For menus where Start and A alone
      // lead nowhere.)
      const uint64_t every = hands_ & 1 ? 45 : 90;
      if (s.frame < 420 || s.frame % every >= 8) return;
      uint32_t x = uint32_t(s.frame / every) * 2654435761u ^ uint32_t(hands_) * 2246822519u;
      x ^= x >> 15, x *= 3266489917u, x ^= x >> 13, x *= 668265263u, x ^= x >> 16;
      static const uint8_t lots[2][33] = {"\x08\x08\x08\x08\x08\x08\x08\x08\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x20\x20\x20\x20\x20\x20\x80\x80\x80\x04\x02\x10\x40",
                                          "\x08\x08\x08\x08\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x20\x20\x20\x20\x80\x80\x80\x80\x80\x04\x02\x10\x40"};
      s.pad = lots[hands_ >> 1 & 1][x & 31];
      return;
    }
    if (s.frame > 700) {
      const uint64_t t = (s.frame - 700) % 240;
      if (t < 8) s.pad = 0x08;                     // Start
      else if (t >= 120 && t < 128) s.pad = 0x01;  // A
    }
  }

  // --- Memory ---
  uint32_t functionAt(uint16_t pc) const { return (pc >= 0x8000 ? uint32_t(s.slot[(pc >> 13) & 3]) : 0xFFFu) << 16 | pc; }

  uint8_t get(uint16_t a) {
    if (a >= 0x8000) return prg_[size_t(s.slot[(a >> 13) & 3]) << 13 | (a & 0x1FFF)];
    if (board_ == 20 && a >= 0x4020 && a < 0x6000) return diskIn(a);
    if (a < 0x2000) return s.ram[a & 0x7FF];
    if (a >= 0x6000) {
      // (Sunsoft's board can show program there.)
      if (board_ == 69 && !(s.map[5] & 0x40) && s.map[6]) return prg_[size_t(s.map[5] & 0x3F) % banks_ << 13 | (a & 0x1FFF)];
      if (board_ == 80) return a >= 0x7F00 && s.map[5] == 0xA3 ? sram_[0x1F00 | (a & 0x7F)] : uint8_t(a >> 8);  // (128 bytes, for who knows the word)
      if (board_ == 188) return s.pad ? 2 : 3;  // (the microphone's two buttons)
      return sram_[a - 0x6000];
    }
    if (a < 0x4000) return screen(a & 7);
    if (a < 0x4020) return in(a & 0x1F);
    if (board_ == 5) {
      if (a >= 0x5C00) return s.extra[a - 0x5C00];
      if (a == 0x5205) return uint8_t(s.times[0] * s.times[1]);
      if (a == 0x5206) return uint8_t((s.times[0] * s.times[1]) >> 8);
      if (a == 0x5204) {
        const uint8_t v = uint8_t((s.irq[5] & 0x80) | (s.line < 240 && drawing() ? 0x40 : 0));
        s.irq[5] = 0, s.mapFlag = false;
        return v;
      }
    }
    if (board_ == 19 && a >= 0x5000) {  // (its counter as it runs: Kaijuu Monogatari waits for a number)
      const uint32_t now = !s.irq[3] ? s.count : s.mapIrq == kNever ? 0x7FFF : uint32_t(0x8000 - std::min<uint64_t>(0x8000, s.mapIrq > s.clock ? s.mapIrq - s.clock : 1));
      return a < 0x5800 ? uint8_t(now) : uint8_t(now >> 8);
    }
    return uint8_t(a >> 8);
  }

  uint8_t* videoAt(uint16_t a) {
    a &= 0x3FFF;
    if (a >= 0x3F00) return &s.palette[a & (a & 3 ? 0x1F : 0x0F)];
    if (a >= 0x2000) return &s.names[a & 0xFFF & ((board_ == 20 ? !s.disk.horizontal : (*file_)[6] & 1) ? 0x7FF : 0xBFF)];
    if (chr_) return nullptr;
    return &chrRam_[a];
  }

  // Where in the pictures' part: some games keep text, tables or even program there.
  size_t picture(uint16_t a) const {
    const uint8_t* c = s.chr;
    if (board_ == 1 || board_ == 155) return s.map[0] & 0x10 ? size_t(c[a >> 12 & 1]) << 12 | (a & 0xFFF) : size_t(c[0] >> 1) << 13 | a;
    if (board_ == 4 || board_ == 118 || board_ == 119 || board_ == 206 || board_ == 95) {
      const int slot = (a >> 10) ^ (s.map[0] & 0x80 ? 4 : 0);
      return slot < 4 ? size_t(c[slot >> 1] & ~1) << 10 | (a & 0x7FF) : size_t(c[slot - 2]) << 10 | (a & 0x3FF);
    }
    if (board_ == 33 || board_ == 48 || board_ == 80) {  // (two of 2 KB, four of 1 KB)
      const int slot = a >> 10 & 7, two = c[slot >> 1] & 0xFF;
      return slot < 4 ? size_t(board_ == 80 ? two >> 1 : two) << 11 | (a & 0x7FF) : size_t(c[slot - 2]) << 10 | (a & 0x3FF);
    }
    if (board_ == 16 || board_ == 159 || board_ == 19 || board_ == 69 || board_ == 18) return size_t(c[a >> 10 & 7]) << 10 | (a & 0x3FF);
    return size_t(s.map[7]) << 13 | a;
  }

  uint8_t screen(int r) {
    if (r == 4) return s.oam[s.oamAt];
    if (r == 2) {
      uint8_t v = s.status;
      // The first sprite is met while its line is drawn.
      const int64_t in = int64_t(s.clock) - int64_t(frameStart());
      const int y = s.oam[0];
      if ((s.mask & 0x18) == 0x18 && y < 239 && in > int64_t(dots((y + 4) * 341 + s.oam[3])) && in < (pal_ ? 33133 : 29666)) v |= 0x60;
      s.status &= 0x7F, s.latch = 0;
      return v;
    }
    if (r != 7) return 0;
    const uint16_t a = s.video & 0x3FFF;
    const uint8_t* at = videoAt(a);
    uint8_t v = s.buffer;
    s.buffer = at ? *at : s.map[7] & 0x80 ? 0xFF : (*file_)[chrAt_ + picture(a) % chr_];
    if (a >= 0x3F00) v = s.buffer;
    s.video = uint16_t(s.video + (s.control & 4 ? 32 : 1));
    return v;
  }

  uint8_t in(int r) {
    if (r == 0x15) {
      uint8_t v = uint8_t((s.frameFlag ? 0x40 : 0) | (s.dmcFlag ? 0x80 : 0));
      for (int i = 0; i < 5; ++i) if (((s.apu[0x15] >> i) & 1) && s.ends[i] > s.clock) v |= uint8_t(1 << i);
      s.frameFlag = false;
      return v;
    }
    if (r != 0x16 && r != 0x17) return 0x40;
    uint8_t& line = s.shift[r & 1];
    if (s.strobe & 1) line = r == 0x16 ? s.pad : 0;
    const uint8_t v = 0x40 | (line & 1);
    line = uint8_t(line >> 1 | 0x80);
    return v;
  }

  void put(uint16_t a, uint8_t v) {
    if (a < 0x2000) { s.ram[a & 0x7FF] = v; return; }
    if (a < 0x4000) {
      switch (a & 7) {
        case 0: if ((v & 0x80) && !(s.control & 0x80) && (s.status & 0x80)) s.nmi = s.held = true; s.control = v; return;
        case 1: s.mask = v; return;
        case 3: s.oamAt = v; return;
        case 4: s.oam[s.oamAt++] = v; return;
        case 5: s.latch ^= 1; return;
        case 6: s.latch ^= 1, s.video = s.latch ? uint16_t((s.video & 0xFF) | (v & 0x3F) << 8) : uint16_t((s.video & 0xFF00) | v); return;
        case 7:
          if (uint8_t* at = videoAt(s.video)) *at = v;
          s.video = uint16_t(s.video + (s.control & 4 ? 32 : 1));
          return;
        default: return;
      }
    }
    if (a < 0x4020) return sound(a & 0x1F, v);
    if (board_ == 20) {
      if (a >= 0x6000 && a < 0xE000) sram_[a - 0x6000] = v;
      else if (a < 0x4100) diskOut(a, v);
      return;
    }
    if (board_ == 80) {
      if (a >= 0x7F00 && a < 0x8000 && s.map[5] == 0xA3) sram_[0x1F00 | (a & 0x7F)] = v;
    } else if (a >= 0x6000 && a < 0x8000) sram_[a - 0x6000] = v;
    if (!held_) board(a, v);
  }

  void sound(int r, uint8_t v) {
    if (r == 0x14) {
      for (int i = 0; i < 256; ++i) s.oam[uint8_t(s.oamAt + i)] = get(uint16_t(v << 8 | i));
      s.clock += 513;
      return;
    }
    if (r == 0x16) {
      if ((s.strobe & 1) && !(v & 1)) s.shift[0] = s.pad, s.shift[1] = 0;
      s.strobe = v;
      return;
    }
    s.apu[r] = v;
    if (r < 0x18) writes_.push_back({s.clock, uint16_t(r), v});
    static const uint8_t lengths[32] = {10, 254, 20, 2, 40, 4, 80, 6, 160, 8, 60, 10, 14, 12, 26, 14, 12, 16, 24, 18, 48, 20, 96, 22, 192, 24, 72, 26, 16, 28, 32, 30};
    if (r < 0x10 && (r & 3) == 3) {
      const int c = r >> 2;
      const bool endless = c == 2 ? s.apu[8] & 0x80 : s.apu[c * 4] & 0x20;
      s.ends[c] = endless ? kNever : s.clock + uint64_t(lengths[v >> 3]) * 14915;
    } else if (r == 0x15) {
      static const uint16_t american[16] = {428, 380, 340, 320, 286, 254, 226, 214, 190, 160, 142, 128, 106, 84, 72, 54},
          european[16] = {398, 354, 316, 298, 276, 236, 210, 198, 176, 148, 132, 118, 98, 78, 66, 50};
      const uint16_t* rates = pal_ ? european : american;
      s.dmcFlag = false;
      if (v & 0x10) {
        if (s.ends[4] <= s.clock) s.ends[4] = s.clock + uint64_t(s.apu[0x13] * 16 + 1) * 8 * rates[s.apu[0x10] & 15];
        s.dmcIrq = (s.apu[0x10] & 0xC0) == 0x80 ? s.ends[4] : kNever;
      } else {
        s.ends[4] = 0, s.dmcIrq = kNever;
      }
      plan();
    } else if (r == 0x10 && !(v & 0x80)) {
      s.dmcFlag = false;
    } else if (r == 0x17) {
      s.frameIrq = v & 0xC0 ? kNever : s.clock + (pal_ ? 33254 : 29830);
      if (v & 0x40) s.frameFlag = false;
      plan();
    }
  }

  void push(uint8_t v) { s.ram[0x100 | s.sp--] = v; }
  uint8_t pop() { return s.ram[0x100 | ++s.sp]; }

  template <class W> void go(uint64_t until, W* watch);
  uint64_t direct_ = 0;  // the last sample written by hand
};

// --- The processor -------------------------------------------------------------------------------------------------

constexpr uint8_t kCycles[256] = {
    7, 6, 0, 8, 3, 3, 5, 5, 3, 2, 2, 2, 4, 4, 6, 6, 2, 5, 0, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7, 6, 6, 0, 8, 3, 3, 5, 5, 4, 2, 2, 2, 4, 4, 6, 6, 2, 5, 0, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
    6, 6, 0, 8, 3, 3, 5, 5, 3, 2, 2, 2, 3, 4, 6, 6, 2, 5, 0, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7, 6, 6, 0, 8, 3, 3, 5, 5, 4, 2, 2, 2, 5, 4, 6, 6, 2, 5, 0, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
    2, 6, 2, 6, 3, 3, 3, 3, 2, 2, 2, 2, 4, 4, 4, 4, 2, 6, 0, 6, 4, 4, 4, 4, 2, 5, 2, 5, 5, 5, 5, 5, 2, 6, 2, 6, 3, 3, 3, 3, 2, 2, 2, 2, 4, 4, 4, 4, 2, 5, 0, 5, 4, 4, 4, 4, 2, 4, 2, 4, 4, 4, 4, 4,
    2, 6, 2, 8, 3, 3, 5, 5, 2, 2, 2, 2, 4, 4, 6, 6, 2, 5, 0, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7, 2, 6, 2, 8, 3, 3, 5, 5, 2, 2, 2, 2, 4, 4, 6, 6, 2, 5, 0, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7};

template <class W>
void Famicom::go(uint64_t until, W* watch) {
  auto stack = [&] { return uint32_t(0x100 | s.sp); };
  auto tell = [&](int how) {
    if (!watch) return;
    const uint8_t r[kRegisters] = {s.a, s.x, s.y};
    watch->now = s.clock;
    if (how == 2) watch->jump(functionAt(s.pc), stack(), r, mapperNow());
    else watch->enter(functionAt(s.pc), stack(), how == 1, r, mapperNow());
  };
  auto rd = [&](uint16_t a) -> uint8_t {
    if (watch) {
      if (a >= 0x8000) watch->cartridge(functionAt(a));
      else if (a < 0x2000 || a >= 0x6000) watch->read(a < 0x2000 ? a & 0x7FF : a);
      if (board_ == 20 && a >= 0x6000 && a < 0x8000) watch->cartridge(functionAt(a));  // (a disk's program may lie there)
    }
    wild += (a >= 0x2000 && a < 0x4000 && (a & 7) != 2 && (a & 7) != 7) || (a >= 0x4018 && a < 0x4800 && !(board_ == 20 && a >= 0x4030 && a < 0x40A0));  // (the picture chip, or nothing)
    return get(a);
  };
  auto wr = [&](uint16_t a, uint8_t v) {
    if (watch) {
      watch->now = s.clock;
      if (a < 0x2000) watch->write(a & 0x7FF, v);
      else if (a >= 0x4000 && a < 0x4016 && a != 0x4014 && (a != 0x4011 || s.clock - direct_ > 20000)) watch->sound();
      else if (board_ == 20 && a >= 0x4080 && a < 0x40A0) watch->sound();
      if (a == 0x4011) direct_ = s.clock;  // (speech, sample by sample: thousands of writes that are no music)
      else if (a >= 0x6000 && a < (board_ == 20 ? 0xE000 : 0x8000)) watch->write(a, v);
    }
    put(a, v);
  };
  auto fetch = [&]() -> uint8_t { return get(s.pc++); };
  auto word = [&]() -> uint16_t {
    const uint16_t v = uint16_t(get(s.pc) | get(uint16_t(s.pc + 1)) << 8);
    s.pc = uint16_t(s.pc + 2);
    return v;
  };
  auto pair = [&](uint8_t z) { const uint8_t low = rd(z); return uint16_t(low | rd(uint8_t(z + 1)) << 8); };
  auto nz = [&](uint8_t v) { s.p = uint8_t((s.p & ~0x82) | (v & 0x80) | (v ? 0 : 2)); return v; };
  auto carry = [&](bool c) { s.p = uint8_t((s.p & ~1) | (c ? 1 : 0)); };
  auto add = [&](uint8_t v) {
    const int r = s.a + v + (s.p & 1);
    s.p = uint8_t((s.p & ~0x41) | (r > 255 ? 1 : 0) | ((~(s.a ^ v) & (s.a ^ r) & 0x80) >> 1));
    s.a = nz(uint8_t(r));
  };
  auto compare = [&](uint8_t r, uint8_t v) { carry(r >= v), nz(uint8_t(r - v)); };
  auto interrupt = [&](uint16_t vector) {
    push(uint8_t(s.pc >> 8)), push(uint8_t(s.pc)), push(uint8_t((s.p & ~0x10) | 0x20));
    s.p |= 4;
    s.pc = uint16_t(get(vector) | get(uint16_t(vector + 1)) << 8);
    s.clock += 7;
    tell(1);
  };
  // Where an instruction's value lies.
  auto where = [&](int mode) -> uint16_t {
    switch (mode) {
      case 0: return pair(uint8_t(fetch() + s.x));    // (zp,x)
      case 1: return fetch();                          // zp
      case 3: return word();                           // abs
      case 4: return uint16_t(pair(fetch()) + s.y);    // (zp),y
      case 5: return uint8_t(fetch() + s.x);           // zp,x
      case 6: return uint16_t(word() + s.y);           // abs,y
      case 7: return uint16_t(word() + s.x);           // abs,x
      default: return s.pc++;                          // the next byte
    }
  };

  while (s.clock < until && !s.lost) {
    if (turns_ && s.pc == 0xE445) turnOver();
    if (s.clock >= s.event) events();
    if (s.nmi && s.held) {
      s.held = false;  // (switched on while the picture is done already: one more instruction comes first)
    } else if (s.nmi) {
      // (A program that waits for this very moment sees it first, when it looks just then.)
      const bool looks = !s.late && s.pc != kRest && (get(s.pc) == 0xAD || get(s.pc) == 0x2C) && get(uint16_t(s.pc + 1)) == 2 && get(uint16_t(s.pc + 2)) == 0x20;
      s.late = looks;
      if (!looks) {
        s.nmi = false;
        if (!still_) interrupt(0xFFFA);
      }
    } else if (!(s.p & 4) && !still_ && !s.soon && (s.frameFlag || s.dmcFlag || s.mapFlag)) {
      interrupt(0xFFFE);
    }
    s.soon = false;
    if (s.pc == kRest) {
      s.clock = std::max(s.clock + 1, std::min(until, s.event));
      continue;
    }
    if (s.pc >= 0x2000 && s.pc < 0x6000 && board_ != 5) { s.lost = true; break; }
    const uint8_t op = fetch();
    int cycles = kCycles[op];
    switch (op) {
      case 0x00:
        // (It ran into empty space? Two games do so on purpose: the way out of it is their start.)
        if (!get(s.pc) && !get(uint16_t(s.pc + 1)) && ++s.blanks > 2000) { s.lost = true; break; }
        ++s.pc;
        push(uint8_t(s.pc >> 8)), push(uint8_t(s.pc)), push(s.p | 0x30);
        s.p |= 4, s.pc = uint16_t(get(0xFFFE) | get(0xFFFF) << 8);
        tell(0);
        break;
      case 0x20: {
        const uint16_t a = word(), back = uint16_t(s.pc - 1);
        push(uint8_t(back >> 8)), push(uint8_t(back)), s.pc = a;
        tell(0);
        break;
      }
      case 0x60: {
        const uint8_t low = pop();
        s.pc = uint16_t((low | pop() << 8) + 1);
        if (watch) {
          watch->left(stack());
          // (A jump through a table: the address was put there by hand.)
          if (s.pc >= 0x8003 && get(uint16_t(s.pc - 3)) != 0x20) tell(2);
        }
        break;
      }
      case 0x40: {
        s.p = uint8_t((pop() & ~0x10) | 0x20);
        const uint8_t low = pop();
        s.pc = uint16_t(low | pop() << 8);
        if (watch) watch->left(stack());
        break;
      }
      case 0x4C: s.pc = word(), tell(2); break;
      case 0x6C: {
        const uint16_t a = word();
        const uint8_t low = rd(a);
        s.pc = uint16_t(low | rd(uint16_t((a & 0xFF00) | uint8_t(a + 1))) << 8);
        tell(2);
        break;
      }
      case 0x10: case 0x30: case 0x50: case 0x70: case 0x90: case 0xB0: case 0xD0: case 0xF0: {
        static const uint8_t flag[] = {0x80, 0x40, 1, 2};
        const int8_t d = int8_t(fetch());
        if (((s.p & flag[op >> 6]) != 0) == (((op >> 5) & 1) != 0)) s.pc = uint16_t(s.pc + d), ++cycles;
        break;
      }
      case 0x08: push(s.p | 0x30); break;
      case 0x28: s.soon = s.p & 4, s.p = uint8_t((pop() & ~0x10) | 0x20); break;
      case 0x48: push(s.a); break;
      case 0x68: s.a = nz(pop()); break;
      case 0x18: s.p &= uint8_t(~1); break;
      case 0x38: s.p |= 1; break;
      case 0x58: s.soon = s.p & 4, s.p &= uint8_t(~4); break;
      case 0x78: s.p |= 4; break;
      case 0xB8: s.p &= uint8_t(~0x40); break;
      case 0xD8: s.p &= uint8_t(~8); break;
      case 0xF8: s.p |= 8; break;
      case 0x88: nz(--s.y); break;
      case 0xC8: nz(++s.y); break;
      case 0xCA: nz(--s.x); break;
      case 0xE8: nz(++s.x); break;
      case 0x8A: s.a = nz(s.x); break;
      case 0x98: s.a = nz(s.y); break;
      case 0xA8: s.y = nz(s.a); break;
      case 0xAA: s.x = nz(s.a); break;
      case 0xBA: s.x = nz(s.sp); break;
      case 0x9A: s.sp = s.x; break;
      case 0x24: case 0x2C: {
        const uint8_t v = rd(where(op == 0x24 ? 1 : 3));
        s.p = uint8_t((s.p & ~0xC2) | (v & 0xC0) | (v & s.a ? 0 : 2));
        break;
      }
      case 0x84: case 0x8C: case 0x94: wr(where((op >> 2) & 7), s.y); break;
      case 0x86: case 0x8E: wr(where((op >> 2) & 7), s.x); break;
      case 0x96: wr(uint8_t(fetch() + s.y), s.x); break;
      case 0xA0: s.y = nz(fetch()); break;
      case 0xA2: s.x = nz(fetch()); break;
      case 0xA4: case 0xAC: case 0xB4: case 0xBC: s.y = nz(rd(where((op >> 2) & 7))); break;
      case 0xA6: case 0xAE: s.x = nz(rd(where((op >> 2) & 7))); break;
      case 0xB6: s.x = nz(rd(uint8_t(fetch() + s.y))); break;
      case 0xBE: s.x = nz(rd(uint16_t(word() + s.y))); break;
      case 0xC0: compare(s.y, fetch()); break;
      case 0xC4: case 0xCC: compare(s.y, rd(where((op >> 2) & 7))); break;
      case 0xE0: compare(s.x, fetch()); break;
      case 0xE4: case 0xEC: compare(s.x, rd(where((op >> 2) & 7))); break;
      case 0x0A: carry(s.a & 0x80), s.a = nz(uint8_t(s.a << 1)); break;
      case 0x4A: carry(s.a & 1), s.a = nz(uint8_t(s.a >> 1)); break;
      case 0x2A: { const uint8_t v = uint8_t(s.a << 1 | (s.p & 1)); carry(s.a & 0x80), s.a = nz(v); break; }
      case 0x6A: { const uint8_t v = uint8_t(s.a >> 1 | (s.p & 1) << 7); carry(s.a & 1), s.a = nz(v); break; }
      // Nothing, in many lengths.
      case 0x1A: case 0x3A: case 0x5A: case 0x7A: case 0xDA: case 0xEA: case 0xFA: break;
      case 0x80: case 0x82: case 0x89: case 0xC2: case 0xE2: case 0x04: case 0x44: case 0x64: case 0x14: case 0x34: case 0x54: case 0x74: case 0xD4: case 0xF4: ++s.pc; break;
      case 0x0C: case 0x1C: case 0x3C: case 0x5C: case 0x7C: case 0xDC: case 0xFC: s.pc = uint16_t(s.pc + 2); break;
      case 0x02: case 0x12: case 0x22: case 0x32: case 0x42: case 0x52: case 0x62: case 0x72: case 0x92: case 0xB2: case 0xD2: case 0xF2:
      case 0x0B: case 0x2B: case 0x4B: case 0x6B: case 0x8B: case 0xAB: case 0xCB: case 0x9B: case 0x9C: case 0x9E: case 0x9F: case 0x93: case 0xBB: s.lost = true; break;
      default: {
        const int mode = (op >> 2) & 7, what = op >> 5;
        if ((op & 3) == 1) {
          if (what == 4) { wr(where(mode), s.a); break; }
          const uint8_t v = rd(where(mode));
          switch (what) {
            case 0: s.a = nz(s.a | v); break;
            case 1: s.a = nz(s.a & v); break;
            case 2: s.a = nz(s.a ^ v); break;
            case 3: add(v); break;
            case 5: s.a = nz(v); break;
            case 6: compare(s.a, v); break;
            default: add(uint8_t(~v));
          }
          break;
        }
        // Read, change, write; with 3 at the end both halves at once, as nobody meant it.
        const bool both = (op & 3) == 3;
        if (what == 4) { wr(mode == 5 ? uint8_t(fetch() + s.y) : where(mode), s.a & s.x); break; }
        if (what == 5) { s.a = s.x = nz(rd(mode == 5 ? uint8_t(fetch() + s.y) : mode == 7 ? uint16_t(word() + s.y) : where(mode))); break; }
        if (both && mode == 2) { add(uint8_t(~fetch())); break; }
        const uint16_t a = where(mode);
        uint8_t v = rd(a);
        // (What was there is written back first: some boards listen to that.)
        if (a >= 0x8000) board(a, v);
        if (a >= 0x8000 && (board_ == 1 || board_ == 105 || board_ == 155)) { s.clock += uint64_t(cycles); break; }
        switch (what) {
          case 0: carry(v & 0x80), v = uint8_t(v << 1); break;
          case 1: { const uint8_t r = uint8_t(v << 1 | (s.p & 1)); carry(v & 0x80), v = r; break; }
          case 2: carry(v & 1), v = uint8_t(v >> 1); break;
          case 3: { const uint8_t r = uint8_t(v >> 1 | (s.p & 1) << 7); carry(v & 1), v = r; break; }
          case 6: --v; break;
          default: ++v;
        }
        wr(a, v);
        if (!both) nz(v);
        else if (what == 0) s.a = nz(s.a | v);
        else if (what == 1) s.a = nz(s.a & v);
        else if (what == 2) s.a = nz(s.a ^ v);
        else if (what == 3) add(v);
        else if (what == 6) compare(s.a, v);
        else add(uint8_t(~v));
      }
    }
    s.clock += uint64_t(cycles);
  }
}

} // namespace

std::unique_ptr<ChipMachine> famicomDisk(std::shared_ptr<const std::vector<uint8_t>> disk, const std::vector<uint8_t>& bios, bool turns) {
  if (!disk || disk->size() < 65500 || bios.size() != 0x2000) return nullptr;
  auto machine = std::make_unique<Famicom>(std::move(disk), bios, turns);
  if (!machine->good()) return nullptr;
  return machine;
}

// (Newer heads say for which console a cartridge was made.)
bool famicomPal(const std::vector<uint8_t>& rom) { return rom.size() > 16 && !std::memcmp(rom.data(), "NES\x1A", 4) && (rom[7] & 12) == 8 && (rom[12] & 3) == 1; }
std::unique_ptr<ChipMachine> famicom(std::shared_ptr<const std::vector<uint8_t>> rom, bool pal) {
  if (!rom || rom->size() < 0x4010 || std::memcmp(rom->data(), "NES\x1A", 4) != 0) return nullptr;
  auto machine = std::make_unique<Famicom>(std::move(rom), pal);
  if (!machine->good()) return nullptr;
  return machine;
}

} // namespace gamemusic
