// An MSX (2) with a cartridge, without picture and sound, for watching what a game does with its sound chips (watch.h): the
// Z80, the machine's slots, the video chip's interrupts and its first 16 KB, the AY-3-8910 every MSX has and Konami's SCC
// in the cartridge.
//
// No system ROM is needed: the few functions of it that games call are done here (`bios`). Each entry of the "ROM" the game
// sees is an OUT to a port no MSX has, followed by RET; only the interrupt's way through its hooks is a real program.
//
// The writes the search sees: 0 to 15 the AY's registers, 0x100 to 0x1FF the SCC's (its place in 9800 to 98FF), 0xE00 and
// 0xF00 a note (its pitch's two halves; the lower one's place names the voice: 0 to 2 the AY's, 3 to 7 the SCC's).
#include "boardcore.h"

namespace gamemusic {

namespace {

constexpr uint16_t kRest = 0xFFFC;  // (behind the system's own memory: no program runs there)
constexpr uint64_t kLine = 228, kLines = 262;
constexpr double kClock = 3579545.0;
constexpr uint8_t kTrap = 0x2E;     // the port no MSX has
constexpr uint32_t kSlotRom = 0xFFD, kSlotRam = 0xFFF, kSlotNone = 0xFFE;

enum class Banks : uint8_t { None, Konami, Scc, Ascii8, Ascii16, RType };

struct MsxCore {
  uint8_t a, f, b, c, d, e, h, l;
  uint8_t a2, f2, b2, c2, d2, e2, h2, l2;
  uint16_t ix, iy, pc, sp;
  uint8_t i, r, im;
  bool iff1, iff2, halt, lost;
  uint8_t soon;
  uint64_t clock, line0;
  uint16_t line;
  uint8_t slots;          // port A8: which slot each quarter of the memory shows
  uint8_t bank[4];        // of the cartridge, 8 KB each from 4000 on
  uint8_t mapper[4];      // ports FC to FF: which quarter of the RAM
  uint8_t row;            // port AA: the row of keys asked for
  uint8_t vdp[64], status, lineStatus, first, buffer;
  bool latch;
  uint16_t place;         // in the picture's memory
  uint8_t key, pad;       // what is pressed (row << 4 | bit, 0xFF: nothing); the joystick's buttons
  uint8_t typed;          // a key the system has read and nobody has asked for
  uint8_t ay[16], reg;
  uint8_t scc[0x100];
  Squares squares;
  uint64_t sccDirty;
  uint8_t sccWas[5];
  uint16_t sccPitch[5];
  uint8_t vram[0x4000];
};

class Msx final : public ChipMachine {
public:
  // Which ways the cartridge may change its banks, the likeliest first: by the places its program writes to.
  static std::vector<Banks> guesses(const std::vector<uint8_t>& b) {
    if (b.size() == 0x60000) return {Banks::RType};
    int konami = 0, scc = 0, ascii8 = 0, ascii16 = 0;
    for (size_t i = 0; i + 2 < b.size(); ++i) {
      if (b[i] != 0x32) continue;
      switch (b[i + 1] | b[i + 2] << 8) {
        case 0x9000: case 0xB000: ++scc; break;
        case 0x8000: case 0xA000: ++konami; break;
        case 0x6800: case 0x7800: ++ascii8; break;
        case 0x6000: case 0x7000: case 0x77FF: ++ascii16; break;
        default: break;
      }
    }
    std::vector<std::pair<int, Banks>> all{{ascii8 * 3 + ascii16, Banks::Ascii8}, {ascii16 * 2 + 1, Banks::Ascii16}, {konami * 2 + ascii16, Banks::Konami}, {scc * 2 + ascii16, Banks::Scc}};
    std::stable_sort(all.begin(), all.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
    std::vector<Banks> ways;
    for (const auto& w : all) ways.push_back(w.second);
    if (b.size() <= 0x10000) ways.insert(ways.begin() + (all[0].first > 3 ? 1 : 0), Banks::None);
    return ways;
  }

  // The game's first half minute with this kind of cartridge: how many different notes it plays.
  size_t liveliness() {
    std::vector<uint32_t> notes;
    uint8_t high = 0;
    for (int t = 1; t <= 100 && !s.lost; ++t) {
      run(uint64_t(t * 0.3 * kClock), nullptr);
      for (const auto& w : writes_) {
        if (w.where == 0xE00) high = w.value;
        else if (w.where >= 0xF00) notes.push_back(uint32_t(w.where & 15) << 16 | high << 8 | w.value);
      }
      writes_.clear();
      if (t % 20 == 0) std::sort(notes.begin(), notes.end()), notes.erase(std::unique(notes.begin(), notes.end()), notes.end());
      if (t % 20 == 0 && notes.size() > 24) break;
    }
    return s.lost ? 0 : notes.size();
  }

  Msx(std::shared_ptr<const std::vector<uint8_t>> rom, Banks kind) : rom_(std::move(rom)), kind_(kind) {
    const auto& b = *rom_;
    const size_t size = b.size();
    auto head = [&](size_t at) { return at + 16 <= size && b[at] == 'A' && b[at + 1] == 'B'; };
    auto word = [&](size_t at) { return size_t(b[at] | b[at + 1] << 8); };
    if (kind_ == Banks::None) {
      // Where a plain cartridge lies: its head has to come to 4000 or 8000.
      if (!head(0) && head(0x4000)) base_ = 0;
      else if (size <= 0x4000 && head(0) && ((word(2) >= 0x8000 && word(2) < 0xC000) || (!word(2) && word(8) >= 0x8000))) base_ = 0x8000;
    }
    makeRom();
    power();
  }

  // --- For the search ---
  void power() override {
    std::memset(static_cast<void*>(&s), 0, sizeof s);
    std::memset(ram, 0, sizeof ram);
    writes_.clear();
    s.sp = 0xF380, s.im = 1, s.a = s.f = 0xFF, s.iff1 = s.iff2 = true, s.key = 0xFF;
    s.vdp[1] = 0xE0, s.reg = 0, s.ay[7] = 0xB8;
    for (int i = 0; i < 4; ++i) s.mapper[i] = uint8_t(i), s.bank[i] = uint8_t(kind_ == Banks::Ascii8 || kind_ == Banks::Ascii16 ? (kind_ == Banks::Ascii16 ? i & 1 : 0) : i);
    if (kind_ == Banks::RType) s.bank[0] = 0x2E, s.bank[1] = 0x2F, s.bank[2] = 0, s.bank[3] = 1;
    // The system's memory: hooks that return at once, and what games look up there.
    std::memset(ram + 0xFD9A, 0xC9, 0xFFCA - 0xFD9A);
    auto put16 = [&](int at, int v) { ram[at] = uint8_t(v), ram[at + 1] = uint8_t(v >> 8); };
    static const uint8_t primitives[] = {0xD3, 0xA8, 0x5E, 0x18, 0x03, 0xD3, 0xA8, 0x73, 0x7A, 0xD3, 0xA8, 0xC9, 0xD3, 0xA8, 0x08, 0xCD, 0x98, 0xF3, 0x08, 0xF1, 0xD3, 0xA8, 0x08, 0xC9, 0xDD, 0xE9};
    std::memcpy(ram + 0xF380, primitives, sizeof primitives);
    ram[0xF37D] = 0xC9;
    ram[0xF3AE] = 39, ram[0xF3AF] = 29, ram[0xF3B0] = 29, ram[0xF3B1] = 24;
    static const uint16_t tables[] = {0, 0, 0x800, 0, 0, 0x1800, 0x2000, 0, 0x1B00, 0x3800, 0x1800, 0x2000, 0, 0x1B00, 0x3800, 0x800, 0, 0, 0x1B00, 0x3800};
    for (int i = 0; i < 20; ++i) put16(0xF3B3 + 2 * i, tables[i]);
    ram[0xF3DB] = 1, ram[0xF3E9] = 15, ram[0xF3EA] = 4, ram[0xF3EB] = 7;
    put16(0xF3F8, 0xFBF0), put16(0xF3FA, 0xFBF0);
    std::memset(ram + 0xFBDA, 0xFF, 22);
    put16(0xFC48, 0x8000), put16(0xFC4A, 0xF380);
    put16(0xF672, 0xF380), put16(0xF674, 0xF000);
    mode(0);
    // The cartridge begins: the one at 4000 first, or the one at 8000.
    s.slots = 0xF4;
    remap();
    uint16_t start = 0;
    for (const uint16_t at : {uint16_t(0x4000), uint16_t(0x8000)}) {
      if (at == 0x4000 && base_ == 0x8000) continue;
      s.slots = at == 0x4000 ? 0xF4 : 0xDC, remap();
      if (get(at) == 'A' && get(uint16_t(at + 1)) == 'B' && (start = uint16_t(get(uint16_t(at + 2)) | get(uint16_t(at + 3)) << 8))) break;
    }
    if (!start) {
      s.lost = true;
      return;
    }
    s.a = s.c = 1, push(0x0310), s.pc = start;
  }
  void run(uint64_t until, Watch* watch) override {
    if (watch) z80::run(*this, s, until, watch);
    else z80::run(*this, s, until, static_cast<Watch*>(nullptr));
  }
  uint64_t clock() const override { return s.clock; }
  double clocksASecond() const override { return kClock; }
  double clocksAFrame() const override { return double(kLine * kLines); }
  void keep(std::vector<uint8_t>& state) const override {
    state.resize(sizeof s + sizeof ram);
    std::memcpy(state.data(), &s, sizeof s), std::memcpy(state.data() + sizeof s, ram, sizeof ram);
  }
  void back(const std::vector<uint8_t>& state) override {
    if (state.size() == sizeof s + sizeof ram) std::memcpy(static_cast<void*>(&s), state.data(), sizeof s), std::memcpy(ram, state.data() + sizeof s, sizeof ram);
    writes_.clear();
    remap();
  }
  void rest() override {
    s.pc = kRest, s.iff1 = s.iff2 = true, s.halt = true, s.soon = 0;
    s.vdp[1] |= 0x20;
  }
  bool resting() const override { return s.pc == kRest; }
  void still(bool on) override { still_ = on; }
  void sit(int hands, int) override { hands_ = hands; }
  int hands() const override { return hands_; }
  bool call(uint32_t function, const uint8_t* r, uint64_t mapper, uint64_t most) override {
    const uint64_t was = mapperNow();
    s.a = r[0], s.f = r[1], s.b = r[2], s.c = r[3], s.d = r[4], s.e = r[5], s.h = r[6], s.l = r[7];
    mapperTo(mapper);
    s.halt = false;
    push(kRest);
    const uint16_t sp = s.sp;
    s.pc = uint16_t(function);
    const uint64_t until = s.clock + most;
    while (s.clock < until && !s.lost) {
      if (tracing) z80::run(*this, s, s.clock + 1, tracing);
      else z80::run(*this, s, s.clock + 1, static_cast<Watch*>(nullptr));
      if (s.pc == kRest && s.sp >= uint16_t(sp + 2)) {
        mapperTo(was);
        s.halt = true, s.iff1 = s.iff2 = true;
        return true;
      }
    }
    return false;
  }
  void poke(uint16_t address, uint8_t value) override { ram[address] = value; }
  uint8_t peek(uint16_t address) const override { return ram[address]; }
  int registers() const override { return 8; }
  std::vector<int> handed(uint32_t where, int in) const override {
    // Two bytes of address after "call" or "jump"; a place in memory follows "write A to".
    const auto& rom = *rom_;
    const uint8_t low = uint8_t(where), high = uint8_t(where >> 8);
    const size_t bank = where >> 16;
    const bool whole = kind_ == Banks::None || in < 0 || bank < 2 || (bank << 13) >= rom.size();
    static const uint8_t one[] = {0x3E, 0, 0x06, 0x0E, 0x16, 0x1E, 0x26, 0x2E}, two[] = {0, 0x01, 0x11, 0x21};
    std::vector<int> all;
    for (size_t i = 8; i + 3 < rom.size(); ++i) {
      const uint8_t op = rom[i];
      if (in < 0 ? !(op == 0x32 && rom[i + 1] == low && rom[i + 2] == high) : !((op == 0xCD || op == 0xC3) && rom[i + 1] == low && rom[i + 2] == high)) continue;
      if (!whole && i >> 14 != bank >> 1 && i >= 0x4000) continue;
      for (size_t back = 1; back <= (in < 0 ? 2u : 8u); ++back) {
        const uint8_t load = rom[i - back];
        if (back == 1) {
          if (load == 0xAF && in <= 0) { all.push_back(0); break; }
          continue;
        }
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
    const size_t bank = function >> 16, at = function & 0x1FFF, size = std::min<size_t>(32, 0x2000 - at);
    if (!banked(function) || (bank << 13 | at) + size > rom_->size()) return function;
    for (size_t b = 0; b < bank; ++b) if (!std::memcmp(&(*rom_)[b << 13 | at], &(*rom_)[bank << 13 | at], size)) return uint32_t(b << 16) | (function & 0xFFFF);
    return function;
  }
  std::vector<uint64_t> twins(uint32_t function, uint64_t mapper) override {
    std::vector<uint64_t> all;
    if (!banked(function)) return all;
    const uint32_t first = twin(function);
    const int window = int(((function & 0xFFFF) - 0x4000) >> 13);
    for (size_t b = 0; b < (rom_->size() >> 13) && b < 256; ++b) {
      if (b == function >> 16 || twin(uint32_t(b << 16) | (function & 0xFFFF)) != first) continue;
      all.push_back((mapper & ~(0xFFull << (8 * window))) | uint64_t(b) << (8 * window));
    }
    return all;
  }
  bool anywhere() const override { return true; }  // (4000 to BFFF is one piece, or four windows)
  uint8_t cartridge(uint32_t where) const override {
    if ((where >> 16) >= kSlotRom) return 0;
    return (*rom_)[((where >> 16) << 13 | (where & 0x1FFF)) % rom_->size()];
  }
  bool lost() const override { return s.lost; }
  std::vector<ChipWrite>& writes() override { return writes_; }
  bool chip(const ChipWrite& w) const override { return w.where < 0x200 || w.where >= 0xE00; }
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
    else if ((w.where & 0xF00) == 0x100) s.scc[w.where & 0xFF] = w.value;
  }
  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    for (int i = 0; i < 13; ++i) out.push_back({0, uint16_t(i), s.ay[i]});
    if (s.ay[8] & 16 || s.ay[9] & 16 || s.ay[10] & 16) out.push_back({0, 13, s.ay[13]});
    if (sccUsed()) for (int i = 0; i < 0x90; ++i) out.push_back({0, uint16_t(0x100 + i), s.scc[i]});
    return out;
  }
  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const override {
    bool scc = false;
    auto memory = [&](const ChipWrite& w, std::vector<uint8_t>& out) {
      if (w.where < 14) {
        out.insert(out.end(), {0xA0, uint8_t(w.where), w.value});
      } else if ((w.where & 0xF00) == 0x100) {
        const int at = w.where & 0xFF;
        scc = true;
        if (at < 0x80) out.insert(out.end(), {0xD2, 0, uint8_t(at), w.value});
        else if (at < 0xA0 && (at & 15) < 10) out.insert(out.end(), {0xD2, 1, uint8_t(at & 15), w.value});
        else if (at < 0xA0 && (at & 15) < 15) out.insert(out.end(), {0xD2, 2, uint8_t((at & 15) - 10), w.value});
        else if (at < 0xA0) out.insert(out.end(), {0xD2, 3, 0, w.value});
        else if (at >= 0xE0) out.insert(out.end(), {0xD2, 5, 0, w.value});
      }
      return true;
    };
    auto out = vgmOf(standing, writes, from, until, loop, kClock, 0x74, uint32_t(kClock / 2 + 0.5), 0xA0, memory);
    if (scc) put32At(out, 0x9C, uint32_t(kClock / 2 + 0.5));
    return out;
  }

  // --- For the processor ---
  static constexpr uint64_t kZ80Line = kLine;
  static constexpr uint16_t kZ80Rest = kRest;
  bool z80Still() const { return still_; }
  bool interrupt() const { return ((s.status & 0x80) && (s.vdp[1] & 0x20)) || ((s.lineStatus & 1) && (s.vdp[0] & 0x10)); }
  bool ramHere(uint16_t a) const { return slotOf(a) == 3; }
  uint16_t ramAt(uint16_t a) const { return uint16_t(s.mapper[a >> 14] << 14 | (a & 0x3FFF)); }
  uint32_t functionAt(uint16_t a) const {
    switch (slotOf(a)) {
      case 0: return kSlotRom << 16 | a;
      case 3: return kSlotRam << 16 | a;
      case 1: {
        const long at = romAt(a);
        return at < 0 ? kSlotNone << 16 | a : uint32_t(at >> 13) << 16 | a;
      }
      default: return kSlotNone << 16 | a;
    }
  }
  uint32_t cartridgeAt(uint16_t a) const { return functionAt(a); }
  bool soundAt(uint16_t a, uint8_t) const { return slotOf(a) == 1 && sccHere(a); }
  bool soundPort(uint8_t port) const { return port == 0xA0 || port == 0xA1 || (port == kTrap && s.pc == 0x95); }
  uint64_t timeOf(uint64_t clock) const { return clock; }
  void registersTo(uint8_t* r) const { r[0] = s.a, r[1] = s.f, r[2] = s.b, r[3] = s.c, r[4] = s.d, r[5] = s.e, r[6] = s.h, r[7] = s.l; }
  uint64_t mapperNow() const { return uint64_t(s.bank[0]) | uint64_t(s.bank[1]) << 8 | uint64_t(s.bank[2]) << 16 | uint64_t(s.bank[3]) << 24 | uint64_t(s.slots) << 32; }
  void push(uint16_t v) {
    s.sp = uint16_t(s.sp - 2);
    put(uint16_t(s.sp + 1), uint8_t(v >> 8)), put(s.sp, uint8_t(v));
  }
  uint8_t get(uint16_t a) const { return seen_[a >> 13][a & 0x1FFF]; }
  void put(uint16_t a, uint8_t v) {
    const int slot = slotOf(a);
    if (slot == 3) ram[ramAt(a)] = v;
    else if (slot == 1) toCartridge(a, v);
  }
  void lines() {
    while (s.clock >= s.line0 + kLine) {
      s.line0 += kLine;
      if (++s.line >= kLines) s.line = 0;
      const int height = s.vdp[9] & 0x80 ? 212 : 192;
      if (s.line == height) s.status |= 0x80, press();
      if (s.line < height && uint8_t(s.line + s.vdp[23]) == s.vdp[19]) s.lineStatus |= 1;
    }
    listen();
    // (A program that has run into nothing.)
    if (s.pc != kRest && get(s.pc) == 0xFF && get(0x38) == 0xFF) s.lost = true;
  }
  uint8_t in(uint8_t port) {
    switch (port) {
      case 0x98: { const uint8_t v = s.buffer; s.buffer = s.vram[s.place & 0x3FFF], s.place = uint16_t((s.place + 1) & 0x3FFF), s.latch = false; return v; }
      case 0x99: {
        s.latch = false;
        switch (s.vdp[15] & 15) {
          case 0: { const uint8_t v = uint8_t(s.status | 0x1F); s.status = 0; return v; }
          case 1: { const uint8_t v = s.lineStatus; s.lineStatus = 0; return v; }
          case 2: return uint8_t(0x8C | (s.line >= (s.vdp[9] & 0x80 ? 212 : 192) ? 0x40 : 0) | (s.clock - s.line0 > 180 ? 0x20 : 0));
          default: return 0;
        }
      }
      case 0xA2: return s.reg == 14 ? uint8_t(0x3F & ~(s.ay[15] & 0x40 ? 0 : (s.pad & 3) << 4)) : s.ay[s.reg & 15];
      case 0xA8: return s.slots;
      case 0xA9: return keysOf(s.row & 15);
      case 0xAA: return s.row;
      case 0xFC: case 0xFD: case 0xFE: case 0xFF: return uint8_t(0xFC | s.mapper[port & 3]);
      default: return 0xFF;
    }
  }
  void out(uint8_t port, uint8_t v) {
    switch (port) {
      case 0x98: s.vram[s.place & 0x3FFF] = v, s.place = uint16_t((s.place + 1) & 0x3FFF), s.latch = false, s.buffer = v; return;
      case 0x99:
        if (!s.latch) {
          s.first = v, s.latch = true;
          return;
        }
        s.latch = false;
        if (v & 0x80) {
          picture(v & 0x3F, s.first);
        } else {
          s.place = uint16_t((v & 0x3F) << 8 | s.first);
          if (!(v & 0x40)) s.buffer = s.vram[s.place], s.place = uint16_t((s.place + 1) & 0x3FFF);
        }
        return;
      case 0x9B: {
        const int reg = s.vdp[17] & 0x3F;
        if (reg != 17) picture(reg, v);
        if (!(s.vdp[17] & 0x80)) s.vdp[17] = uint8_t((s.vdp[17] & 0x80) | ((reg + 1) & 0x3F));
        return;
      }
      case 0xA0: s.reg = v & 15; return;
      case 0xA1: sound(s.reg, v); return;
      case 0xA8: s.slots = v, remap(); return;
      case 0xAA: s.row = v; return;
      case 0xAB: if (!(v & 0x80)) s.row = uint8_t(v & 1 ? s.row | 1 << ((v >> 1) & 7) : s.row & ~(1 << ((v >> 1) & 7))); return;
      case 0xFC: case 0xFD: case 0xFE: case 0xFF: s.mapper[port & 3] = v & 3, remap(); return;
      case kTrap: if (s.pc < 0x400 && slotOf(s.pc) == 0) bios(uint16_t(s.pc - 2)); return;
      default: return;
    }
  }

  MsxCore s;
  uint8_t ram[0x10000];

private:
  std::shared_ptr<const std::vector<uint8_t>> rom_;
  std::vector<ChipWrite> writes_;
  Banks kind_ = Banks::None;
  uint32_t base_ = 0x4000;
  bool still_ = false;
  int hands_ = 0;
  const uint8_t* seen_[8] = {};
  uint8_t system_[0x4000], nothing_[0x2000];

  static void put32At(std::vector<uint8_t>& out, size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) out[at + size_t(i)] = uint8_t(v >> (8 * i)); }

  bool banked(uint32_t function) const {
    const uint16_t a = uint16_t(function);
    return kind_ != Banks::None && (function >> 16) < kSlotRom && a >= 0x4000 && a < 0xC000;
  }
  int slotOf(uint16_t a) const { return (s.slots >> (2 * (a >> 14))) & 3; }
  // Where in the cartridge this address lies; -1: nowhere.
  long romAt(uint16_t a) const {
    const size_t size = rom_->size();
    if (kind_ == Banks::None) {
      if (size == 0xC000) return a >= base_ && a < base_ + size ? long(a - base_) : -1;
      return long((a - base_) & (size - 1) & 0xFFFF);
    }
    if (a < 0x4000 || a >= 0xC000) return -1;
    return long((size_t(s.bank[(a - 0x4000) >> 13]) << 13 | (a & 0x1FFF)) % size);
  }
  void remap() {
    for (int i = 0; i < 8; ++i) {
      const uint16_t a = uint16_t(i << 13);
      const int slot = slotOf(a);
      const uint8_t* at = nothing_;
      if (slot == 3) {
        at = ram + ramAt(a);
      } else if (slot == 0) {
        if (a < 0x4000) at = system_ + a;
      } else if (slot == 1) {
        const long where = romAt(a);
        if (where >= 0 && size_t(where) + 0x2000 <= rom_->size()) at = rom_->data() + where;
      }
      seen_[i] = at;
    }
  }
  void mapperTo(uint64_t m) {
    for (int i = 0; i < 4; ++i) s.bank[i] = uint8_t(m >> (8 * i));
    s.slots = uint8_t(m >> 32);
    remap();
  }
  bool sccUsed() const { return kind_ == Banks::Scc; }
  bool sccHere(uint16_t a) const { return kind_ == Banks::Scc && a >= 0x9800 && a < 0xA000 && (s.bank[2] & 0x3F) == 0x3F; }
  void toCartridge(uint16_t a, uint8_t v) {
    if (sccHere(a)) {
      const uint8_t at = uint8_t(a);
      if (at >= 0xA0 && at < 0xE0) return;
      const uint8_t reg = at >= 0x90 && at < 0xA0 ? uint8_t(at - 0x10) : at;
      s.scc[reg] = v, s.sccDirty = s.clock + 1;
      writes_.push_back({s.clock, uint16_t(0x100 | reg), v});
      return;
    }
    int bank = -1;
    switch (kind_) {
      case Banks::Konami: if (a >= 0x6000 && a < 0xC000) bank = (a - 0x4000) >> 13; break;
      case Banks::Scc: if (a >= 0x5000 && a < 0xC000 && (a & 0x1800) == 0x1000) bank = (a - 0x4000) >> 13; break;
      case Banks::Ascii8: if (a >= 0x6000 && a < 0x8000) bank = (a >> 11) & 3; break;
      case Banks::Ascii16:
        if (a >= 0x6000 && a < 0x6800) s.bank[0] = uint8_t(v * 2), s.bank[1] = uint8_t(v * 2 + 1), remap();
        else if (a >= 0x7000 && a < 0x8000) s.bank[2] = uint8_t(v * 2), s.bank[3] = uint8_t(v * 2 + 1), remap();
        return;
      case Banks::RType:
        if (a >= 0x7000 && a < 0x8000) v = v & 0x10 ? v & 0x17 : v & 15, s.bank[2] = uint8_t(v * 2), s.bank[3] = uint8_t(v * 2 + 1), remap();
        return;
      default: return;
    }
    if (bank >= 0 && s.bank[bank] != v) s.bank[bank] = v, remap();
  }

  // --- Sound ---
  void sound(uint8_t reg, uint8_t v) {
    s.ay[reg] = v;
    if (reg >= 14) return;
    writes_.push_back({s.clock, reg, v});
    s.squares.dirty = s.clock + 1;
  }
  void tell(int voice, uint16_t pitch) { writes_.push_back({s.clock, 0xE00, uint8_t(pitch >> 8)}), writes_.push_back({s.clock, uint16_t(0xF00 | voice), uint8_t(pitch)}); }
  void listen() {
    s.squares.look(s.clock, 2100, s.ay, kClock / 2, 0, [&](int voice, uint16_t p) { tell(voice, p); });
    if (!s.sccDirty || s.clock < s.sccDirty + 2100) return;
    s.sccDirty = 0;
    for (int c = 0; c < 5; ++c) {
      const int period = s.scc[0x80 + 2 * c] | (s.scc[0x81 + 2 * c] & 15) << 8, volume = (s.scc[0x8F] >> c) & 1 && period > 8 ? s.scc[0x8A + c] & 15 : 0;
      if (volume) {
        const int p = semitones(kClock / 2 / 32 / (period + 1));
        if (volume >= s.sccWas[c] + 3 || !s.sccWas[c] || std::abs(p - s.sccPitch[c]) > 90) tell(3 + c, uint16_t(p)), s.sccPitch[c] = uint16_t(p);
      }
      s.sccWas[c] = uint8_t(volume);
    }
  }

  // --- What is pressed ---
  void press() {
    // Nobody is there at first; then keys are pressed now and then: space and the joystick's button most of all.
    const uint64_t frame = s.clock / (kLine * kLines);
    s.key = 0xFF, s.pad = 0;
    if (frame < 400 || hands_ == kNobody) return;
    static const uint8_t keys[] = {0x80, 0x01, 0x80, 0x77, 0x80, 0x65, 0x80, 0x71};  // space, 1, return, F1, F5
    const uint64_t t = (frame - 400) % 960;
    if (t % 120 >= 8) return;
    s.key = keys[t / 120], s.pad = s.key == 0x80 ? 1 : 0;
    if (t % 120 == 0) s.typed = s.key == 0x80 ? ' ' : s.key == 0x01 ? '1' : s.key == 0x77 ? 13 : s.typed;
  }
  uint8_t keysOf(int row) const { return s.key != 0xFF && s.key >> 4 == row ? uint8_t(~(1 << (s.key & 7))) : 0xFF; }

  // --- The system ---
  void makeRom() {
    std::memset(system_, 0xC9, sizeof system_);  // (what is not known returns at once)
    std::memset(system_ + 0x1BBF, 0, 0x800);     // (the letters' shapes)
    std::memset(nothing_, 0xFF, sizeof nothing_);
    for (int at = 0x0C; at < 0x1C8; at += at == 0x30 ? 8 : at < 0x38 || at == 0x62 ? 4 : 3) system_[at] = 0xD3, system_[at + 1] = kTrap, system_[at + 2] = 0xC9;
    auto code = [&](int at, std::initializer_list<int> bytes) { for (const int b : bytes) system_[at++] = uint8_t(b); };
    code(0x00, {0xF3, 0xC3, 0x10, 0x03, 0xBF, 0x1B, 0x98, 0x98, 0xC9});
    code(0x20, {0xC3, 0x30, 0x03});
    code(0x2B, {0x00, 0x00, 0x01, 0x00});
    code(0x38, {0xC3, 0x00, 0x02});
    code(0x66, {0xED, 0x45});
    // The picture's interrupt: all registers put away in the order games know, both hooks, and back.
    code(0x200, {0xE5, 0xD5, 0xC5, 0xF5, 0xD9, 0x08, 0xE5, 0xD5, 0xC5, 0xF5, 0xFD, 0xE5, 0xDD, 0xE5, 0xCD, 0x9A, 0xFD, 0xDB, 0x99, 0xA7, 0xF2, 0x1E, 0x02, 0xCD, 0x9F, 0xFD, 0xFB, 0xD3, kTrap, 0x00,
                 0xDD, 0xE1, 0xFD, 0xE1, 0xF1, 0xC1, 0xD1, 0xE1, 0x08, 0xD9, 0xF1, 0xC1, 0xD1, 0xE1, 0xFB, 0xC9});
    code(0x310, {0xCD, 0xDA, 0xFE, 0xFB, 0x76, 0x18, 0xFC});        // the cartridge came back
    code(0x320, {0xD3, kTrap, 0xC9});                                // a function in another slot did
    code(0x330, {0x7C, 0x92, 0xC0, 0x7D, 0x93, 0xC9});               // compares HL with DE
  }
  void picture(int reg, uint8_t v) {
    if (reg < 47) s.vdp[reg] = v;
    if (reg == 0 && !(v & 0x10)) s.lineStatus &= 0xFE;
  }
  void video(int reg, uint8_t v) {
    picture(reg, v);
    if (reg < 8) ram[0xF3DF + reg] = v;
    else if (reg < 24) ram[0xFFE7 + reg - 8] = v;
  }
  void mode(int m) {
    static const uint8_t r0[] = {0, 0, 2, 0, 4, 6, 8, 10, 14}, r1[] = {0xF0, 0xE0, 0xE0, 0xE8, 0xE0, 0xE0, 0xE0, 0xE0, 0xE0}, r2[] = {0, 6, 6, 2, 6, 0x1F, 0x1F, 0x1F, 0x1F}, r3[] = {0, 0x80, 0xFF, 0, 0xFF, 0x80, 0x80, 0x80, 0x80},
                         r4[] = {1, 0, 3, 0, 3, 0, 0, 0, 0};
    m = std::min(m, 8);
    video(0, r0[m]), video(1, uint8_t((s.vdp[1] & 2) | r1[m])), video(2, r2[m]), video(3, r3[m]), video(4, r4[m]), video(5, 0x36), video(6, 7), video(7, 0xF4);
    ram[0xFCAF] = uint8_t(m);
    if (m < 4) ram[0xFCB0] = uint8_t(m);
    std::memset(s.vram, 0, sizeof s.vram);
  }
  void enable(int page, uint8_t slot) { s.slots = uint8_t((s.slots & ~(3 << (2 * page))) | (slot & 3) << (2 * page)), remap(); }
  void bios(uint16_t which) {
    auto hl = [&] { return uint16_t(s.h << 8 | s.l); };
    auto de = [&] { return uint16_t(s.d << 8 | s.e); };
    auto bc = [&] { return uint16_t(s.b << 8 | s.c); };
    auto carry = [&](bool on) { s.f = uint8_t(on ? s.f | 1 : s.f & ~1); };
    auto zero = [&](bool on) { s.f = uint8_t(on ? s.f | 0x40 : s.f & ~0x40); };
    // (These leave the interrupts on, and games count on it.)
    if ((which >= 0x41 && which <= 0x81 && which != 0x66) || which == 0x93 || (which >= 0x9C && which <= 0xDE) || which == 0x141 || which == 0x156 || (which >= 0x16B && which <= 0x177)) s.iff1 = s.iff2 = true, s.soon = 2;
    auto quiet = [&] { for (int i = 0; i < 14; ++i) sound(uint8_t(i), i == 7 ? 0xB8 : 0); };
    // Calls a function in another slot; behind it lies how it was.
    auto elsewhere = [&](uint8_t slot, uint16_t at) {
      if (at >= 0xC000) slot = 3;
      push(uint16_t(s.slots << 8)), push(0x320);
      enable(at >> 14, slot), s.pc = at;
    };
    switch (which) {
      case 0x21B: ram[0xF3E7] = s.a; if (!++ram[0xFC9E]) ++ram[0xFC9F]; break;
      case 0x0C: case 0x14: {
        const uint8_t was = s.slots;
        enable(s.h >> 6, s.a);
        if (which == 0x0C) s.a = get(hl()); else put(hl(), s.e);
        s.slots = was, remap(), s.iff1 = s.iff2 = false, s.clock += 150;
        break;
      }
      case 0x1C: elsewhere(uint8_t(s.iy >> 8), s.ix); break;
      case 0x24: enable(s.h >> 6, s.a), s.iff1 = s.iff2 = false, s.clock += 150; break;
      case 0x30: {
        const uint16_t from = uint16_t(get(s.sp) | get(uint16_t(s.sp + 1)) << 8), at = uint16_t(get(uint16_t(from + 1)) | get(uint16_t(from + 2)) << 8);
        const uint8_t slot = get(from);
        s.sp = uint16_t(s.sp + 2), push(uint16_t(from + 3));
        elsewhere(slot, at);
        break;
      }
      case 0x320: s.slots = get(uint16_t(s.sp + 1)), s.sp = uint16_t(s.sp + 2), remap(); break;
      case 0x3B: quiet(); break;
      case 0x41: video(1, s.vdp[1] & 0xBF); break;
      case 0x44: video(1, s.vdp[1] | 0x40); break;
      case 0x47: video(s.c & 63, s.b); break;
      case 0x4A: case 0x174: s.a = s.vram[hl() & 0x3FFF]; break;
      case 0x4D: case 0x177: s.vram[hl() & 0x3FFF] = s.a; break;
      case 0x50: case 0x16E: s.place = uint16_t((hl() + 1) & 0x3FFF), s.buffer = s.vram[hl() & 0x3FFF], s.latch = false; break;
      case 0x53: case 0x171: s.place = hl() & 0x3FFF, s.latch = false; break;
      case 0x56: case 0x16B: for (unsigned n = bc() ? bc() : 65536, i = 0; i < n && i < 0x4000; ++i) s.vram[(hl() + i) & 0x3FFF] = s.a; s.clock += uint64_t(bc()) * 24, s.b = s.c = 0; break;
      case 0x59: case 0x5C: {
        const unsigned n = bc() ? bc() : 65536;
        uint16_t from = hl(), to = de();
        for (unsigned i = 0; i < n; ++i, ++from, ++to) {
          if (which == 0x59) put(to, s.vram[from & 0x3FFF]); else s.vram[to & 0x3FFF] = get(from);
        }
        s.h = uint8_t(from >> 8), s.l = uint8_t(from), s.d = uint8_t(to >> 8), s.e = uint8_t(to), s.b = s.c = 0, s.clock += uint64_t(n) * 29;
        break;
      }
      case 0x5F: mode(s.a); break;
      case 0x6C: mode(0); break;
      case 0x6F: mode(1); break;
      case 0x72: mode(2); break;
      case 0x75: mode(3); break;
      case 0x84: { const int at = 0x3800 + s.a * (s.vdp[1] & 2 ? 32 : 8); s.h = uint8_t(at >> 8), s.l = uint8_t(at); break; }
      case 0x87: { const int at = 0x1B00 + s.a * 4; s.h = uint8_t(at >> 8), s.l = uint8_t(at); break; }
      case 0x8A: s.a = s.vdp[1] & 2 ? 32 : 8, carry(s.vdp[1] & 2); break;
      case 0x90: quiet(); break;
      case 0x93: s.reg = s.a & 15, sound(s.a & 15, s.e); break;
      case 0x96: s.a = s.a == 14 ? 0x3F : s.ay[s.a & 15]; break;
      case 0x9C: s.a = s.typed, zero(!s.typed); break;
      case 0x9F:
        // (Waits for a key: the same instruction again until there is one.)
        if (!s.typed) s.pc = which, s.iff1 = s.iff2 = true, s.clock += 200;
        else s.a = s.typed, s.typed = 0;
        break;
      case 0xAE: case 0xB1: case 0xB4: carry(true); break;
      case 0xB7: case 0xBA: case 0xBD: carry(false); break;
      case 0xD5: s.a = 0; break;
      case 0xD8: s.a = (s.a == 0 ? s.key == 0x80 : s.a < 3 && s.pad) ? 0xFF : 0, zero(!s.a); break;
      case 0xDB: case 0xDE: s.a = 0; break;
      case 0xE1: case 0xE4: case 0xEA: case 0xED: carry(true); break;
      case 0x138: s.a = s.slots; break;
      case 0x13B: s.slots = s.a, remap(); break;
      case 0x13E: s.a = uint8_t(s.status | 0x1F), s.status = 0; break;
      case 0x141: s.a = keysOf(s.a & 15); break;
      case 0x144: carry(true); break;
      case 0x14A: s.a = 0, zero(true); break;
      case 0x156: s.typed = 0; break;
      case 0x165: carry(false); break;
      default: break;
    }
  }
};

}  // namespace

std::unique_ptr<ChipMachine> msx(std::shared_ptr<const std::vector<uint8_t>> rom) {
  if (!rom || rom->size() < 0x2000 || rom->size() > (4 << 20) || (rom->size() & 0x1FFF)) return nullptr;
  // (Small ones have no banks. The others are tried in every way, until one plays.)
  auto ways = rom->size() < 0x10000 ? std::vector<Banks>{Banks::None} : Msx::guesses(*rom);
  size_t best = 0, most = 0;
  for (size_t i = 0; i < ways.size() && ways.size() > 1; ++i) {
    const size_t heard = Msx(rom, ways[i]).liveliness();
    if (heard > most) most = heard, best = i;
    if (heard > 24) break;
  }
  auto m = std::make_unique<Msx>(std::move(rom), ways[best]);
  if (m->lost()) return nullptr;
  return m;
}

}  // namespace gamemusic
