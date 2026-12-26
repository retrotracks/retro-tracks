// An SNK Neo Geo Pocket (and Neo Geo Pocket Color) without picture and sound, for watching what a game does with its sound
// chip (watch.h). A Toshiba TLCS-900/H runs the game; a Z80 with 4 KB of memory, which it shares with the first, plays; it
// can not see the cartridge, so the game puts its program and the songs' notes there. Which of the two is watched is found
// out by listening for a while, as on the Genesis (genesis.cpp).
//
// Time is counted in the main processor's clock, 6,144,000 a second; one line of the picture is 515 of them, 199 lines a
// picture. The Z80 and the sound chip have half of it. The console's own program (its BIOS) is not needed: what games ask it
// for is done here, and its table of functions stands where they look for it.
//
// The sound chip, a T6W28, is two SN76489 that share their voices: the left one has the tones' pitches, the right one the
// noise's; each has the four voices' loudness on its side. Writes are told as 0x100 (left) and 0x101 (right), the byte
// sent. standing(), below 64, as the search sees them (note()):
//   0x10 + 2 * voice, 0x11 + 2 * voice  a tone's period, low 4 and high 6 bits; 0x16 the noise's way; 0x18 + voice how loud
//   on the left (15 = silent), 0x28 + voice on the right; 0x1C, 0x1D the register last named on each side; 0x20 to 0x25 the
//   periods last told; 0x26, 0x27 the noise's own period.
//
// The search's eight registers, main processor: A, C, E, L, the first byte handed over on the stack, W, B, H.
#include "watch.h"
#include "z80.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <set>

namespace gamemusic {

namespace {

constexpr double kClock = 6144000.0;
constexpr uint32_t kChip = 3072000;
constexpr int kLine = 515, kLines = 199, kPicture = 152;
constexpr uint32_t kBios = 0xFF0000, kCalls = 0xFF8000, kNothing = 0xFF9000, kRest = 0xFF9100, kTable = 0xFFFE00;
constexpr int kFlashes = 40;

enum : uint8_t { fC = 1, fN = 2, fV = 4, fH = 0x10, fZ = 0x40, fS = 0x80 };
enum { kSP = 0x4C };                      // where the stack pointer lies among the registers
enum : uint8_t { kInterrupt = 4 };        // (in a call's "mapper": it goes back as an interrupt does)

struct Z80Regs {
  uint8_t a, f, b, c, d, e, h, l;
  uint8_t a2, f2, b2, c2, d2, e2, h2, l2;
  uint16_t ix, iy, pc, sp;
  uint8_t i, r, im;
  bool iff1, iff2, halt, lost;
  uint8_t soon;
  uint64_t clock, line0;
};

struct Core {
  // The main processor: four banks of XWA, XBC, XDE, XHL, then XIX, XIY, XIZ, XSP (and room for codes that name none).
  uint8_t reg[0x60];
  uint32_t pc;
  uint16_t sr;
  uint8_t other;      // F'
  bool halt, lost, stirred, moved;
  uint64_t clock, lineAt, timedAt, timerNext;
  uint32_t frame, idle, loopAt;
  uint8_t loopRegisters[0x50];
  uint8_t line, pad;
  // Its interrupts, its copier, its timers.
  uint32_t pending;
  uint8_t level[11], start[4], how[4];
  uint32_t from[4], to[4];
  uint16_t left[4];
  uint8_t running, limit[4], source[2], flips, count[4];
  bool flip3;
  // The sound.
  uint8_t psg[0x40], comm;
  bool soundOn, zOn, zIrq, zNmi, zNmis;
  Z80Regs z;
  uint8_t io[256], ram[0x4000], video[0x4000];
  // What the game saved into its cartridge (one or two chips of up to 2 MB): what the chips were told, which pieces of 8 KB
  // were erased, pages written.
  uint8_t told[2], order[2], erased[64];
  int flashes;
  uint32_t flashLow;  // (nothing before this is changed)
  uint32_t flashAt[kFlashes];
  uint8_t flash[kFlashes][256];
};

int periodOf(const uint8_t* r, int voice) { return (r[0x11 + 2 * voice] & 0x3F) << 4 | (r[0x10 + 2 * voice] & 15); }
int loudOf(const uint8_t* r, int voice) { return std::min(r[0x18 + voice] & 15, r[0x28 + voice] & 15); }  // (15 = silent)

// What a write does to the chip as the search sees it; a note when one begins (its voice, 1 to 3, << 16 | its period).
uint32_t heardBy(const ChipWrite& w, uint8_t* r) {
  if (w.where < 64) {
    r[w.where] = w.value;
    return 0;
  }
  const bool right = w.where & 1;
  const uint8_t v = w.value;
  uint8_t& named = r[0x1C + right];
  if (v & 0x80) named = (v >> 4) & 7;
  const int reg = named & 7, voice = reg >> 1;
  if (reg & 1) {
    const int was = loudOf(r, voice);
    r[(right ? 0x28 : 0x18) + voice] = v & 15;
    const int now = loudOf(r, voice);
    if (voice == 3 || now >= 15 || !(was == 15 || was - now >= 4)) return 0;
    return uint32_t(voice + 1) << 16 | uint32_t(periodOf(r, voice));
  }
  if (right) {
    if (reg == 6) r[0x16] = v & 7;
    else if (reg == 4) r[v & 0x80 ? 0x26 : 0x27] = v & (v & 0x80 ? 15 : 0x3F);
    return 0;
  }
  if (reg == 6) return 0;
  if (v & 0x80) {
    r[0x10 + 2 * voice] = v & 15;
    return 0;
  }
  const int before = r[0x20 + 2 * voice] | r[0x21 + 2 * voice] << 8;
  r[0x11 + 2 * voice] = v & 0x3F;
  const int now = periodOf(r, voice);
  r[0x20 + 2 * voice] = uint8_t(now), r[0x21 + 2 * voice] = uint8_t(now >> 8);
  return now != before && loudOf(r, voice) < 15 ? uint32_t(voice + 1) << 16 | uint32_t(now) : 0;
}

class Pocket;

// The Z80's side of the machine, as z80.h needs it.
struct ZHost {
  Pocket& g;
  uint32_t& wild;
  static constexpr uint64_t kZ80Line = 256;
  static constexpr uint16_t kZ80Rest = 0xFFFF;
  uint8_t get(uint16_t a);
  void put(uint16_t a, uint8_t v);
  uint8_t in(uint8_t) { return 0; }
  void out(uint8_t, uint8_t);
  void push(uint16_t v);
  uint32_t functionAt(uint16_t pc) const { return pc; }
  static bool ramHere(uint16_t a) { return a < 0x1000 || a == 0x8000; }  // (8000: the byte the two processors hand each other)
  static uint16_t ramAt(uint16_t a) { return a; }
  uint32_t cartridgeAt(uint16_t a) const { return a; }
  bool soundAt(uint16_t a, uint8_t) const { return (a & 0xFFFE) == 0x4000; }
  static bool soundPort(uint8_t) { return false; }
  static uint64_t timeOf(uint64_t clock) { return clock * 2; }
  void registersTo(uint8_t* r) const;
  uint64_t mapperNow() const { return 0; }
  bool interrupt() const;
  bool strike();
  void lines();
  bool z80Still() const;
};

class Pocket final : public ChipMachine {
public:
  // mode: 0 = by listening first, 1 = the main processor is watched, 2 = the Z80.
  explicit Pocket(std::shared_ptr<const std::vector<uint8_t>> rom, int mode = 0) : rom_(std::move(rom)) {
    // Who calls whom, for what a function is handed (handed()).
    const auto& b = *rom_;
    for (size_t i = 0x40; i + 4 <= b.size(); ++i) {
      if (b[i] == 0x1D) {
        const uint32_t to = b[i + 1] | b[i + 2] << 8 | uint32_t(b[i + 3]) << 16;
        if (cartridgeAt(to) < b.size()) sites_.push_back({to, uint32_t(i)});
      } else if (b[i] == 0x1E) {
        const uint32_t to = placeOf(uint32_t(i + 3)) + uint32_t(int32_t(int16_t(b[i + 1] | b[i + 2] << 8)));
        if (cartridgeAt(to) < b.size()) sites_.push_back({to, uint32_t(i)});
      }
    }
    std::sort(sites_.begin(), sites_.end());
    library();
    power();
    zWatch_ = (mode & 3) == 2 || ((mode & 3) == 0 && z80Plays());
  }

  void power() override {
    std::memset(&s, 0, sizeof s);
    pages();
    const auto& b = *rom_;
    s.pc = b[0x1C] | b[0x1D] << 8 | uint32_t(b[0x1E]) << 16;
    s.sr = 0xF800;
    long_(0x40, 0xFF23C3), long_(0x44, 0xFF23DF), long_(0x48, 0x6480), long_(kSP, 0x6C00);  // (Puyo Pop writes where XIX happens to point)
    s.lineAt = kLine, s.timerNext = kNever;
    s.level[0] = 0x02, s.level[1] = 0x32;
    s.io[0x6D] = 0x80, s.io[0xB1] = 2;
    for (const auto& [at, v] : {std::pair{0x91, 0x99}, {0x92, 0x05}, {0x93, 0x05}, {0x94, 0x12}, {0x97, 0x03}}) s.io[at] = uint8_t(v);
    // What the console's own program leaves in memory.
    auto put = [&](uint32_t a, uint32_t v, int n) { for (int i = 0; i < n; ++i) s.ram[a - 0x4000 + uint32_t(i)] = uint8_t(v >> (8 * i)); };
    put(0x6C00, s.pc, 4), put(0x6C04, b[0x20] | b[0x21] << 8, 2), put(0x6E82, b[0x20] | b[0x21] << 8, 2), put(0x6C06, b[0x22], 1), put(0x6E84, b[0x22], 1);
    for (uint32_t i = 0; i < 12; ++i) put(0x6C08 + i, b[0x24 + i], 1);
    put(0x6C55, 1, 1), put(0x6C58, sizeKind(0), 1), put(0x6C59, b.size() > 0x200000 ? sizeKind(0x200000) : 0, 1);
    put(0x6F80, 0x03FF, 2), put(0x6F84, 0x40, 1), put(0x6F87, 1, 1), put(0x6F91, b[0x23], 1), put(0x6F95, b[0x23], 1);
    for (uint32_t i = 0; i < 18; ++i) put(0x6FB8 + 4 * i, kNothing, 4);
    for (const auto& [at, v] : {std::pair{0x00, 0xC0}, {0x04, 0xFF}, {0x05, 0xFF}, {0x06, 0xC6}, {0x118, 0x80}, {0x3E0, 0xFF}, {0x3E1, 0x0F}, {0x3F0, 0xFF}, {0x3F1, 0x0F}, {0x400, 0xFF}, {0x402, 0x80}}) s.video[at] = uint8_t(v);
    s.video[0x7E2] = b[0x23] ? 0 : 0x80;
    for (int v = 0; v < 4; ++v) s.psg[0x18 + v] = s.psg[0x28 + v] = 15;
    s.loopAt = ~0u;
    writes_.clear();
    keysMain_ = keysZ_ = 0;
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
    pages();
    writes_.clear();
  }
  int mode() const { return zWatch_ ? 2 : 1; }
  void rest() override {
    s.pc = kRest, s.halt = false, s.stirred = true;
    if (zWatch_) {
      // The game stands still; the Z80 waits for its interrupt.
      s.sr |= 0x7000;
      s.zOn = true;
      s.z.pc = ZHost::kZ80Rest, s.z.iff1 = s.z.iff2 = true, s.z.halt = true, s.z.soon = 0;
      return;
    }
    s.sr &= 0x8FFF;
    s.video[0] |= 0x80;  // (the picture's interrupt, which runs the player)
  }
  bool resting() const override { return zWatch_ ? s.z.pc == ZHost::kZ80Rest : s.pc == kRest; }
  void still(bool on) override { still_ = on, s.stirred = true; }
  bool call(uint32_t function, const uint8_t* r, uint64_t mapper, uint64_t most) override {
    if (zWatch_) return callZ(function, r, most);
    const uint32_t before = long_(kSP);
    const uint16_t sr = s.sr;
    s.sr = uint16_t((sr & ~0x0300) | (mapper & 3) << 8);
    static const int at[] = {0, 4, 8, 12, -1, 1, 5, 13};
    std::memset(s.reg + bank(), 0, 16);  // (numbers: nothing in their upper halves)
    for (int i = 0; i < 8; ++i) if (at[i] >= 0) s.reg[bank() + at[i]] = r[i];
    push(r[4], 2);
    push(kRest, 4);
    if (mapper & kInterrupt) push(s.sr, 2);
    const uint32_t sp = long_(kSP);
    s.pc = function & 0xFFFFFF, s.halt = false, s.stirred = true;
    const uint64_t until = s.clock + most;
    while (s.clock < until && !s.lost) {
      run(s.clock + 1, tracing);
      if (s.pc == kRest && long_(kSP) >= sp + 4) {
        long_(kSP, before);
        s.sr = uint16_t((s.sr & 0x7000) | (sr & 0x8FFF));
        return true;
      }
    }
    return false;
  }
  void poke(uint16_t address, uint8_t value) override {
    if (!zWatch_) {
      if (address >= 0x4000 && address < 0x8000) s.ram[address - 0x4000] = value;
    } else if (address == 0x8000) {
      s.comm = value, s.zNmi = s.zNmis;
    } else {
      s.ram[0x3000 | (address & 0xFFF)] = value;
    }
  }
  uint8_t peek(uint16_t address) const override {
    if (zWatch_) return address == 0x8000 ? s.comm : s.ram[0x3000 | (address & 0xFFF)];
    return address >= 0x4000 && address < 0x8000 ? s.ram[address - 0x4000] : 0;
  }
  int registers() const override { return zWatch_ ? 8 : 7; }
  bool farPlaces() const override { return !zWatch_; }
  std::vector<int> handed(uint32_t where, int in) const override;
  uint32_t twin(uint32_t function) const override { return function; }
  std::vector<uint64_t> twins(uint32_t, uint64_t) override { return {}; }
  uint8_t cartridge(uint32_t where) const override {
    if (zWatch_) return where < 0x1000 ? s.ram[0x3000 | where] : 0;
    return where < rom_->size() ? (*rom_)[where] : 0;
  }
  bool tells() const override { return tells_; }
  bool mailbox(Mailbox& out) const override;
  void order(uint32_t place, int number) override;
  bool lost() const override { return s.lost || (zWatch_ && s.z.lost); }
  std::vector<ChipWrite>& writes() override { return writes_; }
  void run(uint64_t until, Watch* watch) override {
    watch_ = watch, see_ = zWatch_ ? nullptr : watch;
    go(until);
    syncZ(s.clock);
    watch_ = see_ = nullptr;
  }

  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    for (int k = 0x10; k <= 0x1D; ++k) if (k != 0x17) out.push_back({0, uint16_t(k), s.psg[k]});
    for (int k = 0x26; k <= 0x2B; ++k) out.push_back({0, uint16_t(k), s.psg[k]});
    return out;
  }
  bool chip(const ChipWrite& w) const override { return w.where >= 0x100; }
  uint32_t note(const ChipWrite& w, uint8_t* r) const override { return heardBy(w, r); }
  void heard(const ChipWrite& w) override { heardBy(w, s.psg); }
  double height(uint32_t note, bool& fine) const override {
    fine = true;
    const int period = int(note & 0x3FF);
    return period ? 69 + 12 * std::log2(double(kChip) / 32 / period / 440) : -1;
  }
  bool silent(const uint8_t* r) const override {
    for (int v = 0; v < 4; ++v) if (loudOf(r, v) < 15) return false;
    return true;
  }
  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const override {
    uint8_t st[0x40] = {};
    auto memory = [&](const ChipWrite& w, std::vector<uint8_t>& out) {
      auto left = [&](int v) { out.push_back(0x50), out.push_back(uint8_t(v)); };
      auto right = [&](int v) { out.push_back(0x30), out.push_back(uint8_t(v)); };
      if (w.where == 0x100) left(w.value);
      if (w.where == 0x101) right(w.value);
      if (w.where >= 64) return true;
      // The chip as it stood: put in all at once when the last of it is known.
      st[w.where] = w.value;
      if (w.where == 0x2B) {
        for (int v = 0; v < 3; ++v) left(0x80 | v << 5 | (st[0x10 + 2 * v] & 15)), left(st[0x11 + 2 * v] & 0x3F);
        right(0xC0 | (st[0x26] & 15)), right(st[0x27] & 0x3F), right(0xE0 | (st[0x16] & 7));
        for (int v = 0; v < 4; ++v) left(0x90 | v << 5 | (st[0x18 + v] & 15)), right(0x90 | v << 5 | (st[0x28 + v] & 15));
      }
      return true;
    };
    auto out = vgmOf(standing, writes, from, until, loop, kClock, 0x0C, kChip | 0xC0000000u, 0x50, memory);
    out[0x28] = 0x06, out[0x29] = 0x00, out[0x2A] = 16, out[0x2B] = 0;
    return out;
  }

  // --- The Z80's side (ZHost) ----------------------------------------------------------------------------------------
  Core s;
  uint8_t zRead(uint16_t a) const { return a < 0x1000 ? s.ram[0x3000 | a] : a == 0x8000 ? s.comm : 0xFF; }
  void zWrite(uint16_t a, uint8_t v) {
    if (a < 0x1000) s.ram[0x3000 | a] = v;
    else if (a == 0x4000 || a == 0x4001) psg(!(a & 1), v, s.z.clock * 2, true);
    else if (a == 0x8000) s.comm = v;
    else if (a == 0xC000) raise(6, 0x0C);
    s.moved = true;
  }

private:
  static constexpr uint64_t kNever = ~uint64_t(0);
  std::shared_ptr<const std::vector<uint8_t>> rom_;
  std::vector<std::pair<uint32_t, uint32_t>> sites_;  // what is called, from where
  std::vector<ChipWrite> writes_;
  std::map<uint16_t, std::set<uint8_t>> told_;        // what the game wrote into the Z80's memory while that ran
  Watch* watch_ = nullptr;                            // the one given to run()
  Watch* see_ = nullptr;                              // the main processor's (none when the Z80 is watched)
  bool still_ = false, zWatch_ = false, tells_ = false, syncing_ = false;
  // SNK's own sound program, which nearly every game has: the function that brings a set of songs and instruments over to the
  // Z80, the one that puts an order into the queue, the one that hands the queue over, the one that starts it all, and the
  // list of the sets.
  struct Library { uint32_t load = 0, push = 0, courier = 0, start = 0, sets = 0; std::vector<uint8_t> songs; };
  Library library_;
  void library();
  uint32_t spare_ = 0;
  uint64_t keysMain_ = 0, keysZ_ = 0;                 // notes begun by each

  friend struct ZHost;

  // --- The Z80 beside it ---------------------------------------------------------------------------------------------
  void syncZ(uint64_t when) {
    const uint64_t target = when / 2;
    auto& z = s.z;
    if (target <= z.clock || syncing_) return;  // (it may start the copier, which looks here again)
    if (!s.zOn || z.lost) {
      z.clock = z.line0 = target;
      return;
    }
    ZHost host{*this, zWatch_ ? wild : spare_};
    syncing_ = true;
    z80::run(host, z, target, zWatch_ ? watch_ : tracingOther);
    syncing_ = false;
  }
  void enableZ(bool on) {
    syncZ(s.clock);
    if (on == s.zOn) return;
    s.zOn = on;
    const uint64_t clock = s.z.clock;
    std::memset(&s.z, 0, sizeof s.z);
    s.z.clock = s.z.line0 = clock, s.z.sp = 0xFFFF, s.z.a = s.z.f = 0xFF;
    s.zIrq = s.zNmi = false;
  }
  bool callZ(uint32_t function, const uint8_t* r, uint64_t most) {
    auto& z = s.z;
    z.a = r[0], z.f = r[1], z.b = r[2], z.c = r[3], z.d = r[4], z.e = r[5], z.h = r[6], z.l = r[7];
    z.halt = false, s.zOn = true;
    ZHost host{*this, wild};
    host.push(ZHost::kZ80Rest);
    const uint16_t sp = z.sp;
    z.pc = uint16_t(function);
    const uint64_t until = z.clock + most / 2;
    bool back = false;
    while (z.clock < until && !z.lost) {
      z80::run(host, z, z.clock + 1, tracing);
      if (z.pc == ZHost::kZ80Rest && z.sp >= uint16_t(sp + 2)) {
        z.halt = true, z.iff1 = z.iff2 = true;
        back = true;
        break;
      }
    }
    s.clock = std::max(s.clock, z.clock * 2);  // (the game stood still meanwhile)
    return back;
  }
  // Whether the Z80 begins most of the notes, from power on for half a minute (once for each cartridge).
  bool z80Plays() const {
    uint64_t print = rom_->size();
    for (size_t i = 0; i < rom_->size(); i += 4093) print = (print ^ (*rom_)[i]) * 0x100000001B3ull;
    static std::mutex lock;
    static std::map<uint64_t, bool> known;
    {
      std::lock_guard guard(lock);
      if (auto k = known.find(print); k != known.end()) return k->second;
    }
    auto probe = std::make_unique<Pocket>(rom_, 1);
    for (int second = 0; second < 30 && !probe->s.lost; ++second) {
      probe->writes_.clear();
      probe->run(probe->s.clock + uint64_t(kClock), nullptr);
    }
    const bool z = probe->keysZ_ > probe->keysMain_;
    std::lock_guard guard(lock);
    known[print] = z;
    return z;
  }
  void psg(bool right, uint8_t v, uint64_t t, bool z) {
    const ChipWrite w{t, uint16_t(0x100 | right), v};
    writes_.push_back(w);
    if (heardBy(w, s.psg)) ++(z ? keysZ_ : keysMain_);
  }

  // --- Time ----------------------------------------------------------------------------------------------------------
  // Something asks for the processor: the copier takes it when it waits for just that, else it is an interrupt.
  void raise(int which, uint8_t vector) {
    for (int c = 0; c < 4; ++c) if (s.start[c] == vector) return copy(c);
    s.pending |= 1u << which, s.stirred = true;
  }
  void copy(int c) {
    if (!s.left[c]) return;
    const int way = (s.how[c] >> 2) & 7, sz = s.how[c] & 3, n = 1 << sz;
    if (sz == 3) return;
    if (way < 5) store(s.to[c], load(s.from[c], sz), sz);
    if (way == 0) s.to[c] += uint32_t(n);
    else if (way == 1) s.to[c] -= uint32_t(n);
    else if (way == 2) s.from[c] += uint32_t(n);
    else if (way == 3) s.from[c] -= uint32_t(n);
    else if (way == 5) ++s.from[c];
    s.clock += 8;
    if (!--s.left[c]) s.start[c] = 0, s.pending |= 1u << (14 + c), s.stirred = true;
  }
  void press() {
    // Nobody is there at first; then somebody presses A, then Option, now and then.
    s.pad = 0;
    if (s.frame > 200) {
      const uint32_t t = (s.frame - 200) % 200;
      if (t < 8) s.pad = 0x10;
      else if (t >= 100 && t < 108) s.pad = 0x40;
    }
  }
  void newLine() {
    if ((s.line < kPicture - 1 || s.line == kLines - 1) && (s.video[0] & 0x40) && (s.running & 1) && !(s.source[0] & 3)) tick(0, 1);
    if (++s.line == kPicture) {
      s.ram[0x2F82] = s.pad;
      if (s.video[0] & 0x80) raise(5, 0x0B);
    } else if (s.line == kLines) {
      s.line = 0, ++s.frame, press();
    }
  }
  // How a timer is fed: the clock divided by so many bits, or 0 (by lines, by the timer before it, not at all).
  int feed(int t) const {
    static const int one[] = {0, 7, 9, 11}, two[] = {0, 7, 11, 15};
    const uint8_t v = s.source[t >> 1];
    return t & 1 ? two[(v >> 2) & 3] : one[v & 3];
  }
  void tick(int t, uint64_t n) {
    while (n) {
      const uint32_t to = s.limit[t] ? s.limit[t] : 256;
      const uint32_t left = s.count[t] < to ? to - s.count[t] : to + 256 - s.count[t];
      if (n < left) {
        s.count[t] = uint8_t(s.count[t] + n);
        return;
      }
      n -= left, s.count[t] = 0;
      if (t == 3 && (s.flips & 0x20)) flip(!s.flip3);
      raise(7 + t, uint8_t(0x10 + t));
      if (!(t & 1) && (s.running >> (t + 1) & 1) && !(s.source[t >> 1] & 0x0C)) tick(t + 1, 1);
    }
  }
  void flip(bool on) {
    // (The third timer's own line rings at the Z80 when it goes up.)
    if (on && !s.flip3) syncZ(s.clock), s.zIrq = true;
    s.flip3 = on;
  }
  void timers(uint64_t now) {
    const uint64_t was = s.timedAt;
    s.timedAt = now;
    for (int t = 0; t < 4; ++t) if (const int by = feed(t); by && (s.running >> t & 1)) if (const uint64_t n = (now >> by) - (was >> by)) tick(t, n);
    ahead();
  }
  void ahead() {
    s.timerNext = kNever;
    for (int t = 0; t < 4; ++t) {
      const int by = feed(t);
      if (!by || !(s.running >> t & 1)) continue;
      const uint32_t to = s.limit[t] ? s.limit[t] : 256;
      const uint32_t left = s.count[t] < to ? to - s.count[t] : to + 256 - s.count[t];
      s.timerNext = std::min(s.timerNext, ((s.timedAt >> by) + left) << by);
    }
  }
  void events() {
    while (s.lineAt <= s.clock) {
      timers(std::max(s.timedAt, s.lineAt));
      s.lineAt += kLine;
      newLine();
    }
    if (s.timerNext <= s.clock) timers(s.clock);
    syncZ(s.clock);
    s.moved = true;
  }
  uint64_t next() const { return std::min(s.lineAt, s.timerNext); }

  // --- Interrupts ----------------------------------------------------------------------------------------------------
  int levelOf(int which) const {
    static const int8_t at[] = {-1, -1, -1, -1, 0, 1, 1, 3, 3, 4, 4, 7, 7, -1, 9, 9, 10, 10};
    static const uint8_t high[] = {0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 1, 0, 1, 0, 0, 1, 0, 1};
    return at[which] < 0 ? 0 : (s.level[at[which]] >> (high[which] ? 4 : 0)) & 7;
  }
  void take() {
    s.stirred = false;
    int best = -1, level = 0;
    const int least = (s.sr >> 12) & 7;
    for (int i = 4; i < 18; ++i) {
      if (!(s.pending >> i & 1)) continue;
      const int l = levelOf(i);
      if (l && l < 7 && l >= least && l > level) best = i, level = l;
    }
    if (best < 0) return;
    s.pending &= ~(1u << best);
    vector(best);
    s.sr = uint16_t((s.sr & 0x8FFF) | (level + 1) << 12);
    s.clock += 18;
    entered(true, true);
  }
  void vector(int which) {
    push(s.pc, 4), push(s.sr, 2);
    s.halt = false;
    s.pc = uint32_t(load(0x6FB8 + uint32_t(which) * 4, 2)) & 0xFFFFFF;
    s.stirred = s.moved = true;
  }

  // --- Memory --------------------------------------------------------------------------------------------------------
  static uint32_t placeOf(uint32_t at) { return at < 0x200000 ? at + 0x200000 : at + 0x600000; }
  static uint32_t cartridgeAt(uint32_t a) { return a >= 0x200000 && a < 0x400000 ? a - 0x200000 : a >= 0x800000 && a < 0xA00000 ? a - 0x600000 : ~0u; }
  uint8_t romAt(uint32_t at) const {
    if (at < plain_) return code_[at];
    if (const uint8_t told = s.told[at >> 21]; told == 4) return (at & 3) == 0 ? 0x98 : (at & 3) == 1 ? chipKind(at) : (at & 3) == 2 ? 0x02 : 0x80;
    if (at >= low_) {
      for (int i = 0; i < s.flashes; ++i) if (s.flashAt[i] == at >> 8) return s.flash[i][at & 255];
      if (s.erased[at >> 16 & 63] >> (at >> 13 & 7) & 1) return 0xFF;
    }
    return at < rom_->size() ? (*rom_)[at] : 0xFF;
  }
  uint32_t chipSize(uint32_t at) const {
    const uint32_t size = uint32_t(rom_->size()), here = at >> 21 ? size - std::min(size, 0x200000u) : std::min(size, 0x200000u);
    return here > 0x100000 ? 0x200000 : here > 0x80000 ? 0x100000 : 0x80000;
  }
  uint32_t sizeKind(uint32_t at) const { return chipSize(at) == 0x200000 ? 3 : chipSize(at) == 0x100000 ? 2 : 1; }
  uint8_t chipKind(uint32_t at) const { return chipSize(at) == 0x200000 ? 0x2F : chipSize(at) == 0x100000 ? 0x2C : 0xAB; }
  uint8_t* page(uint32_t at) {
    for (int i = 0; i < s.flashes; ++i) if (s.flashAt[i] == at >> 8) return s.flash[i];
    if (s.flashes == kFlashes) return nullptr;
    uint8_t now[256];
    for (uint32_t i = 0; i < 256; ++i) now[i] = romAt((at & ~255u) | i);
    s.flashLow = std::min(s.flashes ? s.flashLow : ~0u, at & ~255u);
    s.flashAt[s.flashes] = at >> 8;
    std::memcpy(s.flash[s.flashes], now, 256);
    ++s.flashes, pages();
    return s.flash[s.flashes - 1];
  }
  // A write to the cartridge: an order for its chip (AA to 5555, 55 to 2AAA, then the order), or the byte to keep.
  void flashed(uint32_t at, uint8_t v) {
    uint8_t &told = s.told[at >> 21], &order = s.order[at >> 21];
    const uint32_t in = at & 0x7FFF;
    if (told == 3) {
      told = 0;
      if (uint8_t* p = page(at)) p[at & 255] &= v;
    } else if (v == 0xF0) {
      told = order = 0;
    } else if (told == 1 && in == 0x2AAA && v == 0x55) {
      told = 2;
    } else if (told == 2) {
      told = 0;
      if (v == 0x30 && order == 0x80) erase(at), order = 0;
      else if (v == 0xA0) told = 3, order = 0;
      else if (v == 0x90) { told = 4; }
      else order = v;
    } else {
      told = in == 0x5555 && v == 0xAA ? 1 : told == 4 ? 4 : 0;
    }
    pages();
  }
  void erase(uint32_t at) {
    const uint32_t chip = at & ~0x1FFFFFu, size = chipSize(at), in = (at - chip) & (size - 1), top = size - 0x10000;
    uint32_t from = in & ~0xFFFFu, n = 0x10000;
    if (from == top) {
      if (in < top + 0x8000) n = 0x8000;
      else if (in < top + 0xA000) from = top + 0x8000, n = 0x2000;
      else if (in < top + 0xC000) from = top + 0xA000, n = 0x2000;
      else from = top + 0xC000, n = 0x4000;
    }
    from += chip;
    int k = 0;
    for (int i = 0; i < s.flashes; ++i) {
      if (s.flashAt[i] >= from >> 8 && s.flashAt[i] < (from + n) >> 8) continue;
      if (k != i) s.flashAt[k] = s.flashAt[i], std::memcpy(s.flash[k], s.flash[i], 256);
      ++k;
    }
    s.flashes = k;
    for (uint32_t i = from; i < from + n; i += 0x2000) s.erased[i >> 16 & 63] |= uint8_t(1 << (i >> 13 & 7));
    const uint32_t was = s.flashes ? s.flashLow : ~0u;
    page(from);  // (so that there is something to look for)
    s.flashLow = std::min(was, from), pages();
  }
  uint8_t load8(uint32_t a) {
    a &= 0xFFFFFF;
    if (const uint32_t at = cartridgeAt(a); at != ~0u) return romAt(at);
    if (a >= 0x4000 && a < 0x8000) {
      if (a >= 0x7000) syncZ(s.clock);
      return s.ram[a - 0x4000];
    }
    if (a >= 0x8000 && a < 0xC000) {
      if (a == 0x8008) return s.moved = true, uint8_t((s.lineAt - std::min(s.clock, s.lineAt)) >> 2);
      if (a == 0x8009) return s.line;
      if (a == 0x8010) return s.line >= kPicture ? 0x40 : 0;
      return s.video[a - 0x8000];
    }
    if (a < 0x100) return in(uint8_t(a));
    if (a >= kTable && a < kTable + 27 * 4) return uint8_t((kCalls + 16 * ((a - kTable) >> 2)) >> (8 * (a & 3)));
    return 0;
  }
  uint32_t load(uint32_t a, int sz) {
    uint32_t v = load8(a);
    for (int i = 1; i < 1 << sz; ++i) v |= uint32_t(load8(a + uint32_t(i))) << (8 * i);
    return v;
  }
  void store8(uint32_t a, uint8_t v) {
    a &= 0xFFFFFF;
    if (a >= 0x4000 && a < 0x8000) {
      if (a >= 0x7000) syncZ(s.clock), toldZ(uint16_t(a - 0x7000), v);
      s.ram[a - 0x4000] = v;
    } else if (a >= 0x8000 && a < 0xC000) {
      if (a != 0x8008 && a != 0x8009 && a != 0x8010) s.video[a - 0x8000] = v;
    } else if (a < 0x100) {
      out(uint8_t(a), v);
    } else if (const uint32_t at = cartridgeAt(a); at != ~0u) {
      flashed(at, v);
    }
  }
  void store(uint32_t a, uint32_t v, int sz) {
    s.moved = true;
    for (int i = 0; i < 1 << sz; ++i) store8(a + uint32_t(i), uint8_t(v >> (8 * i)));
  }
  // The game puts something where the Z80 finds it.
  void toldZ(uint16_t a, uint8_t v) {
    if (zWatch_) {
      if (!s.zOn) return;
      auto& seen = told_[a];
      if (seen.size() <= 64) seen.insert(v);
      return;
    }
    tells_ = true;
    if (see_) see_->now = s.clock, see_->told();
  }
  uint8_t in(uint8_t p) {
    if (p >= 0x70 && p <= 0x7A) {
      static const int8_t low[] = {4, 5, -1, 7, 9, -1, -1, 11, -1, 14, 16}, high[] = {-1, 6, -1, 8, 10, -1, -1, 12, -1, 15, 17};
      const int l = low[p - 0x70], h = high[p - 0x70];
      return uint8_t((l >= 0 && (s.pending >> l & 1) ? 0x08 : 0) | (h >= 0 && (s.pending >> h & 1) ? 0x80 : 0));
    }
    switch (p) {
      case 0x20: return s.running;
      case 0x60: case 0x61: return 0xFF;  // (the battery: full)
      case 0xB0: return s.pad;
      case 0xBC: syncZ(s.clock); return s.comm;
      default: return s.io[p];
    }
  }
  void out(uint8_t p, uint8_t v) {
    s.io[p] = v;
    if (p >= 0x20 && p < 0x2A) {
      timers(s.clock);
      switch (p) {
        case 0x20:
          s.running = v;
          for (int t = 0; t < 4; ++t) if (!(v >> t & 1)) s.count[t] = 0;
          break;
        case 0x22: s.limit[0] = v; break;
        case 0x23: s.limit[1] = v; break;
        case 0x24: s.source[0] = v; break;
        case 0x25:
          s.flips = v;
          if ((v >> 6) == 0) flip(!s.flip3);
          else if ((v >> 6) == 1) flip(true);
          else if ((v >> 6) == 2) flip(false);
          break;
        case 0x26: s.limit[2] = v; break;
        case 0x27: s.limit[3] = v; break;
        case 0x28: s.source[1] = v; break;
        default: break;
      }
      ahead();
    } else if (p >= 0x70 && p <= 0x7A) {
      static const int8_t low[] = {4, 5, -1, 7, 9, -1, -1, 11, -1, 14, 16}, high[] = {-1, 6, -1, 8, 10, -1, -1, 12, -1, 15, 17};
      const int l = low[p - 0x70], h = high[p - 0x70];
      if (l >= 0 && !(v & 0x08)) s.pending &= ~(1u << l);
      if (h >= 0 && !(v & 0x80)) s.pending &= ~(1u << h);
      s.level[p - 0x70] = v, s.stirred = true;
    } else if (p >= 0x7C && p <= 0x7F) {
      s.start[p - 0x7C] = v;
    } else {
      switch (p) {
        case 0xA0: case 0xA1: if (s.soundOn && !s.zOn) psg(!(p & 1), v, s.clock, false); break;
        case 0xB8: if (v == 0x55) s.soundOn = true; else if (v == 0xAA) s.soundOn = false; break;
        case 0xB9: if (v == 0x55) enableZ(true); else if (v == 0xAA) enableZ(false); break;
        case 0xBA: syncZ(s.clock), s.zNmi = s.zNmis = true; break;
        case 0xBC: syncZ(s.clock), toldZ(0x8000, v), s.comm = v; break;
        default: break;
      }
    }
  }
  // The same, as the program uses it: watched.
  uint32_t rm(uint32_t a, int sz) {
    a &= 0xFFFFFF;
    if (!zWatch_) {
      const int n = 1 << sz;
      if (a >= 0x4000 && a < 0x7000) {
        if (see_) for (int i = 0; i < n; ++i) see_->read(uint16_t(a + uint32_t(i)));
      } else if (const uint32_t at = cartridgeAt(a); at != ~0u) {
        wild += at < 0x40 || at >= rom_->size();
        if (see_) for (int i = 0; i < n; ++i) see_->cartridge(at + uint32_t(i));
      } else if (a >= 0xC000 && a < kBios) {
        ++wild;
      }
    }
    return load(a, sz);
  }
  void wm(uint32_t a, uint32_t v, int sz) {
    a &= 0xFFFFFF;
    if (see_) {
      see_->now = s.clock;
      if (a >= 0x4000 && a < 0x7000) for (int i = 0; i < 1 << sz; ++i) see_->write(uint16_t(a + uint32_t(i)), uint8_t(v >> (8 * i)));
      else if (a >= 0xA0 && a < 0xA2) see_->sound();
    }
    store(a, v, sz);
  }

  // --- Registers -----------------------------------------------------------------------------------------------------
  int bank() const { return ((s.sr >> 8) & 3) * 16; }
  int r8(int r) const {
    static const int at[] = {1, 0, 5, 4, 9, 8, 13, 12};
    return bank() + at[r & 7];
  }
  int r32(int r) const { return (r & 7) < 4 ? bank() + (r & 3) * 4 : 0x40 + (r & 3) * 4; }  // (of 16 bits: their lower half)
  int rOf(int r, int sz) const { return sz ? r32(r) : r8(r); }
  int coded(int c, int sz) const {
    c &= ~((1 << sz) - 1);
    return c < 0x40 ? c : c >= 0xF0 ? 0x40 + (c & 15) : c >= 0xE0 ? bank() + (c & 15) : c >= 0xD0 ? ((bank() - 16) & 0x30) + (c & 15) : 0x50 + (c & 12);
  }
  uint32_t get(int at, int sz) const {
    uint32_t v = 0;
    std::memcpy(&v, s.reg + at, size_t(1) << sz);
    return v;
  }
  void set(int at, uint32_t v, int sz) { std::memcpy(s.reg + at, &v, size_t(1) << sz); }
  uint32_t long_(int at) const { return get(at, 2); }
  void long_(int at, uint32_t v) { set(at, v, 2); }
  // (A program that puts its stack elsewhere.)
  void put(int at, uint32_t v, int sz) {
    if (at == kSP && sz == 2 && see_ && v != long_(kSP)) see_->switched(long_(kSP), v);
    set(at, v, sz);
  }
  void push(uint32_t v, int n) {
    const uint32_t sp = long_(kSP) - uint32_t(n);
    long_(kSP, sp);
    store(sp, v, n == 4 ? 2 : n == 2 ? 1 : 0);
  }
  uint32_t pop(int n) {
    const uint32_t sp = long_(kSP), v = load(sp, n == 4 ? 2 : n == 2 ? 1 : 0);
    long_(kSP, sp + uint32_t(n));
    return v;
  }

  // --- Who calls whom ------------------------------------------------------------------------------------------------
  void registersTo(uint8_t* r, bool interrupt) {
    const int b = bank();
    r[0] = s.reg[b], r[1] = s.reg[b + 4], r[2] = s.reg[b + 8], r[3] = s.reg[b + 12];
    r[4] = load8(long_(kSP) + (interrupt ? 6 : 4)), r[5] = s.reg[b + 1], r[6] = s.reg[b + 5], r[7] = s.reg[b + 13];
  }
  uint64_t mapperOf(bool interrupt) const { return uint64_t((s.sr >> 8) & 3) | (interrupt ? kInterrupt : 0); }
  void entered(bool interrupt, bool back) {  // back: it will go back as an interrupt does
    if (!see_) return;
    uint8_t r[kRegisters];
    registersTo(r, back);
    see_->now = s.clock;
    see_->enter(s.pc, long_(kSP), interrupt, r, mapperOf(back));
  }
  void jumped() {
    if (!see_) return;
    uint8_t r[kRegisters];
    registersTo(r, false);
    see_->now = s.clock;
    see_->jump(s.pc, long_(kSP), r, mapperOf(false));
  }
  void returned() {
    if (see_) see_->now = s.clock, see_->left(long_(kSP));
  }
  bool known(uint32_t function) const {
    const auto it = std::lower_bound(sites_.begin(), sites_.end(), std::make_pair(function, 0u));
    return it != sites_.end() && it->first == function;
  }

  // --- The processor -------------------------------------------------------------------------------------------------
  uint8_t f8() {
    const uint32_t at = s.pc++ - 0x200000;
    return at < plain_ ? code_[at] : load8(at + 0x200000);
  }
  uint32_t f16() { const uint32_t v = f8(); return v | uint32_t(f8()) << 8; }
  uint32_t f24() { const uint32_t v = f16(); return v | uint32_t(f8()) << 16; }
  uint32_t f32() { const uint32_t v = f16(); return v | f16() << 16; }
  uint32_t immediate(int sz) { return sz == 2 ? f32() : sz == 1 ? f16() : f8(); }
  void flags(uint8_t clear, uint8_t on) { s.sr = uint16_t((s.sr & ~uint32_t(clear)) | on); }
  bool has(uint8_t f) const { return s.sr & f; }
  static uint32_t maskOf(int sz) { return sz == 2 ? ~0u : sz == 1 ? 0xFFFFu : 0xFFu; }
  static uint32_t topOf(int sz) { return sz == 2 ? 0x80000000u : sz == 1 ? 0x8000u : 0x80u; }
  static uint8_t even(uint32_t v) {
    v ^= v >> 16, v ^= v >> 8, v ^= v >> 4, v ^= v >> 2, v ^= v >> 1;
    return v & 1 ? 0 : fV;
  }
  uint8_t sz_(uint32_t v, int sz) const { return uint8_t((v & topOf(sz) ? fS : 0) | (v & maskOf(sz) ? 0 : fZ)); }
  bool test(int c) const {
    const bool lt = has(fS) != has(fV);
    bool v = false;
    switch (c & 7) {
      case 0: v = false; break;
      case 1: v = lt; break;
      case 2: v = lt || has(fZ); break;
      case 3: v = has(fC) || has(fZ); break;
      case 4: v = has(fV); break;
      case 5: v = has(fS); break;
      case 6: v = has(fZ); break;
      default: v = has(fC);
    }
    return c & 8 ? !v : v;
  }
  uint32_t alu(int what, uint32_t a, uint32_t b, int sz) {
    const uint32_t m = maskOf(sz), top = topOf(sz);
    a &= m, b &= m;
    uint32_t r;
    if (what < 2) {
      const uint64_t wide = uint64_t(a) + b + (what == 1 && has(fC) ? 1 : 0);
      r = uint32_t(wide) & m;
      flags(0xFF, uint8_t(sz_(r, sz) | ((a ^ b ^ r) & 0x10) | ((~(a ^ b) & (a ^ r) & top) ? fV : 0) | (wide > m ? fC : 0)));
    } else if (what < 4 || what == 7) {
      const uint64_t less = uint64_t(b) + (what == 3 && has(fC) ? 1 : 0);
      r = uint32_t(a - less) & m;
      flags(0xFF, uint8_t(sz_(r, sz) | ((a ^ b ^ r) & 0x10) | (((a ^ b) & (a ^ r) & top) ? fV : 0) | fN | (less > a ? fC : 0)));
    } else {
      r = what == 4 ? a & b : what == 5 ? a ^ b : a | b;
      flags(0xFF, uint8_t(sz_(r, sz) | (what == 4 ? fH : 0) | even(r)));
    }
    return r;
  }
  uint32_t step(uint32_t a, uint32_t by, bool down, int sz) {
    const uint32_t m = maskOf(sz), top = topOf(sz), r = (down ? a - by : a + by) & m;
    const bool over = down ? ((a ^ by) & (a ^ r) & top) : (~(a ^ by) & (a ^ r) & top);
    flags(uint8_t(~fC), uint8_t(sz_(r, sz) | ((a ^ by ^ r) & 0x10) | (over ? fV : 0) | (down ? fN : 0)));
    return r;
  }
  uint32_t shift(int what, uint32_t v, int by, int sz) {
    const uint32_t m = maskOf(sz), top = topOf(sz);
    v &= m;
    bool c = has(fC);
    for (int i = 0; i < by; ++i) {
      const bool hi = v & top, lo = v & 1;
      switch (what) {
        case 0: v = v << 1 | hi, c = hi; break;
        case 1: v = v >> 1 | (lo ? top : 0), c = lo; break;
        case 2: v = v << 1 | c, c = hi; break;
        case 3: v = v >> 1 | (c ? top : 0), c = lo; break;
        case 4: case 6: v = v << 1, c = hi; break;
        case 5: v = v >> 1 | (hi ? top : 0), c = lo; break;
        default: v = v >> 1, c = lo;
      }
      v &= m;
    }
    flags(0xFF, uint8_t(sz_(v, sz) | even(v) | (c ? fC : 0)));
    return v;
  }
  // A number of 8 (16) bits times one: into twice as many. `at`: where the wider one lies.
  void multiply(int at, uint32_t by, int sz, bool sign) {
    if (sz == 0) set(at, sign ? uint32_t(int32_t(int8_t(get(at, 0))) * int32_t(int8_t(by))) : get(at, 0) * (by & 0xFF), 1);
    else set(at, sign ? uint32_t(int32_t(int16_t(get(at, 1))) * int32_t(int16_t(by))) : get(at, 1) * (by & 0xFFFF), 2);
  }
  void divide(int at, uint32_t by, int sz, bool sign) {
    const int bits = sz ? 16 : 8;
    const uint32_t v = get(at, sz + 1), m = maskOf(sz);
    by &= m;
    bool over = true;
    uint32_t q = 0, rest = 0;
    if (!by) {
      q = ((v >> bits) ^ m) & m, rest = v & m;
    } else if (sign) {
      const int64_t a = sz ? int64_t(int32_t(v)) : int64_t(int16_t(v)), b = sz ? int64_t(int16_t(by)) : int64_t(int8_t(by));
      const int64_t d = a / b;
      q = uint32_t(d) & m, rest = uint32_t(a % b) & m;
      over = d > int64_t(m >> 1) || d < -int64_t(m >> 1) - 1;
    } else {
      q = (v / by) & m, rest = v % by;
      over = v / by > m;
    }
    set(at, q | rest << bits, sz + 1);
    flags(fV, over ? fV : 0);
  }
  void carry(int what, bool bit) {  // AND, OR, XOR, load
    const bool c = has(fC);
    const bool now = what == 0 ? c && bit : what == 1 ? c || bit : what == 2 ? c != bit : bit;
    flags(fC, now ? fC : 0);
  }
  void jump(uint32_t to) {
    s.pc = to & 0xFFFFFF;
    if (known(s.pc)) jumped();
  }
  void callTo(uint32_t to) {
    push(s.pc, 4);
    s.pc = to & 0xFFFFFF;
    entered(false, false);
  }
  void hop(uint32_t to) {
    // (A program that waits: the same few steps over and over, nothing changed. The next event is all it can wait for.)
    to &= 0xFFFFFF;
    if (to < s.pc && s.pc - to < 64) {
      if (s.loopAt == to && !s.moved && !std::memcmp(s.loopRegisters, s.reg, 0x50)) s.clock = std::max(s.clock, std::min(until_, next()));
      s.loopAt = to, s.moved = false, std::memcpy(s.loopRegisters, s.reg, 0x50);
      s.pc = to;
    } else {
      jump(to);
    }
  }
  uint64_t until_ = 0;
  // Up to where the cartridge is as it was made: there it is read without asking.
  const uint8_t* code_ = nullptr;
  uint32_t plain_ = 0, low_ = ~0u;
  void pages() {
    code_ = rom_->data(), low_ = s.flashes ? s.flashLow : ~0u;
    plain_ = s.told[0] == 4 ? 0 : std::min({uint32_t(rom_->size()), 0x200000u, low_});
  }

  void go(uint64_t until) {
    until_ = until;
    while (s.clock < until && !s.lost) {
      if (s.clock >= next()) events();
      if (s.stirred && !still_ && s.pending) take();
      if (s.pc == kRest || s.halt) {
        s.clock = std::max(s.clock + 1, std::min(until, next()));
        continue;
      }
      if (s.pc >= kBios) {
        bios();
        continue;
      }
      one();
    }
  }

  // --- The console's own functions -----------------------------------------------------------------------------------
  void bios() {
    if (s.pc == kNothing) {
      s.sr = uint16_t(pop(2)), s.pc = pop(4) & 0xFFFFFF, s.clock += 12, s.stirred = true;
      returned();
    } else if (s.pc >= kCalls && s.pc < kCalls + 27 * 16 && !(s.pc & 15)) {
      const int which = int(s.pc - kCalls) >> 4;
      asked(which);
      s.pc = pop(4) & 0xFFFFFF;
      returned();
    } else {
      s.lost = true;
    }
  }
  // (They take what they are given in the fourth bank.)
  void asked(int which) {
    s.clock += 60, s.moved = true;
    auto& ok = s.reg[0x30];
    switch (which) {
      case 0: s.lost = true; break;  // (switch the console off)
      case 2:
        for (uint32_t i = 0; i < 7; ++i) if (const uint32_t to = long_(0x3C) + i; to >= 0x4000 && to < 0xC000) store8(to, s.io[0x91 + i]);
        break;
      case 4: {
        // How urgent an interrupt is.
        static const uint8_t at[] = {0, 1, 3, 3, 4, 4, 9, 9, 10, 10}, high[] = {0, 1, 0, 1, 0, 1, 0, 1, 0, 1};
        const uint8_t i = s.reg[0x34], level = s.reg[0x35] & 7;
        if (i < 10) s.level[at[i]] = high[i] ? uint8_t((s.level[at[i]] & 0x0F) | level << 4) : uint8_t((s.level[at[i]] & 0xF0) | level), s.stirred = true;
        break;
      }
      case 6: {
        // Saves so many blocks of 256 bytes.
        const uint32_t base = (ok == 1 ? 0x200000 : 0) + (long_(0x38) & 0x1FFFFF), from = long_(0x3C);
        for (uint32_t i = 0; i < get(0x34, 1) && i < 256; ++i)
          if (uint8_t* p = page(base + i * 256)) for (uint32_t j = 0; j < 256; ++j) p[j] = load8(from + i * 256 + j);
        ok = 0;
        break;
      }
      case 7: case 8: case 9: case 11: case 13: case 16: ok = 0; break;
      case 20: ok = 1; break;  // (nobody at the other end of the cable)
      case 23: case 24: set(0x30, 0, 1); break;
      case 25: long_(0x3C, long_(0x3C) + s.reg[0x35]), s.reg[0x35] = 0; break;  // (all sent)
      default: break;
    }
  }

  // --- Instructions --------------------------------------------------------------------------------------------------
  void one() {
    const uint8_t op = f8();
    // (Nothing but zeros, or outside of anything: no program.)
    if (op) s.idle = 0;
    else if (++s.idle > 64) { s.lost = true; return; }
    if (s.pc < 0x4000 || (s.pc >= 0xC000 && s.pc < 0x200000)) { s.lost = true; return; }
    if (op < 0x80) return plain(op);
    const int group = op >> 4;
    if (op >= 0xF7) {
      if (op == 0xF7) {
        f8();
        const uint8_t to = f8();
        f8();
        const uint8_t v = f8();
        f8();
        wm(to, v, 0), s.clock += 9;
      } else {
        software(op & 7);
      }
      return;
    }
    const int sz = group & 3;
    uint32_t a = 0;
    if (group < 0xC) {
      a = long_(r32(op));
      if (op & 8) a += uint32_t(int32_t(int8_t(f8()))), s.clock += 2;
    } else if (op & 8) {
      return ofRegister(sz, rOf(op, sz));
    } else {
      switch (op & 7) {
        case 0: a = f8(), s.clock += 2; break;
        case 1: a = f16(), s.clock += 2; break;
        case 2: a = f24(), s.clock += 3; break;
        case 3: {
          const uint8_t m = f8();
          s.clock += 5;
          if (m == 0x03 || m == 0x07) {
            const uint8_t base = f8(), by = f8();
            a = long_(coded(base, 2)) + uint32_t(m == 3 ? int32_t(int8_t(get(coded(by, 0), 0))) : int32_t(int16_t(get(coded(by, 1), 1)))), s.clock += 3;
          } else if (m == 0x13) {
            const uint32_t by = f16();
            a = s.pc + uint32_t(int32_t(int16_t(by))), s.clock += 3;
          } else {
            a = long_(coded(m & 0xFC, 2));
            if (m & 1) a += uint32_t(int32_t(int16_t(f16())));
          }
          break;
        }
        case 4: case 5: {
          const uint8_t m = f8();
          const int r = coded(m & 0xFC, 2);
          const uint32_t by = (m & 3) == 3 ? 0u : 1u << (m & 3);
          s.clock += 3;
          if (op & 1) a = long_(r), long_(r, a + by);
          else a = long_(r) - by, long_(r, a);
          break;
        }
        case 7: {
          const uint8_t c = f8();
          ++s.clock;
          return ofRegister(sz, coded(c, sz));
        }
        default: s.lost = true; return;
      }
    }
    if (sz == 3) into(a, op < 0xB8);
    else ofMemory(sz, a, op);
  }

  void software(int n) {
    s.clock += 16;
    if (n == 1) {
      asked(s.reg[0x31] & 31);
    } else if (n >= 3 && n <= 6) {
      vector(n - 3);
      entered(false, true);
    } else {
      s.lost = true;
    }
  }

  void plain(uint8_t op) {
    const int r = op & 7;
    switch (op >> 3) {
      case 0x20 >> 3: set(r8(r), f8(), 0), s.clock += 2; return;
      case 0x28 >> 3: push(get(r32(r), 1), 2), s.clock += 3; return;
      case 0x30 >> 3: set(r32(r), f16(), 1), s.clock += 3; return;
      case 0x38 >> 3: push(long_(r32(r)), 4), s.clock += 5; return;
      case 0x40 >> 3: put(r32(r), f32(), 2), s.clock += 5; return;
      case 0x48 >> 3: set(r32(r), pop(2), 1), s.clock += 4; return;
      case 0x58 >> 3: { const uint32_t v = pop(4); put(r32(r), v, 2), s.clock += 6; return; }
      case 0x60 >> 3: case 0x68 >> 3: {
        const uint32_t by = uint32_t(int32_t(int8_t(f8())));
        s.clock += 4;
        if (test(op & 15)) s.clock += 4, hop(s.pc + by);
        return;
      }
      case 0x70 >> 3: case 0x78 >> 3: {
        const uint32_t by = uint32_t(int32_t(int16_t(f16())));
        s.clock += 4;
        if (test(op & 15)) s.clock += 4, hop(s.pc + by);
        return;
      }
      default: break;
    }
    switch (op) {
      case 0x00: s.clock += 2; break;
      case 0x01: case 0x04: s.clock += 4; break;
      case 0x02: push(s.sr, 2), s.clock += 4; break;
      case 0x03: s.sr = uint16_t(pop(2)), s.stirred = true, s.clock += 6; break;
      case 0x05: s.halt = true, s.stirred = true, s.clock += 8; break;
      case 0x06: s.sr = uint16_t((s.sr & 0x8FFF) | (f8() & 7) << 12), s.stirred = true, s.clock += 5; break;
      case 0x07: s.sr = uint16_t(pop(2)), s.pc = pop(4) & 0xFFFFFF, s.stirred = true, s.clock += 12, returned(); break;
      case 0x08: { const uint8_t to = f8(); wm(to, f8(), 0), s.clock += 5; break; }
      case 0x09: push(f8(), 1), s.clock += 4; break;
      case 0x0A: { const uint8_t to = f8(); wm(to, f16(), 1), s.clock += 6; break; }
      case 0x0B: push(f16(), 2), s.clock += 5; break;
      case 0x0C: s.sr = uint16_t((s.sr & ~0x0300) | ((s.sr + 0x0100) & 0x0300)), s.clock += 2; break;
      case 0x0D: s.sr = uint16_t((s.sr & ~0x0300) | ((s.sr - 0x0100) & 0x0300)), s.clock += 2; break;
      case 0x0E: s.pc = pop(4) & 0xFFFFFF, s.clock += 9, returned(); break;
      case 0x0F: {
        const uint32_t by = uint32_t(int32_t(int16_t(f16())));
        s.pc = pop(4) & 0xFFFFFF, long_(kSP, long_(kSP) + by), s.clock += 9, returned();
        break;
      }
      case 0x10: flags(fH | fN | fC, 0), s.clock += 2; break;
      case 0x11: flags(fH | fN, fC), s.clock += 2; break;
      case 0x12: flags(fN | fC, has(fC) ? 0 : fC), s.clock += 2; break;
      case 0x13: flags(fN | fC, has(fZ) ? 0 : fC), s.clock += 2; break;
      case 0x14: push(s.reg[bank()], 1), s.clock += 3; break;
      case 0x15: s.reg[bank()] = uint8_t(pop(1)), s.clock += 4; break;
      case 0x16: { const uint8_t f = uint8_t(s.sr); s.sr = uint16_t((s.sr & 0xFF00) | s.other), s.other = f, s.clock += 2; break; }
      case 0x17: s.sr = uint16_t((s.sr & ~0x0300) | (f8() & 3) << 8), s.clock += 2; break;
      case 0x18: push(uint8_t(s.sr), 1), s.clock += 3; break;
      case 0x19: s.sr = uint16_t((s.sr & 0xFF00) | pop(1)), s.clock += 4; break;
      case 0x1A: { const uint32_t to = f16(); s.clock += 7, jump(to); break; }
      case 0x1B: { const uint32_t to = f24(); s.clock += 7, jump(to); break; }
      case 0x1C: { const uint32_t to = f16(); s.clock += 12, callTo(to); break; }
      case 0x1D: { const uint32_t to = f24(); s.clock += 12, callTo(to); break; }
      case 0x1E: { const uint32_t by = uint32_t(int32_t(int16_t(f16()))); s.clock += 12, callTo(s.pc + by); break; }
      default: s.lost = true;
    }
  }

  // What is read from memory at `a`, 8, 16 or 32 bits of it.
  void ofMemory(int sz, uint32_t a, uint8_t first) {
    const uint8_t x = f8();
    const int r = x & 7;
    if (x >= 0x80) {
      const int what = (x >> 4) & 7, at = rOf(r, sz);
      if (x & 8) {
        const uint32_t v = alu(what, rm(a, sz), get(at, sz), sz);
        if (what != 7) wm(a, v, sz);
        s.clock += sz == 2 ? 10 : 6;
      } else {
        const uint32_t v = alu(what, get(at, sz), rm(a, sz), sz);
        if (what != 7) set(at, v, sz);
        s.clock += sz == 2 ? 6 : 4;
      }
      return;
    }
    if ((x & 0xF8) == 0x20) {
      put(rOf(r, sz), rm(a, sz), sz), s.clock += sz == 2 ? 6 : 4;
      return;
    }
    if (sz == 2) { s.lost = true; return; }
    if (x >= 0x78) {
      wm(a, shift(r, rm(a, sz), 1, sz), sz), s.clock += 6;
    } else if (x >= 0x60 && x < 0x70) {
      wm(a, step(rm(a, sz), r ? uint32_t(r) : 8u, x & 8, sz), sz), s.clock += 6;
    } else if (x >= 0x40 && x < 0x60) {
      const int at = sz ? r32(r) : r32(r >> 1);
      const uint32_t v = rm(a, sz);
      if (x < 0x50) multiply(at, v, sz, x & 8), s.clock += sz ? 26 : 18;
      else divide(at, v, sz, x & 8), s.clock += sz ? 30 : 22;
    } else if (x >= 0x38 && x < 0x40) {
      const uint32_t v = immediate(sz), now = alu(r, rm(a, sz), v, sz);
      if (r != 7) wm(a, now, sz);
      s.clock += 7;
    } else if (x >= 0x30 && x < 0x38) {
      const uint32_t v = rm(a, sz);
      wm(a, get(rOf(r, sz), sz), sz), set(rOf(r, sz), v, sz), s.clock += 6;
    } else if (x == 0x04) {
      push(rm(a, sz), 1 << sz), s.clock += 7;
    } else if ((x == 0x06 || x == 0x07) && !sz) {
      // The two halves of the byte there and the lower one of A go round.
      const uint32_t v = rm(a, 0), was = s.reg[bank()];
      if (x == 0x06) s.reg[bank()] = uint8_t((was & 0xF0) | v >> 4), wm(a, (v << 4 | (was & 15)) & 0xFF, 0);
      else s.reg[bank()] = uint8_t((was & 0xF0) | (v & 15)), wm(a, (v >> 4 | was << 4) & 0xFF, 0);
      const uint8_t now = s.reg[bank()];
      flags(uint8_t(~fC), uint8_t(sz_(now, 0) | even(now))), s.clock += 12;
    } else if (x >= 0x10 && x < 0x18 && first < 0xA0) {
      block(sz, first & 7, x);
    } else if (x == 0x19) {
      const uint32_t to = f16();
      wm(to, rm(a, sz), sz), s.clock += 8;
    } else {
      s.lost = true;
    }
  }

  // Copies (10 to 13) or looks for A or WA (14 to 17), one step or all of them, upwards or down.
  void block(int sz, int r, uint8_t x) {
    const int from = r32(r), to = r32(r - 1), left = bank() + 4;
    const uint32_t by = x & 2 ? uint32_t(-(1 << sz)) : 1u << sz;
    do {
      const uint32_t v = rm(long_(from), sz);
      long_(from, long_(from) + by);
      const uint32_t n = (get(left, 1) - 1) & 0xFFFF;
      set(left, n, 1);
      if (x < 0x14) {
        wm(long_(to), v, sz);
        long_(to, long_(to) + by);
        flags(fH | fV | fN, n ? fV : 0), s.clock += 7;
        if (!n) break;
      } else {
        const bool c = has(fC);
        alu(7, get(bank(), sz), v, sz);
        flags(fV | fC, uint8_t((n ? fV : 0) | (c ? fC : 0))), s.clock += 7;
        if (!n || has(fZ)) break;
      }
      if (s.clock >= next()) {
        // (Long ones let the others have their turn: the same instruction goes on afterwards.)
        if (x & 1) { s.pc -= 2; return; }
      }
    } while (x & 1);
  }

  // What is done to the place `a` itself.
  void into(uint32_t a, bool plainPlace) {
    const uint8_t x = f8();
    const int r = x & 7;
    a &= 0xFFFFFF;
    if (x >= 0xF0) {
      if (!plainPlace) { s.lost = true; return; }
      s.clock += 6;
      if (test(x & 15)) s.pc = pop(4) & 0xFFFFFF, s.clock += 6, returned();
    } else if (x >= 0xE0) {
      s.clock += 6;
      if (test(x & 15)) s.clock += 6, callTo(a);
    } else if (x >= 0xD0) {
      s.clock += 4;
      if (test(x & 15)) s.clock += 3, jump(a);
    } else if (x >= 0x80) {
      const uint32_t v = rm(a, 0), bit = 1u << r;
      s.clock += 8;
      switch ((x >> 3) & 15) {
        case 0: case 1: case 2: case 3: carry((x >> 3) & 3, v & bit); break;
        case 4: wm(a, has(fC) ? v | bit : v & ~bit, 0); break;
        case 5: flags(fZ | fH | fN, uint8_t((v & bit ? 0 : fZ) | fH)), wm(a, v | bit, 0); break;
        case 6: wm(a, v & ~bit, 0); break;
        case 7: wm(a, v | bit, 0); break;
        case 8: wm(a, v ^ bit, 0); break;
        default: flags(fZ | fH | fN, uint8_t((v & bit ? 0 : fZ) | fH));
      }
    } else if ((x & 0xF8) == 0x40) {
      wm(a, get(r8(r), 0), 0), s.clock += 4;
    } else if ((x & 0xF8) == 0x50) {
      wm(a, get(r32(r), 1), 1), s.clock += 4;
    } else if ((x & 0xF8) == 0x60) {
      wm(a, long_(r32(r)), 2), s.clock += 6;
    } else if ((x & 0xF8) == 0x20) {
      set(r32(r), a, 1), s.clock += 4;
    } else if ((x & 0xF8) == 0x30) {
      put(r32(r), a, 2), s.clock += 4;
    } else if (x >= 0x28 && x <= 0x2C) {
      const uint32_t v = rm(a, 0), bit = 1u << (s.reg[bank()] & 7);
      s.clock += 8;
      if (x < 0x2C) carry(x & 3, v & bit);
      else wm(a, has(fC) ? v | bit : v & ~bit, 0);
    } else {
      switch (x) {
        case 0x00: wm(a, f8(), 0), s.clock += 5; break;
        case 0x02: wm(a, f16(), 1), s.clock += 6; break;
        case 0x04: wm(a, pop(1), 0), s.clock += 6; break;
        case 0x06: wm(a, pop(2), 1), s.clock += 6; break;
        case 0x14: { const uint32_t from = f16(); wm(a, rm(from, 0), 0), s.clock += 8; break; }
        case 0x16: { const uint32_t from = f16(); wm(a, rm(from, 1), 1), s.clock += 8; break; }
        default: s.lost = true;
      }
    }
  }

  // The copier's own registers: from, to (32 bits), how many (16), how (8).
  void control(int code, int at, int sz, bool out_) {
    uint8_t* p = nullptr;
    const int c = (code >> 2) & 3;
    if (sz == 2 && code < 0x20) p = reinterpret_cast<uint8_t*>(code < 0x10 ? &s.from[c] : &s.to[c]);
    else if (sz == 1 && code >= 0x20 && code < 0x30 && !(code & 3)) p = reinterpret_cast<uint8_t*>(&s.left[c]);
    else if (sz == 0 && code >= 0x20 && code < 0x30 && (code & 3) == 2) p = &s.how[c];
    s.clock += 8;
    if (!p) return;
    if (out_) std::memcpy(p, s.reg + at, size_t(1) << sz);
    else std::memcpy(s.reg + at, p, size_t(1) << sz);
  }

  // What is done with a register, whichever it is (`at`).
  void ofRegister(int sz, int at) {
    const uint8_t x = f8();
    const int r = x & 7;
    const int dear = sz == 2 ? 7 : 4;
    if (x >= 0xE8 && x < 0xF0) {
      const int by = f8() & 15;
      set(at, shift(r, get(at, sz), by ? by : 16, sz), sz), s.clock += (sz == 2 ? 8 : 6) + 2 * (by ? by : 16);
      return;
    }
    if (x >= 0xF8) {
      const int by = s.reg[bank()] & 15;
      set(at, shift(r, get(at, sz), by ? by : 16, sz), sz), s.clock += (sz == 2 ? 8 : 6) + 2 * (by ? by : 16);
      return;
    }
    if (x >= 0xC8 && x < 0xD0) {
      const uint32_t v = immediate(sz), now = alu(r, get(at, sz), v, sz);
      if (r != 7) put(at, now, sz);
      s.clock += dear;
      return;
    }
    if (x >= 0xD8 && x < 0xE0) {
      alu(7, get(at, sz), uint32_t(r), sz), s.clock += 4;
      return;
    }
    if (x >= 0x80 && !(x & 8)) {
      const int what = (x >> 4) & 7, mine = rOf(r, sz);
      const uint32_t v = alu(what, get(mine, sz), get(at, sz), sz);
      if (what != 7) put(mine, v, sz);
      s.clock += dear;
      return;
    }
    if (x >= 0x80) {
      const int mine = rOf(r, sz);
      s.clock += 4;
      switch (x >> 4) {
        case 8: put(mine, get(at, sz), sz); return;
        case 9: put(at, get(mine, sz), sz); return;
        case 0xA: put(at, uint32_t(r), sz); return;
        case 0xB: { const uint32_t v = get(mine, sz); set(mine, get(at, sz), sz), set(at, v, sz); return; }
        default: s.lost = true; return;
      }
    }
    if (x >= 0x70) {
      if (sz == 2) { s.lost = true; return; }
      set(at, test(x & 15), sz), s.clock += 6;
      return;
    }
    if (x >= 0x60) {
      const uint32_t by = r ? uint32_t(r) : 8u;
      if (!sz) set(at, step(get(at, 0), by, x & 8, 0), 0);
      else set(at, x & 8 ? get(at, sz) - by : get(at, sz) + by, sz);
      s.clock += 4;
      return;
    }
    if (x >= 0x40) {
      if (sz == 2) { s.lost = true; return; }
      const int mine = sz ? r32(r) : r32(r >> 1);
      const uint32_t v = get(at, sz);
      if (x < 0x50) multiply(mine, v, sz, x & 8), s.clock += sz ? 26 : 18;
      else divide(mine, v, sz, x & 8), s.clock += sz ? 30 : 22;
      return;
    }
    const int wide = at & ~((2 << sz) - 1);  // (where the register twice as wide lies)
    switch (x) {
      case 0x03: put(at, immediate(sz), sz), s.clock += sz == 2 ? 6 : 4; return;
      case 0x04: push(get(at, sz), 1 << sz), s.clock += 6; return;
      case 0x05: { const uint32_t v = pop(1 << sz); put(at, v, sz), s.clock += 6; return; }
      case 0x06: set(at, ~get(at, sz), sz), flags(0, fH | fN), s.clock += 4; return;
      case 0x07: set(at, alu(2, 0, get(at, sz), sz), sz), s.clock += 5; return;
      case 0x08: case 0x09: multiply(wide, immediate(sz), sz, x & 1), s.clock += sz ? 26 : 18; return;
      case 0x0A: case 0x0B: divide(wide, immediate(sz), sz, x & 1), s.clock += sz ? 30 : 22; return;
      case 0x0C: {
        const uint32_t by = uint32_t(int32_t(int16_t(f16())));
        push(long_(at), 4), long_(at, long_(kSP)), long_(kSP, long_(kSP) + by), s.clock += 10;
        return;
      }
      case 0x0D: long_(kSP, long_(at)), long_(at, pop(4)), s.clock += 8; return;
      case 0x0E: case 0x0F: {
        const uint32_t v = get(at, 1);
        flags(fV, v ? 0 : fV);
        if (v) {
          int n = x == 0x0E ? 0 : 15;
          while (!(v >> n & 1)) n += x == 0x0E ? 1 : -1;
          s.reg[bank()] = uint8_t(n);
        }
        s.clock += 4;
        return;
      }
      case 0x10: {
        const uint32_t v = get(at, 0);
        uint32_t by = 0;
        const bool c = has(fC) || v > 0x99;
        if (c) by |= 0x60;
        if (has(fH) || (v & 15) > 9) by |= 6;
        const uint32_t now = (has(fN) ? v - by : v + by) & 0xFF;
        set(at, now, 0);
        flags(uint8_t(~fN), uint8_t(sz_(now, 0) | even(now) | ((v ^ now) & 0x10) | (c ? fC : 0))), s.clock += 6;
        return;
      }
      case 0x12: set(at, sz == 2 ? get(at, 1) : get(at, 0), sz), s.clock += 4; return;
      case 0x13: set(at, sz == 2 ? uint32_t(int32_t(int16_t(get(at, 1)))) : uint32_t(int32_t(int8_t(get(at, 0)))), sz), s.clock += 5; return;
      case 0x14: set(at, get(at, sz) + (get(at, sz) & 1), sz), s.clock += 4; return;
      case 0x16: {
        const uint32_t v = get(at, 1);
        uint32_t now = 0;
        for (int i = 0; i < 16; ++i) now |= (v >> i & 1) << (15 - i);
        set(at, now, 1), s.clock += 4;
        return;
      }
      case 0x19: {
        // Adds the product of what XDE and XHL point at.
        const int de = bank() + 8, hl = bank() + 12;
        const uint32_t a = long_(wide), by = uint32_t(int32_t(int16_t(rm(long_(de), 1))) * int32_t(int16_t(rm(long_(hl), 1)))), now = a + by;
        set(wide, now, 2), long_(hl, long_(hl) - 2);
        flags(fS | fZ | fV, uint8_t(sz_(now, 2) | ((~(a ^ by) & (a ^ now) & 0x80000000u) ? fV : 0))), s.clock += 31;
        return;
      }
      case 0x1C: {
        const uint32_t by = uint32_t(int32_t(int8_t(f8()))), n = (get(at, sz) - 1) & maskOf(sz);
        set(at, n, sz), s.clock += 7;
        if (n) s.pc = (s.pc + by) & 0xFFFFFF, s.clock += 4;
        return;
      }
      case 0x20: case 0x21: case 0x22: case 0x23: carry(x & 3, get(at, sz) >> (f8() & 15) & 1), s.clock += 4; return;
      case 0x28: case 0x29: case 0x2A: case 0x2B: carry(x & 3, get(at, sz) >> (s.reg[bank()] & 15) & 1), s.clock += 4; return;
      case 0x24: case 0x2C: {
        const uint32_t bit = 1u << ((x == 0x24 ? f8() : s.reg[bank()]) & 15);
        set(at, has(fC) ? get(at, sz) | bit : get(at, sz) & ~bit, sz), s.clock += 4;
        return;
      }
      case 0x2E: control(f8(), at, sz, true); return;
      case 0x2F: control(f8(), at, sz, false); return;
      case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: {
        const uint32_t bit = 1u << (f8() & 15), v = get(at, sz);
        s.clock += 4;
        if (x >= 0x33) flags(fZ | fH | fN, uint8_t((v & bit ? 0 : fZ) | fH));
        if (x != 0x33) set(at, x == 0x30 ? v & ~bit : x == 0x32 ? v ^ bit : v | bit, sz);
        return;
      }
      case 0x38: case 0x39: case 0x3A: case 0x3C: case 0x3D: case 0x3E: {
        // Round and round within a power of two: the number behind it is that power less the step.
        const uint32_t by = 1u << (x & 3), less = f16(), whole = less + by, v = get(at, 1);
        if (x < 0x3C) set(at, whole && (v % whole) == less ? v - less : v + by, 1);
        else set(at, whole && (v % whole) == 0 ? v + less : v - by, 1);
        s.clock += 8;
        return;
      }
      default: s.lost = true;
    }
  }
};

uint8_t ZHost::get(uint16_t a) { return g.zRead(a); }
void ZHost::put(uint16_t a, uint8_t v) { g.zWrite(a, v); }
void ZHost::out(uint8_t, uint8_t) { g.s.zIrq = false; }
void ZHost::push(uint16_t v) {
  auto& z = g.s.z;
  z.sp = uint16_t(z.sp - 2);
  put(uint16_t(z.sp + 1), uint8_t(v >> 8)), put(z.sp, uint8_t(v));
}
void ZHost::registersTo(uint8_t* r) const {
  const auto& z = g.s.z;
  r[0] = z.a, r[1] = z.f, r[2] = z.b, r[3] = z.c, r[4] = z.d, r[5] = z.e, r[6] = z.h, r[7] = z.l;
}
bool ZHost::interrupt() const { return g.s.zIrq; }
bool ZHost::strike() { return g.s.zNmi ? g.s.zNmi = false, true : false; }
// A set: where the instruments' list lies (2 bytes), two bytes, 2 more, how many instruments and which, then its songs: where
// each lies (4 bytes), how many instruments it plays and which of the set's; nothing at the end. A song begins with its number.
void Pocket::library() {
  const auto& b = *rom_;
  constexpr int kAny = -1;
  auto is = [&](size_t at, std::initializer_list<int> what) {
    if (at + what.size() > b.size()) return false;
    for (const int v : what) {
      if (v != kAny && b[at] != v) return false;
      ++at;
    }
    return true;
  };
  auto word = [&](size_t at) { return at + 4 <= b.size() ? b[at] | b[at + 1] << 8 | uint32_t(b[at + 2]) << 16 | uint32_t(b[at + 3]) << 24 : 0; };
  auto lies = [&](uint32_t a) { return (a >= 0x200000 && a < 0x400000) || (a >= 0x800000 && a < 0xA00000) ? cartridgeAt(a) : SIZE_MAX; };
  auto address = [&](size_t at) { return uint32_t(at < 0x200000 ? at + 0x200000 : at + 0x600000); };
  std::vector<size_t> loads, pushes, couriers;
  for (size_t i = 0x40; i + 64 < b.size(); ++i) {
    if (b[i] == 0x28 && b[i + 1] == 0x3C) {
      if (is(i, {0x28, 0x3C, 0x1E, kAny, kAny, 0x6F})) pushes.push_back(i);
      else if (is(i, {0x28, 0x3C, 0xC2, kAny, kAny, kAny, 0x20, 0xC2, kAny, kAny, kAny, 0xF8})) couriers.push_back(i);
    } else if (b[i] == 0x39 && is(i, {0x39, 0x3A, 0x3B, 0x3C, 0x3D})) {
      loads.push_back(i);
    }
  }
  // (They lie next to each other.)
  auto nearest = [](const std::vector<size_t>& in, size_t to) {
    size_t best = SIZE_MAX;
    for (const size_t at : in) if ((at < to ? to - at : at - to) < 0x400 && (best == SIZE_MAX || (at < to ? to - at : at - to) < (best < to ? to - best : best - to))) best = at;
    return best;
  };
  for (const size_t i : loads) {
    const size_t push = nearest(pushes, i), courier = nearest(couriers, i);
    if (push == SIZE_MAX || courier == SIZE_MAX) continue;
    // The place of the list, and that it is one: XHL = it, + 4 * XWA; the set; nothing there = no set.
    bool wide = b[i + 5] != 0x43 && b[i + 5] != 0x38;
    size_t t = i + 5;
    while (t < i + 0x120 && !is(t, {0x43, kAny, kAny, kAny, kAny, 0xE8, 0x80, 0xE8, 0x80, 0xE8, 0x83, 0xA3, 0x23, 0xEB, 0xCF})) ++t;
    if (t == i + 0x120) continue;
    const uint32_t sets = word(t + 1);
    std::vector<uint8_t> songs;
    std::set<size_t> seen;
    for (size_t k = 0, at = lies(sets); at < b.size() && k < 128; ++k, at += 4) {
      size_t p = lies(word(at));
      if (p < 0x40 || p + 8 > b.size()) break;
      p += 7 + size_t(b[p + 6]) * (wide ? 2 : 1);
      std::vector<std::pair<size_t, uint8_t>> of;
      bool good = false;
      while (p + 5 <= b.size() && of.size() < 120) {
        if (!word(p)) { good = true; break; }
        const size_t song = lies(word(p));
        const int voices = b[p + 4];
        if (song < 0x40 || song + 2 > b.size() || voices < 1 || voices > 16) break;
        of.push_back({song, uint8_t(voices)}), p += 5 + size_t(voices);
      }
      if (!good) break;
      songs.resize((k + 1) * 256);
      for (const auto& [song, voices] : of) if (seen.insert(song).second) songs[k * 256 + b[song]] = voices;
    }
    if (seen.size() <= size_t(std::count_if(library_.songs.begin(), library_.songs.end(), [](uint8_t v) { return v; }))) continue;
    // Z80 off, its program brought over, Z80 on, a moment's wait.
    uint32_t start = 0;
    for (size_t k = push; k > 0x40 && push - k < 0x200 && !start; --k) if (is(k, {0x0A, 0xB8, 0xAA, 0xAA, 0x00, 0x1D, kAny, kAny, kAny, 0x0A, 0xB8, 0x55, 0x55, 0x00})) start = address(k);
    library_ = {address(i), address(push), address(courier), start, sets, std::move(songs)};
  }
}

bool Pocket::mailbox(Mailbox& out) const {
  if (!library_.load || !s.zOn) return false;
  out.place = library_.load, out.list = library_.sets, out.voices = library_.songs, out.player = library_.courier;
  return true;
}

void Pocket::order(uint32_t place, int number) {
  if (place != library_.load) return;
  uint8_t r[8] = {};
  const uint64_t most = uint64_t(kClock);
  auto pictures = [&](int n) {
    const uint8_t none[8] = {};
    for (int i = 0; i < n; ++i) {
      const uint64_t next = s.clock + kLines * kLine;
      if (!call(library_.courier, none, 0, most)) return false;
      if (s.clock < next) run(next, nullptr);
    }
    return true;
  };
  // A fresh start for the sound program (not every game has made it yet by then), and what still sounds is told to stop.
  if (library_.start && !call(library_.start, r, 0, most)) return;
  if (!pictures(2)) return;
  r[0] = 0x86, r[5] = 0x80;
  if (!call(library_.push, r, 0, most) || !pictures(4)) return;
  r[5] = 0, r[0] = uint8_t(number >> 8);  // (A; 5 = W)
  if (!call(library_.load, r, 0, most)) return;
  r[0] = uint8_t(number);
  call(library_.push, r, 0, most);
}

bool ZHost::z80Still() const { return g.zWatch_ && g.still_; }
void ZHost::lines() {
  auto& z = g.s.z;
  while (z.clock >= z.line0 + kZ80Line) z.line0 += kZ80Line;
}

// What the program hands to the function `where` in a register right before calling it, or writes to the place in memory.
std::vector<int> Pocket::handed(uint32_t where, int in) const {
  std::vector<int> all;
  const auto& b = *rom_;
  if (zWatch_) {
    const uint8_t* p = s.ram + 0x3000;
    if (in < 0) {
      if (auto k = told_.find(uint16_t(where)); k != told_.end() && k->second.size() <= 64) all.assign(k->second.begin(), k->second.end());
      for (size_t i = 0; i + 5 <= 0x1000; ++i) if (p[i] == 0x3E && p[i + 2] == 0x32 && uint32_t(p[i + 3] | p[i + 4] << 8) == where) all.push_back(p[i + 1]);
    } else if (in < 8) {
      static const uint8_t load[8] = {0x3E, 0, 0x06, 0x0E, 0x16, 0x1E, 0x26, 0x2E};
      for (size_t i = 2; i + 3 <= 0x1000; ++i) if (load[in] && p[i - 2] == load[in] && p[i] == 0xCD && uint32_t(p[i + 1] | p[i + 2] << 8) == where) all.push_back(p[i - 1]);
    }
  } else if (in < 0) {
    // LD (place),#n, a byte or two of it; LD A,#n ; LD (place),A.
    for (size_t i = 0x40; i + 6 <= b.size(); ++i) {
      if (b[i] != 0xF1 && b[i] != 0xF2) continue;
      const size_t n = b[i] == 0xF1 ? 3 : 4;
      if (uint32_t(b[i + 1] | b[i + 2] << 8) != where || (n == 4 && b[i + 3])) continue;
      if (b[i + n] == 0x00 || (b[i + n] == 0x02 && i + n + 2 < b.size() && !b[i + n + 2])) all.push_back(b[i + n + 1]);
      else if (b[i + n] == 0x41 && b[i - 2] == 0x21) all.push_back(b[i - 1]);
    }
  } else if (in < 7) {
    static const int byte[] = {1, 3, 5, 7, 1, 0, 2}, word[] = {0, 1, 2, 3, 0, -1, -1};
    const uint8_t b8 = uint8_t(byte[in]);
    const int w = word[in];
    for (auto it = std::lower_bound(sites_.begin(), sites_.end(), std::make_pair(where, 0u)); it != sites_.end() && it->first == where; ++it) {
      const uint32_t site = it->second;
      for (uint32_t back = 2; back <= 14 && back + 0x40 <= site; ++back) {
        const uint8_t* p = &b[site - back];
        if (in == 4) {
          // On the stack: pushed as it is, or out of a register that just got it.
          if (p[0] == 0x09 || (p[0] == 0x0B && back >= 3 && !p[2])) { all.push_back(p[1]); break; }
          const int then = p[0] == 0x21 ? 2 : (p[0] & 0xF8) == 0x30 && back >= 4 && !p[2] ? 3 : (p[0] & 0xF8) == 0xD8 && (p[1] & 0xF8) == 0xA8 ? 2 : 0;
          if (then && back > uint32_t(then) && (p[then] == 0x14 || p[then] == (0x28 | (p[0] & 7)) || p[then] == (0x38 | (p[0] & 7)))) { all.push_back(p[0] >= 0xD8 ? p[1] & 7 : p[1]); break; }
          continue;
        }
        if (p[0] == (0x20 | b8)) { all.push_back(p[1]); break; }
        if (p[0] == (0xC8 | b8) && (p[1] & 0xF8) == 0xA8) { all.push_back(p[1] & 7); break; }
        if (w >= 0 && (p[0] == (0xD8 | w) || p[0] == (0xE8 | w)) && (p[1] & 0xF8) == 0xA8) { all.push_back(p[1] & 7); break; }
        if (w >= 0 && back >= 3 && p[0] == (0x30 | w) && !p[2]) { all.push_back(p[1]); break; }
        if (w >= 0 && back >= 5 && p[0] == (0x40 | w) && !p[2] && !p[3] && !p[4]) { all.push_back(p[1]); break; }
      }
    }
  }
  std::sort(all.begin(), all.end());
  all.erase(std::unique(all.begin(), all.end()), all.end());
  return all;
}

} // namespace

std::unique_ptr<ChipMachine> neoGeoPocket(std::shared_ptr<const std::vector<uint8_t>> rom, int mode) {
  if (!rom || rom->size() < 0x1000 || rom->size() > (4 << 20)) return nullptr;
  return std::make_unique<Pocket>(std::move(rom), mode);
}
int neoGeoPocketMode(const ChipMachine& m) { return static_cast<const Pocket&>(m).mode(); }

} // namespace gamemusic
