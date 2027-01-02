// Amiga 500: the computer with 512 KB of memory its chips can see and as much beside it, its Kickstart (the user's own file) and a
// disk drive. The disk is started as at home, without a picture, and what the program tells the sound chip (Paula) is watched: see
// watch.h. Paula plays recordings out of memory, so a song is written down as what each voice was heard to play: see paulaSong.
// The writes the search sees: 0x40 + voice * 4: how high (two bytes), how loud; 0x60 the filter; 0xE00 and 0xF00 a note;
// 0x100 + voice * 4: a voice begins the piece with this number (three bytes), 0x103 + voice * 4: it stops.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <set>

#include "boardcore.h"
#include "m68000.h"
#include "stdisk.h"
#include "watch.h"

namespace gamemusic {
namespace {

constexpr uint64_t kAmNever = ~uint64_t(0);
constexpr uint32_t kAmHalf = 0x80000, kAmRam = 2 * kAmHalf;
constexpr uint64_t kAmLine = 454;

struct AmVoice {
  uint32_t place, at, left;        // where the next piece lies; where this one is being read, and how many words of it are left
  uint16_t length, period, data;
  uint8_t volume;
  bool wanted, on, byHand, fresh;  // told to read from memory; sounding; fed by the program itself, which has brought the next word
  uint64_t ends;                   // when the present word is over
  // For the search: what was told last, and when to look.
  uint64_t tellAt;
  uint16_t told, seen;
  uint8_t same, quiet;
};

struct AmCia {
  uint8_t port[2], way[2], serial, flags, mask, control[2];
  uint16_t latch[2], count[2];
  uint64_t base[2];                // when the count stood like this, in its own clocks (a tenth of the processor's)
  uint32_t day, alarm, held;
  bool holds, stands;              // the day's count is being read; is being written
};

struct AmBlit {
  uint16_t con0, con1, first, last, a, b, c;
  uint32_t at[4];                  // A, B, C, D
  int16_t by[4];
  bool waits, zero;
  uint64_t done;
  uint16_t size;
};

struct AmCore : M68Core {
  uint64_t event, lineAt, frames;  // what comes next; when the next line begins
  uint32_t frame, line;
  uint16_t dma, inte, intr, adk;
  AmVoice voice[4];
  AmCia cia[2];
  AmBlit blit;
  uint32_t cop[2], copAt;
  uint16_t copDanger, copWait[2];
  bool copStands;
  // The drive.
  uint32_t diskAt;
  uint16_t diskLength, diskSync, shift, diskByte;
  int bits;
  bool diskGoes, diskWrites, diskWaits, equal;
  uint8_t select, head;            // the lines to it as they are
  bool motor, out, low;            // out: its disk was changed, nothing has stepped since
  uint8_t inside, changing;
  uint64_t changed, motorSince, diskEnds, turnAt, syncAt;
  uint32_t cell, window;
  double cellAt;
  uint32_t read_[4][2][3];         // the tracks that were read, of every disk
  uint64_t news, talked;
  // Hands: fire at the stick, the mouse's button, keys.
  uint8_t fire, down, keys[16];
  int keysMany;
  uint64_t keyAt;
  bool keyOut;                     // the last one has not been answered yet
  uint32_t asking, tuneFrom, tuneLast, gates;
  uint64_t heardAt;
  uint8_t ram[kAmRam];
};

struct AmLoaded { uint64_t file; std::vector<uint8_t> state; };
std::mutex amLoadedLock;
std::vector<AmLoaded> amLoadedLately;

// An AmigaDOS disk as its drive writes it: eleven pieces a track, each with two marks in front.
void amigaLaidOut(StTrack& t, const uint8_t* from, int track) {
  StCells c;
  uint32_t last = 0;
  auto cells = [&](uint32_t v) {  // 32 cells, the clock's put in
    for (int i = 31; i >= 0; --i) c.cell(v >> i & 1);
    last = v & 1;
  };
  auto half = [&](uint32_t v) {  // sixteen bits of data
    v &= 0x55555555;
    uint32_t clock = ~(v | v << 1) & 0xAAAAAAAA;
    // (A clock bit is set between two zeros: the bit before it and the one behind.)
    clock = 0;
    uint32_t before = last;
    for (int i = 30; i >= 0; i -= 2) {
      const uint32_t bit = v >> i & 1;
      if (!before && !bit) clock |= 2u << i;
      before = bit;
    }
    cells(v | clock);
  };
  auto both = [&](uint32_t v) { half(v >> 1), half(v); };
  for (uint32_t n = 0; n < 11; ++n) {
    half(0), c.mark(0x4489), c.mark(0x4489), last = 1;
    const uint32_t head = 0xFF000000u | uint32_t(track) << 16 | n << 8 | (11 - n);
    const uint8_t* p = from + n * 512;
    uint32_t sum = (head >> 1 & 0x55555555) ^ (head & 0x55555555), data = 0;
    both(head);
    for (int i = 0; i < 8; ++i) half(0);
    both(sum);
    auto l = [&](int i) { return uint32_t(p[i * 4]) << 24 | uint32_t(p[i * 4 + 1]) << 16 | uint32_t(p[i * 4 + 2]) << 8 | p[i * 4 + 3]; };
    for (int i = 0; i < 128; ++i) data ^= (l(i) >> 1 & 0x55555555) ^ (l(i) & 0x55555555);
    both(data);
    for (int i = 0; i < 128; ++i) half(l(i) >> 1);
    for (int i = 0; i < 128; ++i) half(l(i));
  }
  while (c.many < 101344) half(0);
  t.cells = std::move(c.out), t.many = c.many;
}
bool amigaDiskFrom(const std::vector<uint8_t>& f, StDisk& disk) {
  if (f.size() < 1024) return false;
  if (!std::memcmp(f.data(), "CAPS", 4)) return stPreserved(f, disk);
  if (f.size() < 11 * 512 * 160 || f.size() > 11 * 512 * 168 || f.size() % 512) return false;
  for (size_t t = 0; (t + 1) * 5632 <= f.size(); ++t) amigaLaidOut(disk.track[t & 1][t >> 1], &f[t * 5632], int(t));
  return disk.any = true;
}

class Amiga500 final : public M68000<Amiga500, AmCore> {
public:
  Amiga500(std::shared_ptr<const std::vector<uint8_t>> file, bool pal) : file_(std::move(file)), rom_(amigaRom()), pal_(pal) {
    if (rom_.size() != 0x40000 && rom_.size() != 0x80000) return;
    const std::vector<uint8_t>& f = *file_;
    if (f.size() > 16 && !std::memcmp(f.data(), "AMDISKS", 8)) {
      auto l = [&](size_t i) { return i + 4 <= f.size() ? size_t(f[i] | f[i + 1] << 8 | f[i + 2] << 16) | size_t(f[i + 3]) << 24 : size_t(0); };
      size_t at = 12;
      for (size_t i = 0, n = std::min<size_t>(l(8), 4); i < n; ++i) {
        const size_t size = l(at);
        at += 4;
        if (size > f.size() - at) break;
        StDisk d;
        if (amigaDiskFrom(std::vector<uint8_t>(f.begin() + long(at), f.begin() + long(at + size)), d)) disks_.push_back(std::move(d));
        at += size;
      }
    } else if (StDisk d; amigaDiskFrom(f, d)) {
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
    s.lineAt = kAmLine, s.keyAt = uint64_t(clock_ * 0.4), s.keys[0] = 0xFD, s.keys[1] = 0xFE, s.keysMany = 2;
    s.blit.done = s.diskEnds = s.turnAt = kAmNever;
    s.select = 0xFF, s.window = 12345, s.diskSync = 0x4489;
    for (AmCia& c : s.cia) c.port[0] = c.port[1] = 0xFF, c.latch[0] = c.latch[1] = c.count[0] = c.count[1] = 0xFFFF;
    for (AmVoice& v : s.voice) v.period = 0, v.tellAt = kAmNever;
    s.copStands = true;
    s.sr = 0x2700, cyc = 0, bad_ = 0;
    s.a[7] = uint32_t(read16(0)) << 16 | read16(2);
    jump(uint32_t(read16(4)) << 16 | read16(6));
    s.clock = 64;
    const uint64_t file = numberOf();
    {
      std::lock_guard<std::mutex> hold(amLoadedLock);
      for (const AmLoaded& l : amLoadedLately) if (l.file == file) loaded_ = l.state;
    }
    if (!loaded_.empty()) { back(loaded_); return; }
    boot();
    keep(loaded_);
    if (const char* to = std::getenv("AMREC")) {  // (For a study: a minute of what is heard after the start.)
      const double seconds = std::getenv("AMRECS") ? std::atof(std::getenv("AMRECS")) : 60;
      const std::vector<ChipWrite> before = standing();
      const uint64_t from = s.clock, until = from + uint64_t(seconds * clock_);
      whole(true), go(until), whole(false);
      const std::vector<uint8_t> song = vgm(before, writes_, from, until, kAmNever);
      if (std::FILE* f = std::fopen(to, "wb")) std::fwrite(song.data(), 1, song.size(), f), std::fclose(f);
      if (std::getenv("AMONLY")) std::exit(0);
      back(loaded_);
    }
    std::lock_guard<std::mutex> hold(amLoadedLock);
    if (amLoadedLately.size() >= 4) amLoadedLately.erase(amLoadedLately.begin());
    amLoadedLately.push_back({file, loaded_});
  }

  uint64_t clock() const override { return s.clock; }
  double clocksASecond() const override { return clock_; }
  double clocksAFrame() const override { return double(kAmLine * lines()); }
  void sit(int hands, int) override { hands_ = hands; }
  int hands() const override { return hands_; }
  void keep(std::vector<uint8_t>& state) const override {
    state.resize(sizeof s);
    std::memcpy(state.data(), static_cast<const void*>(&s), sizeof s);
  }
  void back(const std::vector<uint8_t>& state) override {
    if (state.size() == sizeof s) std::memcpy(static_cast<void*>(&s), state.data(), sizeof s);
    writes_.clear();
    for (Heard& h : heard_) h = Heard();
  }
  void run(uint64_t until, Watch* watch) override {
    see_ = watch;
    if (watch && watch->player) near(watch->player);
    go(until);
    see_ = nullptr;
  }
  void whole(bool on) override {
    if (!on) { sounds(s.clock), whole_ = false; return; }
    whole_ = true;
    pieces_.clear(), blocks_.clear(), known_.clear();
    for (int i = 0; i < 4; ++i) {
      heard_[i] = Heard();
      // (What sounds already goes on from where it is.)
      const AmVoice& v = s.voice[i];
      if (v.on && !v.byHand) begun(i, s.clock), took(i, 1);
      else if (v.on) begun(i, s.clock);
    }
  }
  void rest() override {
    s.pc = kRest, s.stopped = false;
    setSR(fS);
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
      for (uint32_t i = 0; i < 8; ++i) if (uint8_t* p = memory(s.a[7] + i)) *p = r[i];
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
  uint32_t placeOf(uint16_t place) const { return (window_ + uint16_t(place - uint16_t(window_))) & 0xFFFFFF; }
  void poke(uint16_t place, uint8_t v) override { if (uint8_t* p = memory(placeOf(place))) *p = v; }
  uint8_t peek(uint16_t place) const override { return cartridge(placeOf(place)); }
  int registers() const override { return 8; }
  std::vector<int> handed(uint32_t where, int in) const override;
  uint32_t twin(uint32_t function) const override { return function; }
  std::vector<uint64_t> twins(uint32_t, uint64_t) override { return {}; }
  uint8_t cartridge(uint32_t where) const override {
    const uint8_t* p = const_cast<Amiga500*>(this)->memory(where & 0xFFFFFF);
    return p ? *p : uint8_t(0xFF);
  }
  bool wideTables() const override { return true; }
  int loose() const override { return 2; }
  // (A sample is not heard to stop: its notes may lie a second apart in the middle of a slow tune.)
  double breath() const override { return 1.2; }
  bool lost() const override { return s.lost; }
  std::vector<ChipWrite>& writes() override { return writes_; }
  double pace() const override {
    // (One of the two chips' timers that goes on by itself and asks for attention.)
    for (int i = 1; i >= 0; --i)
      for (int t = 0; t < 2; ++t) {
        const AmCia& c = s.cia[i];
        if ((c.control[t] & 0x29) == 1 && (t == 0 || !(c.control[1] & 0x40)) && (c.mask >> t & 1) && c.latch[t] > 1000) return (c.latch[t] + 1.0) * 10;
      }
    return 0;
  }

  bool chip(const ChipWrite& w) const override { return (w.where >= 0x40 && w.where < 0x110) || w.where >= 0xE00; }
  uint32_t note(const ChipWrite& w, uint8_t* r) const override {
    if (w.where == 0xE00) r[0] = w.value;
    if ((w.where & 0xFF00) != 0xF00) return 0;
    return uint32_t((w.where & 0xFF) + 1) << 16 | uint32_t(r[0]) << 8 | w.value;
  }
  bool silent(const uint8_t*) const override { return false; }
  double height(uint32_t note, bool& fine) const override {
    fine = true;
    return double((note & 0xFFFF) >> 4) / 16;
  }
  void heard(const ChipWrite& w) override {
    if (w.where < 0x40 || w.where >= 0x50) return;
    AmVoice& v = s.voice[w.where >> 2 & 3];
    if ((w.where & 3) == 0) v.period = uint16_t((v.period & 0xFF) | w.value << 8);
    else if ((w.where & 3) == 1) v.period = uint16_t((v.period & 0xFF00) | w.value);
    else if ((w.where & 3) == 2) v.volume = w.value;
  }
  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    for (int i = 0; i < 4; ++i) {
      const AmVoice& v = s.voice[i];
      out.push_back({0, uint16_t(0x40 + i * 4), uint8_t(v.period >> 8)}), out.push_back({0, uint16_t(0x41 + i * 4), uint8_t(v.period)});
      out.push_back({0, uint16_t(0x42 + i * 4), v.volume});
    }
    out.push_back({0, 0x60, uint8_t(filter())});
    return out;
  }
  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const override;

  // --- For the processor ---
  uint32_t functionAt(uint32_t pc) const { return pc; }
  uint8_t stacked(int at) const { return cartridge(s.a[7] + uint32_t(at)); }
  void looked(uint32_t a, int n) {
    if (!memory(a)) return;
    wild += a < 0x100;
    if (a - window_ < 0x10000) for (int i = 0; i < n; ++i) see_->read(uint16_t(a + uint32_t(i)));
    if (see_->wide) for (int i = 0; i < n; ++i) see_->cartridge(a + uint32_t(i));
  }
  void wrote(uint32_t a, uint32_t v, int n) {
    if (memory(a)) {
      if (a - window_ >= 0x10000) return;
      see_->now = s.clock;
      for (int i = 0; i < n; ++i) see_->write(uint16_t(a + uint32_t(i)), uint8_t(v >> (8 * (n - 1 - i))));
    } else if ((a & 0xFFF000) == 0xDFF000 && (a & 0x1FE) >= 0xA0 && (a & 0x1FE) < 0xE0) {
      see_->now = s.clock;
      see_->sound();
    }
  }
  void reset() {
    for (AmCia& c : s.cia) c.way[0] = c.way[1] = 0, c.port[0] = c.port[1] = 0xFF, c.control[0] = c.control[1] = c.mask = c.flags = 0;
    s.dma = s.inte = s.intr = s.adk = 0;
    for (int i = 0; i < 4; ++i) hush(i);
    lines_();
  }
  void excepted(int vector, uint32_t at) {
    if (faults_ <= 0 || vector == 9 || s.pc >= 0xF80000) return;
    --faults_;
    std::fprintf(stderr, "FAULT %d, %06X at %.3f s\n", vector, at, double(s.clock) / clock_);
    trail("fault");
  }

  uint8_t* memory(uint32_t a) {
    if (a < 0x200000) return (over() && a < 0x80000) ? nullptr : &s.ram[a & (kAmHalf - 1)];
    return a >= 0xC00000 && a < 0xC80000 ? &s.ram[kAmHalf + (a & (kAmHalf - 1))] : nullptr;
  }
  uint8_t read8(uint32_t a) {
    if (const uint8_t* p = memory(a)) return *p;
    if (a >= 0xA00000 && a < 0xC00000) return ciaBus(a, false, 0);
    const uint16_t v = read16(a & 0xFFFFFE);
    return a & 1 ? uint8_t(v) : uint8_t(v >> 8);
  }
  uint16_t read16(uint32_t a) {
    if (const uint8_t* p = memory(a)) return uint16_t(p[0] << 8 | p[1]);
    if (a >= 0xF80000 || a < 0x80000) {
      const uint8_t* p = &rom_[a & (rom_.size() - 1) & 0x7FFFFE];
      return uint16_t(p[0] << 8 | p[1]);
    }
    if (a >= 0xA00000 && a < 0xC00000) return uint16_t(ciaBus(a, false, 0) << 8 | ciaBus(a + 1, false, 0));
    if (a >= 0xC80000 && a < 0xE00000 && (a < 0xDC0000 || a >= 0xDF0000)) return in(a & 0x1FE);
    return a >= 0xF00000 ? 0 : 0xFFFF;
  }
  void write8(uint32_t a, uint8_t v) {
    if (poked_ != ~0u) tellPoke(a, v, "program");
    if (uint8_t* p = memory(a)) *p = v;
    else if (a < 0x80000) s.ram[a] = v;
    else if (a >= 0xA00000 && a < 0xC00000) ciaBus(a, true, v);
    else if (a >= 0xC80000 && a < 0xE00000 && (a < 0xDC0000 || a >= 0xDF0000)) out(a & 0x1FE, uint16_t(v << 8 | v), true);
  }
  void write16(uint32_t a, uint16_t v) {
    if (poked_ != ~0u) tellPoke(a, v, "program");
    if (uint8_t* p = memory(a)) { p[0] = uint8_t(v >> 8), p[1] = uint8_t(v); return; }
    if (a < 0x80000) { s.ram[a] = uint8_t(v >> 8), s.ram[a + 1] = uint8_t(v); return; }
    if (a >= 0xA00000 && a < 0xC00000) ciaBus(a, true, uint8_t(v >> 8)), ciaBus(a + 1, true, uint8_t(v));
    else if (a >= 0xC80000 && a < 0xE00000 && (a < 0xDC0000 || a >= 0xDF0000)) out(a & 0x1FE, v, true);
  }

private:
  std::shared_ptr<const std::vector<uint8_t>> file_;
  const std::vector<uint8_t> rom_;
  bool pal_;
  double clock_ = pal_ ? 7093790.0 : 7159090.0;
  uint64_t turn_ = uint64_t(clock_ / 5);
  uint32_t lines() const { return pal_ ? 313 : 263; }
  uint32_t window_ = 0;
  std::vector<StDisk> disks_;
  std::vector<uint8_t> loaded_;
  std::vector<ChipWrite> writes_;
  bool good_ = false, still_ = false, loading_ = false, whole_ = false, sang_ = false;
  int hands_ = 0;
  // What is heard, piece by piece (whole_).
  struct Heard { std::vector<uint8_t> bytes, last; uint64_t from = 0, lastFrom = 0; bool open = false, follows = false; };
  Heard heard_[4];
  std::vector<uint32_t> pieces_;                    // of each piece that was begun: which block it is
  std::vector<std::vector<uint8_t>> blocks_;
  std::unordered_map<uint64_t, uint32_t> known_;

  uint64_t numberOf() const {
    uint64_t h = 0xCBF29CE484222325ull ^ file_->size() ^ (pal_ ? 1 : 0);
    for (const uint8_t b : *file_) h = (h ^ b) * 0x100000001B3ull;
    return h;
  }
  uint64_t now() const { return s.clock + cyc; }
  bool over() const { return (s.cia[0].port[0] | ~s.cia[0].way[0]) & 1; }
  bool filter() const { return !((s.cia[0].port[0] | ~s.cia[0].way[0]) & 2); }
  uint16_t chipWord(uint32_t a) const { return uint16_t(s.ram[a & (kAmHalf - 2)] << 8 | s.ram[(a & (kAmHalf - 2)) + 1]); }
  void chipWord(uint32_t a, uint16_t v) {
    if (poked_ != ~0u) tellPoke(a & (kAmHalf - 2), v, "blitter or disk");
    s.ram[a & (kAmHalf - 2)] = uint8_t(v >> 8), s.ram[(a & (kAmHalf - 2)) + 1] = uint8_t(v);
  }
  void soon(uint64_t t) { s.event = std::min(s.event, t); }

  // --- Interrupts ---
  void raise(int bit) { s.intr = uint16_t(s.intr | 1 << bit); }
  int level() const {
    if (!(s.inte & 0x4000)) return 0;
    const int w = s.inte & s.intr & 0x3FFF;
    return !w ? 0 : w & 0x2000 ? 6 : w & 0x1800 ? 5 : w & 0x780 ? 4 : w & 0x70 ? 3 : w & 8 ? 2 : 1;
  }
  void lines_() {
    if (s.cia[0].flags & s.cia[0].mask) raise(3);
    if (s.cia[1].flags & s.cia[1].mask) raise(13);
  }

  // --- What the chips are asked ---
  uint16_t in(uint32_t r) {
    switch (r) {
      case 0x002: return uint16_t((s.dma & 0x07FF) | (s.blit.zero ? 0x2000 : 0) | (busy() ? 0x4000 : 0));
      case 0x004: case 0x006: {
        const uint64_t t = now();
        uint32_t line = s.line, x = 0;
        const uint64_t began = s.lineAt - kAmLine;
        if (t >= s.lineAt) line = (line + 1) % lines(), x = uint32_t(t - s.lineAt) / 2 % 227;
        else x = uint32_t(t - began) / 2;
        return r == 4 ? uint16_t(0x8000 | (pal_ ? 0 : 0x1000) | (line >> 8)) : uint16_t(line << 8 | x);
      }
      case 0x008: return 0;
      case 0x00A: case 0x00C: return 0;
      case 0x00E: return 0;
      case 0x010: return s.adk;
      case 0x012: case 0x014: return 0;
      case 0x016: return 0xFF00;
      case 0x018: return 0x3800;
      case 0x01A: {
        disk();
        const uint16_t v = uint16_t(s.diskByte | (s.diskGoes && (s.dma & 0x210) == 0x210 ? 0x4000 : 0) | (s.diskLength & 0x4000 ? 0x2000 : 0) | (now() - s.syncAt < 30 ? 0x1000 : 0));
        s.diskByte &= 0x7FFF;
        return v;
      }
      case 0x01C: return s.inte;
      case 0x01E: sounds(now()); return s.intr;
      case 0x07C: return 0xFFFF;
      case 0x088: case 0x08A: out(r, 0, true); return 0xFFFF;
      default: return 0xFFFF;
    }
  }
  static void bits(uint16_t& to, uint16_t v) { to = v & 0x8000 ? uint16_t(to | (v & 0x7FFF)) : uint16_t(to & ~v); }
  void out(uint32_t r, uint16_t v, bool cpu) {
    if (!shown_.empty()) shown_[r >> 1] = v;
    if (r >= 0xA0 && r < 0xE0) return voice(int(r - 0xA0) >> 4, r & 15, v);
    auto high = [&](uint32_t& p) { p = (p & 0xFFFF) | uint32_t(v) << 16; };
    auto low = [&](uint32_t& p) { p = (p & 0xFFFF0000) | (v & 0xFFFE); };
    if (r >= 0x40 && r < 0x76) blitted();
    switch (r) {
      case 0x020: high(s.diskAt); break;
      case 0x022: low(s.diskAt); break;
      case 0x024: diskGo(v); break;
      case 0x02E: s.copDanger = v; break;
      case 0x030: raise(0); break;
      case 0x040: s.blit.con0 = v; break;
      case 0x042: s.blit.con1 = v; break;
      case 0x044: s.blit.first = v; break;
      case 0x046: s.blit.last = v; break;
      case 0x048: high(s.blit.at[2]); break;
      case 0x04A: low(s.blit.at[2]); break;
      case 0x04C: high(s.blit.at[1]); break;
      case 0x04E: low(s.blit.at[1]); break;
      case 0x050: high(s.blit.at[0]); break;
      case 0x052: low(s.blit.at[0]); break;
      case 0x054: high(s.blit.at[3]); break;
      case 0x056: low(s.blit.at[3]); break;
      case 0x058: s.blit.size = v, s.blit.waits = true, s.blit.zero = true, s.blit.done = kAmNever, blitGo(); break;
      case 0x060: s.blit.by[2] = int16_t(v & 0xFFFE); break;
      case 0x062: s.blit.by[1] = int16_t(v & 0xFFFE); break;
      case 0x064: s.blit.by[0] = int16_t(v & 0xFFFE); break;
      case 0x066: s.blit.by[3] = int16_t(v & 0xFFFE); break;
      case 0x070: s.blit.c = v; break;
      case 0x072: s.blit.b = v; break;
      case 0x074: s.blit.a = v; break;
      case 0x07E: s.diskSync = v; break;
      case 0x080: high(s.cop[0]); break;
      case 0x082: low(s.cop[0]); break;
      case 0x084: high(s.cop[1]); break;
      case 0x086: low(s.cop[1]); break;
      case 0x088: s.copAt = s.cop[0], s.copStands = false, s.copWait[0] = 0; break;
      case 0x08A: s.copAt = s.cop[1], s.copStands = false, s.copWait[0] = 0; break;
      case 0x096: {
        sounds(now());
        bits(s.dma, v), s.dma &= 0x07FF;
        for (int i = 0; i < 4; ++i) wanted(i, (s.dma & 0x200) && (s.dma >> i & 1));
        blitGo();
        break;
      }
      case 0x09A: bits(s.inte, v); s.event = 0; break;
      case 0x09C:
        sounds(now());
        bits(s.intr, v), lines_();
        break;
      case 0x09E: bits(s.adk, v); break;
      default: break;
    }
    (void)cpu;
  }

  // --- Sound: four voices, each reads a piece of memory round and round ---
  uint64_t word(const AmVoice& v) const { return 4 * uint64_t(std::max<uint32_t>(v.period ? v.period : 65536, 100)); }
  void tell(uint16_t where, uint8_t v) { writes_.push_back({s.clock, where, v}); }
  void voice(int i, uint32_t r, uint16_t x) {
    AmVoice& v = s.voice[i];
    sounds(now(), i);
    switch (r) {
      case 0: v.place = (v.place & 0xFFFF) | uint32_t(x) << 16; break;
      case 2: v.place = (v.place & 0xFFFF0000) | (x & 0xFFFE); break;
      case 4: v.length = x; break;
      case 6:
        if (v.period != x) v.period = x, tell(uint16_t(0x40 + i * 4), uint8_t(x >> 8)), tell(uint16_t(0x41 + i * 4), uint8_t(x));
        break;
      case 8: {
        const uint8_t loud = uint8_t(x & 0x40 ? 64 : x & 0x3F);
        if (v.volume != loud) v.volume = loud, tell(uint16_t(0x42 + i * 4), loud);
        break;
      }
      case 10:
        v.data = x;
        if (v.wanted) break;
        v.fresh = true;
        if (!v.on) {
          v.on = v.byHand = true, v.ends = now(), v.tellAt = now() + 9000;
          begun(i, now());
          sounds(now(), i);
        }
        break;
      default: break;
    }
    if (v.on) plan(i);
  }
  void wanted(int i, bool on) {
    AmVoice& v = s.voice[i];
    if (v.wanted == on) return;
    v.wanted = on;
    if (!on) return;  // (it ends with the present word)
    if (v.on && !v.byHand) return;
    const uint64_t t = now();
    v.on = true, v.byHand = false, v.fresh = false;
    v.at = v.place, v.left = v.length ? v.length : 65536;
    v.ends = t + 200 + word(v), v.tellAt = t + 9000, v.told = 0;
    raise(7 + i);
    begun(i, t + 200), took(i, 1);
    plan(i);
  }
  void hush(int i) {
    AmVoice& v = s.voice[i];
    if (v.on && whole_) closed(i), tell(uint16_t(0x103 + i * 4), 0);
    v.on = v.byHand = v.wanted = v.fresh = false;
  }
  void plan(int i) {
    const AmVoice& v = s.voice[i];
    if (!v.on) return;
    if (v.tellAt != kAmNever) soon(v.tellAt);
    if (s.inte >> (7 + i) & 1) soon(v.ends + (v.byHand ? 0 : uint64_t(v.left - 1) * word(v)));
  }
  void sounds(uint64_t t) { for (int i = 0; i < 4; ++i) if (s.voice[i].on && s.voice[i].ends <= t) sounds(t, i); }
  void sounds(uint64_t t, int i) {
    AmVoice& v = s.voice[i];
    while (v.on && v.ends <= t) {
      if (v.byHand) {
        if (!v.fresh) {
          v.on = false;
          if (whole_) closed(i), writes_.push_back({v.ends, uint16_t(0x103 + i * 4), 0});
          return;
        }
        v.fresh = false;
        raise(7 + i);
        if (whole_) {
          Heard& h = heard_[i];
          if (h.bytes.size() >= 2048) closed(i), begun(i, v.ends);
          h.bytes.push_back(uint8_t(v.data >> 8)), h.bytes.push_back(uint8_t(v.data));
        }
        v.ends += word(v);
        continue;
      }
      if (!v.wanted) {
        v.on = false;
        if (whole_) closed(i), writes_.push_back({v.ends, uint16_t(0x103 + i * 4), 0});
        return;
      }
      if (v.left > 1) {
        const uint64_t w = word(v);
        const uint32_t n = uint32_t(std::min<uint64_t>(v.left - 1, (t - v.ends) / w + 1));
        v.at += 2, v.left -= n, took(i, n), v.at += 2 * (n - 1);
        v.ends += w * n;
        continue;
      }
      if (whole_) closed(i);
      v.at = v.place, v.left = v.length ? v.length : 65536;
      begun(i, v.ends, true), took(i, 1);
      raise(7 + i);
      v.ends += word(v);
    }
  }
  // What was read is kept, each piece once. A piece that is read again and again is told of once, for as long as it stays the same.
  void begun(int i, uint64_t from, bool follows = false) {
    if (!whole_) return;
    Heard& h = heard_[i];
    h.bytes.clear(), h.from = from, h.open = true, h.follows = follows && !h.last.empty();
  }
  void took(int i, uint32_t words) {
    if (!whole_ || !heard_[i].open) return;
    const uint32_t at = s.voice[i].at;
    for (uint32_t k = 0; k < words; ++k) {
      const uint16_t w = chipWord(at + 2 * k);
      heard_[i].bytes.push_back(uint8_t(w >> 8)), heard_[i].bytes.push_back(uint8_t(w));
    }
  }
  uint32_t block(const std::vector<uint8_t>& b) {
    uint64_t h = 0xCBF29CE484222325ull ^ b.size();
    for (const uint8_t x : b) h = (h ^ x) * 0x100000001B3ull;
    const auto [it, first] = known_.emplace(h, uint32_t(blocks_.size()));
    if (first) blocks_.push_back(b);
    return it->second;
  }
  void closed(int i) {
    Heard& h = heard_[i];
    if (!h.open) return;
    h.open = false;
    if (h.bytes.empty() || (h.follows && h.bytes == h.last)) return;
    const uint32_t n = uint32_t(pieces_.size());
    pieces_.push_back(block(h.bytes));
    for (int k = 0; k < 3; ++k) writes_.push_back({h.from, uint16_t(0x100 + i * 4 + k), uint8_t(n >> (16 - 8 * k))});
    h.last = h.bytes;
  }

  // For the search: a note is told when a voice begins, or goes on at another height, or gets loud again.
  uint16_t pitch(const AmVoice& v) const {
    const uint32_t p = std::max<uint32_t>(v.period ? v.period : 65536, 100);
    const uint32_t high = uint32_t(std::clamp(192 * std::log2(65536.0 / p), 0.0, 4095.0) + 0.5);
    const uint32_t what = (v.place >> 1 ^ v.length) * 2654435761u >> 28;
    return uint16_t(high << 4 | what);
  }
  void telling(int i) {
    AmVoice& v = s.voice[i];
    v.tellAt = kAmNever;
    if (!v.on) return;
    if (!v.volume) { v.told = 0; return; }
    v.told = pitch(v), v.same = 0, v.quiet = 0;
    if (!s.tuneLast || s.frame > s.tuneLast + 100) s.tuneFrom = s.frame;
    s.tuneLast = s.frame;
    tell(0xE00, uint8_t(v.told >> 8)), tell(uint16_t(0xF00 | i), uint8_t(v.told));
    ++s.gates, s.heardAt = s.clock;
  }
  void listening() {  // with every picture
    for (int i = 0; i < 4; ++i) {
      AmVoice& v = s.voice[i];
      if (!v.on || v.tellAt != kAmNever) continue;
      if (!v.volume) { if (v.quiet < 200) ++v.quiet; continue; }
      const uint16_t p = pitch(v);
      if (v.quiet >= 2 || !v.told) { telling(i); continue; }
      v.quiet = 0;
      v.same = std::abs((p >> 4) - (v.seen >> 4)) <= 1 ? uint8_t(std::min(200, v.same + 1)) : uint8_t(0);
      v.seen = p;
      if (v.same == 2 && std::abs((p >> 4) - (v.told >> 4)) >= 10) telling(i);
    }
  }

  // --- The two chips with the timers and the lines outside (8520) ---
  uint8_t ciaBus(uint32_t a, bool writes, uint8_t v) {
    uint8_t got = 0xFF;
    const int r = a >> 8 & 15;
    if ((a & 1) && !(a & 0x1000)) got = writes ? (ciaWrite(0, r, v), uint8_t(0)) : ciaRead(0, r);
    if (!(a & 1) && !(a & 0x2000)) got = writes ? (ciaWrite(1, r, v), uint8_t(0)) : ciaRead(1, r);
    return got;
  }
  uint64_t tenth() const { return now() / 10; }
  bool counts(const AmCia& c, int t) const { return (c.control[t] & 0x21) == 1 && (t == 0 || !(c.control[1] & 0x40)); }
  void turnedOver(AmCia& c, int t, uint64_t times) {
    c.flags = uint8_t(c.flags | 1 << t);
    if (t == 0 && (c.control[1] & 0x61) == 0x41 && times) {
      // (The second one counts how often the first one was through.)
      if (times > c.count[1]) {
        const uint64_t more = times - c.count[1] - 1, whole = uint64_t(c.latch[1]) + 1;
        c.flags |= 2;
        if (c.control[1] & 8) c.control[1] &= 0xFE, c.count[1] = c.latch[1];
        else c.count[1] = uint16_t(c.latch[1] - more % whole);
      } else {
        c.count[1] = uint16_t(c.count[1] - times);
      }
    }
  }
  void ciaRun(int i, uint64_t e) {
    AmCia& c = s.cia[i];
    for (int t = 0; t < 2; ++t) {
      if (!counts(c, t) || e <= c.base[t]) continue;
      const uint64_t gone = e - c.base[t];
      if (gone <= c.count[t]) continue;
      const uint64_t whole = uint64_t(c.latch[t]) + 1, more = gone - c.count[t] - 1;
      if (c.control[t] & 8) c.control[t] &= 0xFE, c.count[t] = c.latch[t], turnedOver(c, t, 1);
      else c.base[t] += uint64_t(c.count[t]) + 1 + more / whole * whole, c.count[t] = c.latch[t], turnedOver(c, t, 1 + more / whole);
    }
    lines_();
  }
  void ciaPlan(int i) {
    const AmCia& c = s.cia[i];
    for (int t = 0; t < 2; ++t)
      if (counts(c, t) && ((c.mask >> t & 1) || (t == 0 && (c.control[1] & 0x61) == 0x41))) soon((c.base[t] + c.count[t] + 1) * 10);
  }
  uint16_t left(const AmCia& c, int t, uint64_t e) const { return counts(c, t) && e > c.base[t] ? uint16_t(c.count[t] - std::min<uint64_t>(c.count[t], e - c.base[t])) : c.count[t]; }
  uint8_t ciaRead(int i, int r) {
    AmCia& c = s.cia[i];
    const uint64_t e = tenth();
    ciaRun(i, e);
    switch (r) {
      case 0: return uint8_t((c.port[0] & c.way[0]) | (outside(i) & ~c.way[0]));
      case 1: return uint8_t((c.port[1] & c.way[1]) | ~c.way[1]);
      case 2: return c.way[0];
      case 3: return c.way[1];
      case 4: return uint8_t(left(c, 0, e));
      case 5: return uint8_t(left(c, 0, e) >> 8);
      case 6: return uint8_t(left(c, 1, e));
      case 7: return uint8_t(left(c, 1, e) >> 8);
      case 8: { const uint32_t d = c.holds ? c.held : c.day; c.holds = false; return uint8_t(d); }
      case 9: return uint8_t((c.holds ? c.held : c.day) >> 8);
      case 10: c.holds = true, c.held = c.day; return uint8_t(c.day >> 16);
      case 12: return c.serial;
      case 13: {
        const uint8_t v = uint8_t(c.flags | (c.flags & c.mask ? 0x80 : 0));
        c.flags = 0;
        return v;
      }
      case 14: return c.control[0];
      case 15: return c.control[1];
      default: return 0xFF;
    }
  }
  uint8_t outside(int i) {
    if (i) return 0xFF;
    // Fire at the stick, the mouse's button; the drive: ready, at the first track, may not be written to, its disk was changed.
    uint8_t v = uint8_t(0xFF & ~(s.fire & 2 ? 0x80 : 0) & ~(s.fire & 1 ? 0x40 : 0));
    if (!(s.select & 8)) {
      if (s.motor && now() - s.motorSince > uint64_t(clock_ * 0.4)) v &= 0xDF;
      if (!s.head) v &= 0xEF;
      v &= 0xF7;
      if (s.out || s.changing) v &= 0xFB;
    }
    return v;
  }
  void ciaWrite(int i, int r, uint8_t v) {
    AmCia& c = s.cia[i];
    const uint64_t e = tenth();
    ciaRun(i, e);
    switch (r) {
      case 0: case 2: {
        const bool was = filter();
        (r ? c.way : c.port)[0] = v;
        if (!i && filter() != was) tell(0x60, filter());
        break;
      }
      case 1: case 3:
        (r == 3 ? c.way : c.port)[1] = v;
        if (i) drive(uint8_t(c.port[1] | ~c.way[1]));
        break;
      case 4: case 6: c.latch[r >> 1 & 1] = uint16_t((c.latch[r >> 1 & 1] & 0xFF00) | v); break;
      case 5: case 7: {
        const int t = r == 7;
        c.latch[t] = uint16_t((c.latch[t] & 0xFF) | v << 8);
        if (!(c.control[t] & 1)) {
          c.count[t] = c.latch[t], c.base[t] = e;
          if (c.control[t] & 8) c.control[t] |= 1;
        }
        break;
      }
      case 8: case 9: case 10: {
        const int by = (r - 8) * 8;
        uint32_t& d = c.control[1] & 0x80 ? c.alarm : c.day;
        d = (d & ~(0xFFu << by)) | uint32_t(v) << by;
        if (!(c.control[1] & 0x80)) c.stands = r != 8;
        break;
      }
      case 12: c.serial = v; if (c.control[0] & 0x40) c.flags |= 8; break;
      case 13:
        c.mask = v & 0x80 ? uint8_t(c.mask | (v & 31)) : uint8_t(c.mask & ~v);
        lines_();
        break;
      case 14: case 15: {
        const int t = r == 15;
        const uint8_t was = c.control[t];
        c.count[t] = left(c, t, e), c.base[t] = e;
        if (v & 16) c.count[t] = c.latch[t];
        c.control[t] = v & 0xEF;
        // (The keyboard waits until its line was held down for a moment: then the next one comes.)
        if (!i && !t && (was & 0x40) && !(v & 0x40) && s.keyOut) s.keyOut = false, s.keyAt = now() + 7000, soon(s.keyAt);
        break;
      }
      default: break;
    }
    ciaPlan(i);
    s.event = std::min(s.event, now() + 1);
  }

  // --- Hands ---
  void key(uint8_t code) {
    auto say = [&](uint8_t v) { if (s.keysMany < 16) s.keys[s.keysMany++] = v; };
    if (s.down) say(uint8_t(s.down | 0x80));
    s.down = code;
    if (code) say(code);
    if (s.keyAt == kAmNever && !s.keyOut) s.keyAt = s.clock + 7000;
    soon(s.keyAt);
  }
  void nextKey() {
    s.keyAt = kAmNever, s.keyOut = false;
    if (!s.keysMany) return;
    const uint8_t v = s.keys[0];
    std::memmove(s.keys, s.keys + 1, size_t(--s.keysMany));
    s.cia[0].serial = uint8_t(~(v << 1 | v >> 7)), s.cia[0].flags |= 8, lines_();
    s.keyOut = true, s.keyAt = s.clock + uint64_t(clock_ * 0.143);
  }
  void press() {
    const bool asked = s.asking != 0;
    if (!asked && (loading_ || s.frame < 400 || hands_ == kNobody)) return;
    const uint32_t since = asked ? s.frame - s.asking : s.frame - 400, each = asked ? 40 : 150, turn = since / each, at = since % each;
    if (at == 8) s.fire = 0, key(0);
    if (at) return;
    if (!asked && s.tuneLast && s.frame < s.tuneLast + 100 && s.frame < s.tuneFrom + 1000) return;
    uint32_t l = turn % 10;
    if (!asked && hands_) {
      uint32_t h = turn * 2654435761u ^ uint32_t(hands_) * 40503u;
      h ^= h >> 13, h *= 0x5BD1E995u, h ^= h >> 15, l = h % 10;
    }
    static const uint8_t kOthers[10] = {0, 0x05, 0x54, 0, 0x02, 0x20, 0, 0x15, 0x03, 0x51};
    if (asked && turn / 10 % 2 && kOthers[l]) { key(kOthers[l]); return; }
    switch (l) {
      case 0: case 3: case 6: s.fire = 2; break;
      case 1: case 7: key(0x40); break;  // space
      case 2: key(0x50); break;          // F1
      case 4: s.fire = 1; break;
      case 5: key(0x44); break;          // return
      case 8: key(turn / 10 % 2 ? 0x37 : 0x01); break;  // 1; M ("music or sound effects?")
      default: key(0x45); break;         // escape
    }
  }

  // --- The drive ---
  void drive(uint8_t v) {
    disk();
    const uint8_t was = s.select;
    s.select = v;
    if (!(v & 8) && (was & 8)) {
      const bool on = !(v & 0x80);
      if (on && !s.motor) s.motorSince = now(), s.turnAt = (now() / turn_ + 1) * turn_, soon(s.turnAt), under();
      if (!on) s.turnAt = kAmNever;
      s.motor = on;
    }
    if (!(v & 8) && (v & 1) && !(was & 1)) {
      s.talked = now();
      if (s.changing != 0 && double(now() - s.changed) < 0.5 * clock_) return;
      s.out = false;
      if (v & 2) { if (s.head) --s.head; }
      else if (s.head < 83) ++s.head;
      under();
    }
    if ((v ^ was) & 4) under();
  }
  void change(int to) { s.changing = uint8_t(to + 1), s.changed = s.clock, s.out = true; }
  const StTrack& below() const {
    static const StTrack none;
    return s.changing ? none : disks_[s.inside].track[s.select & 4 ? 0 : 1][s.head];
  }
  // The head comes over another track: the disk's angle stays.
  void under() {
    const StTrack& t = below();
    const uint32_t many = t.many ? t.many : 101000;
    const uint64_t n = now();
    s.cell = uint32_t(double(n % turn_) / double(turn_) * many) % many, s.cellAt = double(n);
  }
  void diskGo(uint16_t v) {
    disk();
    const uint16_t was = s.diskLength;
    s.diskLength = v;
    s.talked = now();
    if (!(v & 0x8000)) { s.diskGoes = false, s.diskEnds = kAmNever; return; }
    if (!(was & 0x8000)) return;
    s.diskGoes = true, s.diskWaits = (s.adk & 0x400) != 0, s.diskWrites = (v & 0x4000) != 0;
    // (None at all: over at once. The marks are told of all the same; protected disks wait for them like this.)
    if (!(v & 0x3FFF)) { s.diskGoes = false, raise(1); return; }
    if (!s.diskWaits) s.bits = 0;
    // (Nothing is written; it takes as long.)
    if (s.diskWrites) s.diskEnds = now() + uint64_t(v & 0x3FFF) * uint64_t(clock_ * 32e-6), soon(s.diskEnds);
    if (std::getenv("AMSAY") && std::atoi(std::getenv("AMSAY")) > 1)
      std::fprintf(stderr, "%9.3f pc %06X disk track %d.%d to %06X %u words%s sync %04X%s\n", double(s.clock) / clock_, s.pc, s.head, s.select & 4 ? 0 : 1, s.diskAt, v & 0x3FFF, s.diskWrites ? " WRITTEN" : "", s.diskSync, s.diskWaits ? "" : " at once");
  }
  void disk() {
    if (!s.motor || (s.select & 8)) return;
    const StTrack& t = below();
    const uint32_t many = t.many ? t.many : 101000;
    const double each = double(turn_) / many, until = double(now());
    const bool dma = s.diskGoes && !s.diskWrites && (s.dma & 0x210) == 0x210;
    auto noise = [&] { return (s.window = s.window * 1103515245 + 12345) >> 30 & 1; };
    while (s.cellAt <= until) {
      bool v = t.many ? t.at(s.cell) : noise();
      if (!t.loose.empty()) for (const auto& [f, to] : t.loose) if ((s.cell >= f && s.cell < to) || s.cell + many < to) v = noise();
      double by = 1;
      if (!t.paces.empty()) for (const StTrack::Pace& p : t.paces) if ((s.cell >= p.from && s.cell < p.to) || s.cell + many < p.to) by = p.by;
      if (++s.cell >= many) s.cell = 0;
      s.cellAt += each * by;
      s.shift = uint16_t(s.shift << 1 | (v ? 1 : 0)), ++s.bits;
      if (s.shift == s.diskSync) {
        raise(12), s.syncAt = uint64_t(s.cellAt);
        if (s.adk & 0x400) {
          if (s.diskWaits && dma) { s.diskWaits = false, s.bits = 0; s.diskByte = uint16_t(0x8000 | (s.shift & 0xFF)); continue; }
          if (s.bits != 16) s.bits = s.bits < 16 ? 0 : s.bits;
          if (!s.bits) { s.diskByte = uint16_t(0x8000 | (s.shift & 0xFF)); continue; }
        }
      }
      if (s.bits == 8 || s.bits >= 16) s.diskByte = uint16_t(0x8000 | (s.shift & 0xFF));
      if (s.bits < 16) continue;
      s.bits = 0;
      if (!dma || s.diskWaits || !s.diskGoes) continue;
      chipWord(s.diskAt, s.shift), s.diskAt += 2;
      fresh();
      s.diskLength = uint16_t((s.diskLength & 0xC000) | ((s.diskLength - 1) & 0x3FFF));
      if (!(s.diskLength & 0x3FFF)) s.diskGoes = false, raise(1), s.talked = now();
    }
  }
  void fresh() {
    uint32_t& seen = s.read_[s.inside & 3][s.select & 4 ? 0 : 1][s.head >> 5 & 3 ? std::min(2, s.head >> 5) : 0];
    if (!(seen >> (s.head & 31) & 1)) seen |= 1u << (s.head & 31), s.news = now();
  }

  // --- The copper: a small program that goes with the picture's beam ---
  void copper() {
    if ((s.dma & 0x280) != 0x280 || s.copStands) return;
    int x = 0;
    for (int guard = 0; guard < 120 && x < 224; ++guard) {
      if (s.copWait[0]) {
        const uint32_t vm = (s.copWait[1] >> 8 & 0x7F) | 0x80, hm = s.copWait[1] & 0xFE, v = s.line & 0xFF, wantV = s.copWait[0] >> 8, wantH = s.copWait[0] & 0xFE;
        if (s.copWait[0] == 0xFFFF && s.copWait[1] == 0xFFFE) return;
        if (!(s.copWait[1] & 0x8000) && busy()) return;
        if ((v & vm) < (wantV & vm)) return;
        if ((v & vm) == (wantV & vm)) {
          while (x < 227 && (uint32_t(x) & hm) < (wantH & hm)) x += 2;
          if (x >= 227) return;
        }
        s.copWait[0] = 0;
      }
      const uint16_t one = chipWord(s.copAt), two = chipWord(s.copAt + 2);
      s.copAt += 4;
      if (!(one & 1)) {
        const uint32_t r = one & 0x1FE;
        if (r < (s.copDanger & 2 ? 0x40u : 0x80u)) { s.copStands = true; return; }
        out(r, two, false), x += 4;
      } else if (!(two & 1)) {
        s.copWait[0] = one, s.copWait[1] = two, x += 6;
      } else {
        const uint32_t vm = (two >> 8 & 0x7F) | 0x80, hm = two & 0xFE, v = s.line & 0xFF;
        const uint32_t is = (v & vm) << 8 | (uint32_t(x) & hm), want = ((one >> 8) & vm) << 8 | (one & hm);
        if (is >= want) s.copAt += 4;
        x += 6;
      }
    }
  }

  // --- The blitter: copies and mixes pieces of the picture; Kickstart takes the disk's bits apart with it ---
  bool busy() const { return s.blit.waits || (s.blit.done != kAmNever && now() < s.blit.done); }
  void blitted() {}
  void blitGo() {
    if (!s.blit.waits || (s.dma & 0x240) != 0x240) return;
    AmBlit& b = s.blit;
    b.waits = false;
    const int h = b.size >> 6 ? b.size >> 6 : 1024, w = b.size & 63 ? b.size & 63 : 64;
    static const uint8_t each[16] = {2, 2, 2, 3, 3, 3, 3, 4, 2, 2, 2, 3, 3, 3, 3, 4};
    const uint64_t took = b.con1 & 1 ? uint64_t(h) * 8 : uint64_t(h) * uint64_t(w) * each[b.con0 >> 8 & 15] * 2;
    b.zero = true;
    if (b.con1 & 1) line(h);
    else area(h, w);
    b.done = now() + took + 8, soon(b.done);
  }
  static uint16_t mixed(uint8_t how, uint16_t a, uint16_t b, uint16_t c) {
    uint16_t d = 0;
    if (how & 0x80) d |= a & b & c;
    if (how & 0x40) d |= uint16_t(a & b & ~c);
    if (how & 0x20) d |= uint16_t(a & ~b & c);
    if (how & 0x10) d |= uint16_t(a & ~b & ~c);
    if (how & 0x08) d |= uint16_t(~a & b & c);
    if (how & 0x04) d |= uint16_t(~a & b & ~c);
    if (how & 0x02) d |= uint16_t(~a & ~b & c);
    if (how & 0x01) d |= uint16_t(~a & ~b & ~c);
    return d;
  }
  void area(int h, int w) {
    AmBlit& b = s.blit;
    const int ash = b.con0 >> 12, bsh = b.con1 >> 12;
    const bool down = b.con1 & 2, fills = b.con1 & 0x18;
    const uint32_t step = down ? uint32_t(-2) : 2u;
    const bool ua = b.con0 & 0x800, ub = b.con0 & 0x400, uc = b.con0 & 0x200, ud = b.con0 & 0x100;
    uint16_t lastA = 0, lastB = 0, heldB = 0;
    auto shifted = [&](uint16_t v, uint16_t& last, int by) {
      const uint16_t r = down ? uint16_t((uint32_t(v) << 16 | last) >> (16 - by)) : uint16_t((uint32_t(last) << 16 | v) >> by);
      last = v;
      return r;
    };
    if (!ub) { uint16_t none = b.b; heldB = down ? uint16_t((uint32_t(b.b) << 16 | none) >> (16 - bsh)) : uint16_t((uint32_t(none) << 16 | b.b) >> bsh); }
    for (int y = 0; y < h; ++y) {
      bool carry = b.con1 & 4;
      for (int x = 0; x < w; ++x) {
        uint16_t a = b.a;
        if (ua) a = b.a = chipWord(b.at[0]), b.at[0] += step;
        if (!x) a &= b.first;
        if (x == w - 1) a &= b.last;
        a = shifted(a, lastA, ash);
        uint16_t bb = heldB;
        if (ub) b.b = chipWord(b.at[1]), b.at[1] += step, bb = shifted(b.b, lastB, bsh);
        if (uc) b.c = chipWord(b.at[2]), b.at[2] += step;
        uint16_t d = mixed(uint8_t(b.con0), a, bb, b.c);
        if (fills) {
          uint16_t f = 0;
          for (int k = 0; k < 16; ++k) {
            const bool on = d >> k & 1;
            if (b.con1 & 8) { if (on || carry) f = uint16_t(f | 1 << k); }
            else if (on != carry) f = uint16_t(f | 1 << k);
            if (on) carry = !carry;
          }
          d = f;
        }
        if (d) b.zero = false;
        if (ud) chipWord(b.at[3], d), b.at[3] += step;
      }
      auto row = [&](int i, bool used) { if (used) b.at[i] += down ? uint32_t(-int32_t(b.by[i])) : uint32_t(int32_t(b.by[i])); };
      row(0, ua), row(1, ub), row(2, uc), row(3, ud);
    }
  }
  void line(int h) {
    AmBlit& b = s.blit;
    int ash = b.con0 >> 12, bsh = b.con1 >> 12;
    bool sign = b.con1 & 0x40, drew = false;
    const bool one = b.con1 & 2, sud = b.con1 & 0x10, sul = b.con1 & 8, aul = b.con1 & 4;
    int16_t error = int16_t(b.at[0]);
    uint32_t c = b.at[2], d = b.at[3];
    for (int i = 0; i < h; ++i) {
      const uint16_t a = one && drew ? uint16_t(0) : uint16_t((b.a & b.first) >> ash);
      const uint16_t pattern = uint16_t((b.b >> bsh | b.b << (16 - bsh)) & 1 ? 0xFFFF : 0);
      bsh = (bsh - 1) & 15;
      if (b.con0 & 0x200) b.c = chipWord(c);
      const uint16_t v = mixed(uint8_t(b.con0), a, pattern, b.c);
      if (v) b.zero = false;
      drew = true;
      auto sideways = [&](bool left) {
        if (left) { if (--ash < 0) ash = 15, c -= 2; }
        else if (++ash > 15) ash = 0, c += 2;
      };
      auto upwards = [&](bool up) { c += up ? uint32_t(-int32_t(b.by[2])) : uint32_t(int32_t(b.by[2])), drew = false; };
      if (b.con0 & 0x100) chipWord(d, v);
      if (!sign) { if (sud) upwards(sul); else sideways(sul); }
      if (sud) sideways(aul); else upwards(aul);
      error = int16_t(error + (sign ? b.by[1] : b.by[0])), sign = error < 0;
      d = c;
    }
    b.at[0] = (b.at[0] & 0xFFFF0000) | uint16_t(error), b.at[2] = c, b.at[3] = d;
    b.con0 = uint16_t((b.con0 & 0xFFF) | ash << 12), b.con1 = uint16_t((b.con1 & 0xFBF) | bsh << 12 | (sign ? 0x40 : 0));
  }

  // --- The course of time ---
  void events() {
    s.event = kAmNever;
    while (s.clock >= s.lineAt) {
      s.lineAt += kAmLine;
      AmCia& b = s.cia[1];
      if (!b.stands) { b.day = (b.day + 1) & 0xFFFFFF; if (b.day == b.alarm) b.flags |= 4; }
      if (++s.line >= lines()) {
        s.line = 0, ++s.frame, raise(5);
        AmCia& a = s.cia[0];
        if (!a.stands) { a.day = (a.day + 1) & 0xFFFFFF; if (a.day == a.alarm) a.flags |= 4; }
        s.copAt = s.cop[0], s.copStands = false, s.copWait[0] = 0;
        if (s.changing && double(s.clock - s.changed) > clock_) s.inside = uint8_t(s.changing - 1), s.changing = 0, under();
        press(), listening();
        static const uint32_t dumpAt = std::getenv("AMDUMPAT") ? uint32_t(std::atoi(std::getenv("AMDUMPAT")) * 50) : 0;
        if (dumpAt && !loading_ && s.frame == dumpAt) dump();
      }
      lines_();
      copper();
      if (!shown_.empty()) picture();
      sounds(s.clock);
    }
    soon(s.lineAt);
    sounds(s.clock);
    for (int i = 0; i < 4; ++i) {
      if (s.voice[i].tellAt <= s.clock) telling(i);
      plan(i);
    }
    for (int i = 0; i < 2; ++i) ciaRun(i, s.clock / 10), ciaPlan(i);
    if (s.blit.done != kAmNever) {
      if (s.clock >= s.blit.done) s.blit.done = kAmNever, raise(6);
      else soon(s.blit.done);
    }
    if (s.motor) {
      if (s.clock >= s.turnAt) {
        s.turnAt = (s.clock / turn_ + 1) * turn_;
        if (!(s.select & 8) && !s.changing) s.cia[1].flags |= 16, lines_();
      }
      soon(s.turnAt);
      if (!(s.select & 8)) disk(), soon(s.clock + (s.diskGoes ? 224 : 900));
    }
    if (s.diskEnds != kAmNever) {
      if (s.clock >= s.diskEnds) s.diskEnds = kAmNever, s.diskGoes = false, raise(1);
      else soon(s.diskEnds);
    }
    if (s.keyAt != kAmNever) {
      if (s.clock >= s.keyAt) nextKey();
      soon(s.keyAt);
    }
    if (s.event <= s.clock) s.event = s.clock + 1;
  }
  void go(uint64_t until) {
    while (s.clock < until && !s.lost) {
      if (s.clock >= s.event) events();
      if (!still_) if (const int l = level(); l > (s.sr >> 8 & 7)) interrupted(l, 24 + l);
      if (s.stopped || s.pc == kRest) {
        s.clock = std::max(s.clock + 4, std::min(until, s.event));
        continue;
      }
      if (steps_ && s.clock >= steps_ && s.clock < steps_ + stepsLong_ && (!once_ || (s.pc < 0xF80000 && once(s.pc))))
        std::fprintf(stderr, "%.6f %06X: %02X%02X %02X%02X %02X%02X sr %04X d0-3 %08X %08X %08X %08X a0-3 %06X %06X %06X %06X sp %06X\n", double(s.clock) / clock_, s.pc, cartridgeOr(s.pc), cartridgeOr(s.pc + 1), cartridgeOr(s.pc + 2), cartridgeOr(s.pc + 3),
                     cartridgeOr(s.pc + 4), cartridgeOr(s.pc + 5), s.sr, s.d[0], s.d[1], s.d[2], s.d[3], s.a[0], s.a[1], s.a[2], s.a[3], s.a[7]);
      if (trace_ || faults_ > 0) trail_[trails_++ & 0xFFFF] = {s.pc, s.sr, s.d[0], s.d[1], s.a[0], s.a[1], s.a[2], s.a[7]};
      step();
      if (trace_ && s.lost) trace_ = false, trail("lost");
      if (trace_ && s.pc != kRest && (s.pc & 1 || (s.pc >= 0x80000 && s.pc < 0xC00000) || (s.pc >= 0xC80000 && s.pc < 0xF80000))) trace_ = false, trail("went astray");
    }
  }
  uint8_t cartridgeOr(uint32_t a) const { return a >= 0xF80000 ? rom_[a & (rom_.size() - 1)] : cartridge(a); }
  void trail(const char* why) const {
    const uint32_t n = std::getenv("AMTRAIL") ? uint32_t(std::atoi(std::getenv("AMTRAIL"))) : 24;
    for (uint32_t i = trails_ > n ? trails_ - n : 0; i < trails_; ++i) {
      const auto& t = trail_[i & 0xFFFF];
      std::fprintf(stderr, "%06X: %02X%02X %02X%02X %02X%02X sr %04X d0 %08X d1 %08X a0 %06X a1 %06X a2 %06X sp %06X\n", t[0], cartridgeOr(t[0]), cartridgeOr(t[0] + 1), cartridgeOr(t[0] + 2), cartridgeOr(t[0] + 3), cartridgeOr(t[0] + 4), cartridgeOr(t[0] + 5), t[1], t[2], t[3], t[4], t[5], t[6], t[7]);
    }
    std::fprintf(stderr, "%s at %.3f s, pc %06X\n", why, double(s.clock) / clock_, s.pc);
  }
  // (For a study. AMLOST=1: what led to a standstill; AMEXC=<n>: the first so many faults; AMSTEPS=<s>, AMLONG=<s>: every step from there on.)
  bool trace_ = std::getenv("AMLOST") != nullptr;
  // (AMPOKE=<hex place>: who writes there.)
  const uint32_t poked_ = std::getenv("AMPOKE") ? uint32_t(std::strtoul(std::getenv("AMPOKE"), nullptr, 16)) : ~0u;
  void tellPoke(uint32_t a, uint32_t v, const char* who) const {
    if ((a & ~3u) == (poked_ & ~3u)) std::fprintf(stderr, "POKE %.3f %06X = %04X pc %06X by %s\n", double(s.clock) / clock_, a, v, s.pc, who);
  }
  int faults_ = std::getenv("AMEXC") ? std::atoi(std::getenv("AMEXC")) : 0;
  uint64_t steps_ = std::getenv("AMSTEPS") ? uint64_t(std::atof(std::getenv("AMSTEPS")) * 7093790) : 0;
  uint64_t stepsLong_ = std::getenv("AMLONG") ? uint64_t(std::atof(std::getenv("AMLONG")) * 7093790) : 70000;
  // (AMONCE=1: each place only the first few times.)
  const bool once_ = std::getenv("AMONCE") != nullptr;
  std::map<uint32_t, int> was_;
  bool once(uint32_t pc) { return ++was_[pc] <= std::atoi(std::getenv("AMONCE")); }
  std::vector<std::array<uint32_t, 8>> trail_ = std::vector<std::array<uint32_t, 8>>(trace_ || faults_ > 0 ? 0x10000 : 1);
  uint32_t trails_ = 0;
  void dump() const {
    if (const char* to = std::getenv("AMDUMP")) if (std::FILE* f = std::fopen(to, "wb")) std::fwrite(s.ram, 1, sizeof s.ram, f), std::fclose(f);
  }

  // (For a study: AMPIC=<folder>/<name>, a picture every AMPICS seconds, so that one sees where it stands.)
  std::vector<uint16_t> shown_ = std::vector<uint16_t>(std::getenv("AMPIC") ? 256 : 0);
  std::vector<uint8_t> drawn_;
  int pictures_ = 0;
  void picture() {
    static const double each = std::getenv("AMPICS") ? std::atof(std::getenv("AMPICS")) : 5;
    const uint32_t wait = std::max(1u, uint32_t(each * 50));
    if (s.line == 0) {
      if (s.frame % wait == 1 && !drawn_.empty()) {
        char name[400];
        std::snprintf(name, sizeof name, "%s-%s%03d.ppm", std::getenv("AMPIC"), loading_ ? "a" : "b", ++pictures_);
        if (std::FILE* f = std::fopen(name, "wb")) std::fprintf(f, "P6 368 256 255\n"), std::fwrite(drawn_.data(), 1, drawn_.size(), f), std::fclose(f);
      }
      drawn_.clear();
      if (s.frame % wait == 0) drawn_.assign(368 * 256 * 3, 0);
    }
    if (drawn_.empty() || s.line < 40 || s.line >= 296) return;
    auto w = [&](uint32_t r) { return shown_[r >> 1]; };
    const uint16_t con = w(0x100);
    const bool fine = con & 0x8000;
    const int planes = con >> 12 & 7;
    uint8_t* row = &drawn_[(s.line - 40) * 368 * 3];
    auto color = [&](int c, uint8_t* to) { const uint16_t v = w(0x180 + uint32_t(c & 31) * 2); to[0] = uint8_t((v >> 8 & 15) * 17), to[1] = uint8_t((v >> 4 & 15) * 17), to[2] = uint8_t((v & 15) * 17); };
    for (int x = 0; x < 368; ++x) color(0, row + x * 3);
    const uint32_t top = w(0x8E) >> 8, bottom = (w(0x90) >> 8) + (w(0x90) & 0x8000 ? 0 : 256);
    if (s.line < top || s.line >= bottom || !planes || (s.dma & 0x300) != 0x300) return;
    const int start = w(0x92) & 0xFC, stop = w(0x94) & 0xFC, words = ((stop - start + 7) / 8 + 1) * (fine ? 2 : 1), left = (start * 2 + 17 - 0x81) + 24;
    std::vector<uint8_t> dots(size_t(std::clamp(words, 0, 100)) * 16);
    for (int k = 0; k < planes; ++k) {
      uint32_t at = uint32_t(w(0xE0 + uint32_t(k) * 4)) << 16 | w(0xE2 + uint32_t(k) * 4);
      for (size_t i = 0; i < dots.size() / 16; ++i, at += 2) { const uint16_t v = chipWord(at); for (size_t b = 0; b < 16; ++b) dots[i * 16 + b] |= uint8_t((v >> (15 - b) & 1) << k); }
      at += uint32_t(int32_t(int16_t(w(k & 1 ? 0x10A : 0x108)))), shown_[(0xE0 + uint32_t(k) * 4) >> 1] = uint16_t(at >> 16), shown_[(0xE2 + uint32_t(k) * 4) >> 1] = uint16_t(at);
    }
    for (size_t i = 0; i < dots.size(); i += fine ? 2 : 1) { const int x = left + int(fine ? i / 2 : i); if (x >= 0 && x < 368) color(dots[i], row + x * 3); }
  }

  // --- Switching it on ---
  // The disk starts by itself. When it has been quiet for a while and something plays, that is the moment everything begins from;
  // where nothing plays, somebody presses fire and a few keys.
  void boot() {
    loading_ = true;
    const char* told = std::getenv("AMSAY");
    const uint64_t most = s.clock + uint64_t(420 * clock_);
    std::vector<uint8_t> stood;
    uint64_t when = kAmNever, second = 0;
    uint32_t gates = 0;
    int asked = 0;
    bool waited = false;
    s.talked = s.news = s.clock + uint64_t(6 * clock_);
    while (s.clock < most && !s.lost) {
      go(s.clock + 20000);
      if (told && s.clock / uint64_t(clock_) != second) {
        second = s.clock / uint64_t(clock_);
        if (second % 5 == 0 || std::atoi(told) > 2)
          std::fprintf(stderr, "%4d s pc %06X sr %04X track %d motor %d gates %u talked %.1f news %.1f dma %04X inte %04X\n", int(second), s.pc, s.sr, s.head, s.motor, s.gates, double(s.talked) / clock_, double(s.news) / clock_, s.dma, s.inte);
      }
      if (const char* stop = std::getenv("AMSTOP"); stop && double(s.clock) > std::atof(stop) * clock_) break;
      if (s.news != when && s.clock > s.news && double(s.clock - s.news) > 0.5 * clock_ && !s.diskGoes) when = s.news, gates = s.gates, keep(stood);
      if (s.news != when || s.clock < s.news || double(s.clock - s.news) < 9 * clock_) continue;
      if (s.gates - gates < 6 && !waited) {
        waited = true;
        const uint64_t patience = s.clock + uint64_t(16 * clock_), before = s.news;
        while (s.clock < patience && !s.lost && s.gates - gates < 6 && s.news == before) go(s.clock + 20000);
        if (!s.lost && s.news != before) { when = kAmNever, waited = false; continue; }
        if (!s.lost && s.gates - gates >= 6) break;
      }
      bool on = false;
      if (s.gates - gates < 6 && ++asked < 8 * int(disks_.size())) for (size_t d = 0; d < disks_.size() && !on; ++d) {
        back(stood);
        if (d) {
          change(int((s.inside + d) % disks_.size()));
          go(s.clock + uint64_t(1.5 * clock_));
          if (told) std::fprintf(stderr, "%.1f s: disk %d in\n", double(s.clock) / clock_, s.inside + 1);
        }
        const uint64_t before = when;
        s.asking = std::max(1u, s.frame + 1);
        const uint64_t patience = s.clock + uint64_t(20 * clock_);
        while (s.clock < patience && !s.lost && s.gates - gates < 6 && (s.news == before || double(s.clock - s.news) < 0.3 * clock_)) go(s.clock + 20000);
        s.asking = 0, s.fire = 0, key(0);
        on = !s.lost && (s.news != before || s.gates - gates >= 6);
      }
      if (on && s.gates - gates < 6) { when = kAmNever, waited = false; continue; }
      if (!on) back(stood);
      break;
    }
    if (told) std::fprintf(stderr, "loaded at %.1f s, pc %06X, gates %u, lost %d\n", double(s.clock) / clock_, s.pc, s.gates, s.lost);
    sang_ = s.gates - gates >= 6;
    if (!std::getenv("AMDUMPAT")) dump();
    beginTime();
    loading_ = false;
  }
  // Time begins now. (The turning disk and the timers' own clocks go on: whole turns, whole tens.)
  void beginTime() {
    const uint64_t zero = (s.clock - std::min<uint64_t>(s.clock, 2 * kAmLine)) / (turn_ * 10) * (turn_ * 10);
    // (What is left of the last turn stays: the first few seconds only wait.)
    auto less = [&](uint64_t& t) { if (t != kAmNever) t -= std::min(t, zero); };
    less(s.clock), less(s.lineAt), less(s.keyAt), less(s.blit.done), less(s.changed), less(s.syncAt), less(s.motorSince), less(s.diskEnds), less(s.turnAt), less(s.news), less(s.talked), less(s.heardAt);
    for (AmVoice& v : s.voice) less(v.ends), less(v.tellAt);
    for (AmCia& c : s.cia) for (uint64_t& b : c.base) b -= std::min(b, zero / 10);
    s.cellAt = std::max(0.0, s.cellAt - double(zero));
    s.event = s.clock, s.frame = s.tuneFrom = s.tuneLast = 0;
    writes_.clear();
  }
};

// What the program hands to a function in a data register right before it calls it (MOVEQ, MOVE #), or puts on the stack, or writes to
// a place as a constant.
std::vector<int> Amiga500::handed(uint32_t where, int in) const {
  std::vector<int> all;
  const bool stacked = in >= 16;
  if (in >= 8 && !stacked) return all;
  const uint8_t* b = s.ram;
  const uint32_t to = in < 0 ? placeOf(uint16_t(where)) : where & 0xFFFFFF;
  for (int half = 0; half < 2; ++half) {
    const size_t begin = half ? kAmHalf : 0x400, end = half ? kAmRam : kAmHalf;
    const uint32_t more = half ? 0xC00000 - kAmHalf : 0;
    auto w = [&](size_t i) -> uint32_t { return i >= begin && i + 1 < end ? uint32_t(b[i] << 8 | b[i + 1]) : 0; };
    auto l = [&](size_t i) -> uint32_t { return w(i) << 16 | w(i + 2); };
    for (size_t i = begin + 8; i + 8 <= end; i += 2) {
      const uint32_t op = w(i), at = uint32_t(i) + more;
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
      else if (op == 0x4EBA || op == 0x4EFA || op == 0x6100 || op == 0x6000) target = (at + 2 + uint32_t(int32_t(int16_t(w(i + 2))))) & 0xFFFFFF;
      else if ((op & 0xFF00) == 0x6100 || (op & 0xFF00) == 0x6000) target = (at + 2 + uint32_t(int32_t(int8_t(op & 0xFF)))) & 0xFFFFFF;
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
  }
  std::sort(all.begin(), all.end());
  all.erase(std::unique(all.begin(), all.end()), all.end());
  return all;
}

// A song for paula_song.cpp: "PAULASNG", the clock (as 32 bits), how long, where it goes back to (all ones: it ends), both in clocks
// (64 bits), how many blocks, the length of each, all their bytes, how many orders, and those: when (32 bits, clocks since the one
// before), what (8 bits: voice, and what << 4), a number (24 bits).
std::vector<uint8_t> Amiga500::vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const {
  std::vector<uint32_t> pieces = pieces_;
  std::vector<std::vector<uint8_t>> blocks = blocks_;
  struct Order { uint64_t at; uint8_t what; uint32_t value; };
  std::vector<Order> orders;
  uint16_t period[4] = {};
  uint32_t piece[4] = {};
  auto take = [&](const ChipWrite& w, uint64_t at) {
    if (w.where == 0x60) { orders.push_back({at, 0x40, w.value}); return; }
    const int v = w.where >> 2 & 3, k = w.where & 3;
    if (w.where >= 0x40 && w.where < 0x50) {
      if (k == 0) period[v] = uint16_t((period[v] & 0xFF) | w.value << 8);
      else if (k == 1) period[v] = uint16_t((period[v] & 0xFF00) | w.value), orders.push_back({at, uint8_t(0x10 | v), period[v]});
      else if (k == 2) orders.push_back({at, uint8_t(0x20 | v), w.value});
    } else if (w.where >= 0x100 && w.where < 0x110) {
      if (k == 3) { orders.push_back({at, uint8_t(0x30 | v), 0}); return; }
      piece[v] = k ? piece[v] << 8 | w.value : w.value;
      if (k == 2 && piece[v] < pieces.size()) orders.push_back({at, uint8_t(v), pieces[piece[v]]});
    }
  };
  for (const ChipWrite& w : standing) take(w, 0);
  for (const ChipWrite& w : writes) if (w.time < until) take(w, w.time > from ? w.time - from : 0);
  // (What is still being read when the song is over.)
  for (int i = 0; i < 4; ++i) {
    const Heard& h = heard_[i];
    if (!h.open || h.bytes.empty() || h.from >= until || (h.follows && h.bytes.size() <= h.last.size() && std::equal(h.bytes.begin(), h.bytes.end(), h.last.begin()))) continue;
    orders.push_back({h.from > from ? h.from - from : 0, uint8_t(i), uint32_t(blocks.size())});
    blocks.push_back(h.bytes);
  }
  std::stable_sort(orders.begin(), orders.end(), [](const Order& a, const Order& b) { return a.at < b.at; });
  std::vector<uint8_t> out{'P', 'A', 'U', 'L', 'A', 'S', 'N', 'G'};
  auto put = [&](uint64_t v, int n) { for (int i = 0; i < n; ++i) out.push_back(uint8_t(v >> (8 * i))); };
  put(uint64_t(clock_), 4), put(until - from, 8), put(loop == kAmNever || loop < from || loop >= until ? kAmNever : loop - from, 8);
  // (Only the blocks this song uses.)
  std::vector<uint32_t> name(blocks.size(), ~0u);
  std::vector<uint32_t> used;
  for (Order& o : orders) if (o.what < 4) {
    if (name[o.value] == ~0u) name[o.value] = uint32_t(used.size()), used.push_back(o.value);
    o.value = name[o.value];
  }
  put(used.size(), 4);
  for (const uint32_t u : used) put(blocks[u].size(), 4);
  for (const uint32_t u : used) out.insert(out.end(), blocks[u].begin(), blocks[u].end());
  put(orders.size(), 4);
  uint64_t before = 0;
  for (const Order& o : orders) put(o.at - before, 4), put(o.what, 1), put(o.value, 3), before = o.at;
  return out;
}

}  // namespace

std::vector<uint8_t>& amigaRom() {
  static std::vector<uint8_t> all;
  return all;
}
std::unique_ptr<ChipMachine> amiga500(std::shared_ptr<const std::vector<uint8_t>> disk, bool pal) {
  if (!disk) return nullptr;
  auto machine = std::make_unique<Amiga500>(std::move(disk), pal);
  if (std::getenv("AMSAY")) std::fprintf(stderr, "Kickstart %zu bytes, machine %d\n", amigaRom().size(), machine->good());
  if (!machine->good()) return nullptr;
  return machine;
}

}  // namespace gamemusic
