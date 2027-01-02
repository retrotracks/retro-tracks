// A Game Boy (Color) without picture and sound, for watching what a game does with its sound chip (watch.h).
#include "watch.h"

#include <algorithm>
#include <cmath>

namespace gamemusic {

namespace {

constexpr uint16_t kRest = 0xFEA0;  // an address no program lies at: here the machine waits for interrupts
constexpr uint64_t kLine = 456, kFrame = 70224, kSooner = 12;  // kSooner: line 144 is seen before its interrupt comes

struct Core {
  uint8_t a, f, b, c, d, e, h, l;
  uint16_t pc, sp;
  bool ime, halt, lost, fast, colour;
  uint8_t soon;         // EI takes hold one instruction late
  uint64_t clock;       // 4,194,304 a second, whatever the processor's speed
  uint64_t event;       // when something happens next
  uint64_t line;        // when the present line of the picture began
  uint8_t ly, part;     // part 0 = until the line's end is reached, 1 = after it
  uint64_t divider, timer, serial, ends[4];
  uint16_t rom;         // bank at 4000
  uint16_t ram;         // bank at A000
  uint8_t low, high, way, ramOn;
  uint8_t pad;
  uint8_t blocks;       // so much is left of a copy that goes on line by line (late_)
  uint8_t work[0x8000], video[0x4000], zero[0x80], io[0x80], oam[0xA0];
  uint8_t twice;        // the next byte of the program is read twice
  uint8_t tama[17];     // the Tamagotchi cartridge's registers, and what it answers
};

class GameBoy final : public ChipMachine {
public:
  // late: ChipRecipe::late.
  explicit GameBoy(std::shared_ptr<const std::vector<uint8_t>> rom, bool late = false) : rom_(std::move(rom)), late_(late) {
    const uint8_t type = (*rom_)[0x147];
    kind_ = type >= 1 && type <= 3 ? 1 : type == 5 || type == 6 ? 2 : (type >= 0x0F && type <= 0x13) || type >= 0xFC ? 3 : type >= 0x19 && type <= 0x22 ? 5 : type >= 0x0B && type <= 0x0D ? 1 : type ? 5 : 0;
    if (type == 0xFF) kind_ = 1;
    banks_ = std::max<size_t>(2, rom_->size() >> 14);
    if (type == 0xFF && banks_ > 32) kind_ = 6;  // Hudson's HuC1: as the MBC1, but six bits for the bank in one go (Pokemon Card GB)
    tilt_ = type == 0x22;
    special_ = late_ && type >= 0xFC && type != 0xFF ? type : 0;
    // Several games in one cartridge (Mortal Kombat I & II): the higher bits of the bank come one lower, and move the first bank too.
    multi_ = late_ && type >= 1 && type <= 3 && banks_ == 64 && !std::memcmp(&(*rom_)[0x104], &(*rom_)[0x40104], 48);
    static const int sizes[] = {0x2000, 0x2000, 0x2000, 0x8000, 0x20000, 0x10000};
    sram_.resize(size_t(sizes[std::min<int>(5, (*rom_)[0x149])]));
    power();
  }

  void sit(int hands, int) override { hands_ = hands; }
  int hands() const override { return hands_; }

  void power() override {
    std::memset(&s, 0, sizeof s);
    std::fill(sram_.begin(), sram_.end(), 0xFF);
    s.colour = ((*rom_)[0x143] & 0x80) != 0;
    s.a = s.colour ? 0x11 : 0x01, s.f = s.colour ? 0x80 : 0xB0;
    s.c = s.colour ? 0x00 : 0x13, s.e = s.colour ? 0x56 : 0xD8, s.d = s.colour ? 0xFF : 0, s.h = s.colour ? 0 : 0x01, s.l = s.colour ? 0x0D : 0x4D;
    s.pc = 0x100, s.sp = 0xFFFE, s.rom = 1, s.low = 1;
    s.io[0x40] = 0x91, s.io[0x47] = 0xFC, s.io[0x26] = 0xF1, s.io[0x24] = 0x77, s.io[0x25] = 0xF3, s.io[0x0F] = 1;
    s.io[0x10] = 0x80, s.io[0x11] = 0xBF, s.io[0x12] = 0xF3;
    // (Memory is never clean when a Game Boy is switched on; some games draw lots from it.)
    uint32_t seed = 12345;
    for (int i = 0; i < 0x80; ++i) s.zero[i] = uint8_t((seed = seed * 1103515245 + 12345) >> 16) & (i & 1 ? 0xFF : 0);
    if (late_) s.zero[0x7F] = 0;  // (but no interrupt is switched on)
    map();
    plan();
    writes_.clear();
  }

  uint64_t clock() const override { return s.clock; }
  double clocksASecond() const override { return 4194304.0; }
  double clocksAFrame() const override { return double(kFrame); }
  void keep(std::vector<uint8_t>& state) const override {
    state.resize(sizeof s + sram_.size());
    std::memcpy(state.data(), &s, sizeof s);
    std::memcpy(state.data() + sizeof s, sram_.data(), sram_.size());
  }
  void back(const std::vector<uint8_t>& state) override {
    std::memcpy(&s, state.data(), sizeof s);
    std::memcpy(sram_.data(), state.data() + sizeof s, sram_.size());
    map();
    writes_.clear();
  }
  void rest() override {
    // (Nothing of the game has run yet: clean memory, as an original set of its songs starts with.)
    if (!s.clock) std::memset(s.zero, 0, 0x7F), std::fill(sram_.begin(), sram_.end(), 0);
    s.pc = kRest, s.ime = true, s.halt = true, s.soon = 0;
    if (!(s.io[0x40] & 0x80)) put(0xFF40, s.io[0x40] | 0x80);
    s.zero[0x7F] |= 1;
  }
  bool resting() const override { return s.pc == kRest; }
  void still(bool on) override { still_ = on; }
  void hold(bool on) override { hold_ = on; }
  double pace() const override { return s.io[7] & 4 ? double(256 - s.io[6]) * double(period()) : 0; }
  bool call(uint32_t function, const uint8_t* r, uint64_t mapper, uint64_t most) override {
    const uint64_t was = mapperNow();
    s.a = r[0], s.f = r[1] & 0xF0, s.b = r[2], s.c = r[3], s.d = r[4], s.e = r[5], s.h = r[6], s.l = r[7];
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
        // (An interrupt may have come in between; the banks are put back as they were before.)
        held_ = false;
        mapperTo(was);
        s.halt = true, s.ime = true;
        return true;
      }
    }
    held_ = false;
    return false;
  }
  void poke(uint16_t address, uint8_t value) override {
    // (The game's own start would have switched the Color to its double speed by now, and the timer with it.)
    if (address == 0xFF4D && s.colour) count(), s.fast = value >> 7, plan();
    else put(address, value);
  }
  uint8_t peek(uint16_t address) const override { return const_cast<GameBoy*>(this)->get(address); }
  int registers() const override { return 8; }
  bool handsPlaces() const override { return true; }
  std::vector<int> named(uint32_t where, int in) const override {
    std::vector<int> all = handed(where, in);
    const size_t bank = where >> 16;
    // (Not the first few places of a bank: many banks have a list of jumps there.)
    if (in < 0 || in > 7 || (where & 0xFFFF) < 0x4010 || bank < 1 || bank >= banks_) return all;
    const auto& rom = *rom_;
    static const uint8_t one[] = {0x3E, 0, 0x06, 0x0E, 0x16, 0x1E, 0x26, 0x2E};
    for (size_t i = 8; i + 3 < std::min<size_t>(rom.size(), 0x4000); ++i) {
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
    const size_t bank = where >> 16, from = where < 0x4000 || in < 0 || bank >= banks_ ? 0 : bank << 14, to = from || bank == 1 ? std::min(rom.size(), from + 0x4000) : rom.size();
    static const uint8_t one[] = {0x3E, 0, 0x06, 0x0E, 0x16, 0x1E, 0x26, 0x2E}, two[] = {0, 0x01, 0x11, 0x21};
    std::vector<int> all;
    for (size_t i = from + 8; i + 3 < to; ++i) {
      const uint8_t op = rom[i];
      if (in < 0 ? !((op == 0xEA && rom[i + 1] == low && rom[i + 2] == high) || (op == 0xE0 && high == 0xFF && rom[i + 1] == low)) : !((op == 0xCD || op == 0xC3) && rom[i + 1] == low && rom[i + 2] == high)) continue;
      for (size_t back = 2; back <= (in < 0 ? 2u : 8u); ++back) {
        const uint8_t load = rom[i - back];
        if (in >= 8 ? back >= 3 && load == two[in - 7] : load == one[std::max(0, in)]) {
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
    if ((function & 0xFFFF) < 0x4000 || (function & 0xFFFF) >= 0x8000 || bank >= banks_) return function;
    for (size_t b = 1; b < bank; ++b) if (!std::memcmp(&(*rom_)[b << 14 | at], &(*rom_)[bank << 14 | at], size)) return uint32_t(b << 16) | (function & 0xFFFF);
    return function;
  }
  std::vector<uint64_t> twins(uint32_t function, uint64_t mapper) override {
    std::vector<uint64_t> all;
    const uint32_t first = twin(function);
    if ((function & 0xFFFF) < 0x4000 || (function & 0xFFFF) >= 0x8000) return all;
    for (size_t b = 1; b < banks_; ++b) {
      if (b == function >> 16 || twin(uint32_t(b << 16) | (function & 0xFFFF)) != first) continue;
      all.push_back((mapper & ~(0xFFFFull | 0xFFFFull << 32)) | b | uint64_t(b & 0xFF) << 32 | uint64_t(b >> 8) << 40);
    }
    return all;
  }
  uint8_t cartridge(uint32_t where) const override { return (*rom_)[((where >> 16) << 14 | (where & 0x3FFF)) % rom_->size()]; }
  bool lost() const override { return s.lost; }
  std::vector<ChipWrite>& writes() override { return writes_; }

  void run(uint64_t until, Watch* watch) override {
    if (watch) go(until, watch);
    else go(until, static_cast<Watch*>(nullptr));
  }

  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    auto say = [&](int where, int value) { out.push_back({0, uint16_t(where), uint8_t(value)}); };
    say(0x16, 0x80), say(0x14, s.io[0x24]), say(0x15, s.io[0x25]);
    for (int i = 0; i < 16; ++i) say(0x20 + i, s.io[0x30 + i]);
    for (int i = 0; i < 0x14; ++i) {
      const bool loud = i == 2 || i == 7 || i == 0x11, starts = i == 4 || i == 9 || i == 14 || i == 0x13, on = i == 10;
      say(i, loud || on ? 0 : starts ? s.io[0x10 + i] & 0x47 : s.io[0x10 + i]);
    }
    // (From 0x40 on, for the song's file alone, as the search takes a voice for silent until the song itself says how loud it is:
    // the loudness of the voices and the third one's switch as they really stand, and at 0x5E whether that one is sounding.)
    for (const int i : {2, 7, 10, 0x11}) say(0x40 + i, s.io[0x10 + i]);
    say(0x5E, s.ends[2] > s.clock);
    return out;
  }
  uint32_t note(const ChipWrite& w, uint8_t* r) const override {
    if (w.where < 0x30) r[w.where] = w.value;
    if (!(w.value & 0x80)) return 0;
    switch (w.where) {
      case 0x04: return r[2] & 0xF8 ? 1u << 16 | (r[4] & 7) << 8 | r[3] : 0;
      case 0x09: return r[7] & 0xF8 ? 2u << 16 | (r[9] & 7) << 8 | r[8] : 0;
      case 0x0E: return r[10] & 0x80 && r[12] & 0x60 ? 3u << 16 | (r[14] & 7) << 8 | r[13] : 0;
      case 0x13: return r[0x11] & 0xF8 ? 4u << 16 | r[0x12] : 0;
      default: return 0;
    }
  }
  double height(uint32_t note, bool& fine) const override {
    fine = true;
    const int channel = int(note >> 16), period = 2048 - int(note & 0x7FF);
    return channel < 1 || channel > 3 ? -1 : 140 - 12 * std::log2(double(period)) - (channel == 3 ? 12 : 0);
  }
  bool silent(const uint8_t* r) const override { return !(r[0x16] & 0x80) || !(r[0x14] & 0x77) || !r[0x15]; }

  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const override;

private:
  std::shared_ptr<const std::vector<uint8_t>> rom_;
  std::vector<uint8_t> sram_;
  std::vector<ChipWrite> writes_;
  Core s;
  int kind_ = 0;
  int hands_ = 0;
  int special_ = 0;     // Game Boy Camera, Tamagotchi, HuC3: the cartridge's type (late_)
  bool tilt_ = false;
  bool multi_ = false;
  bool late_ = false;
  size_t banks_ = 2;
  const uint8_t* home_ = nullptr;
  const uint8_t* away_ = nullptr;

  void map() {
    home_ = rom_->data() + (late_ && kind_ == 1 && s.way ? (size_t(s.high) << (multi_ ? 4 : 5)) % banks_ << 14 : 0);
    const size_t at = (size_t(s.rom) % banks_) << 14;
    away_ = rom_->data() + (at + 0x4000 <= rom_->size() ? at : 0);
  }
  uint64_t mapperNow() const { return uint64_t(s.rom) | uint64_t(s.ram) << 16 | uint64_t(s.low) << 32 | uint64_t(s.high) << 40 | uint64_t(s.way & 1) << 48 | uint64_t(s.ramOn & 1) << 49 | uint64_t(s.io[0x70] & 7) << 50; }
  void mapperTo(uint64_t m) {
    s.rom = uint16_t(m), s.ram = uint16_t(m >> 16), s.low = uint8_t(m >> 32), s.high = uint8_t(m >> 40), s.way = (m >> 48) & 1, s.ramOn = (m >> 49) & 1;
    s.io[0x70] = uint8_t((s.io[0x70] & ~7) | ((m >> 50) & 7));
    map();
  }
  uint32_t functionAt(uint16_t pc) const { return (pc < 0x4000 ? 0u : pc < 0x8000 ? uint32_t(s.rom % banks_) : 0xFFFu) << 16 | pc; }
  void registersTo(uint8_t* r) const { r[0] = s.a, r[1] = s.f, r[2] = s.b, r[3] = s.c, r[4] = s.d, r[5] = s.e, r[6] = s.h, r[7] = s.l; }

  uint8_t* workAt(uint16_t a) {
    if (a < 0xD000 || !s.colour) return &s.work[a & 0x1FFF];
    const int bank = s.io[0x70] & 7;
    return &s.work[((bank ? bank : 1) << 12) | (a & 0xFFF)];
  }

  uint8_t get(uint16_t a) {
    if (a < 0x4000) return home_[a];
    if (a < 0x8000) return away_[a & 0x3FFF];
    if (a < 0xA000) return s.video[(a & 0x1FFF) | (s.io[0x4F] & 1) << 13];
    if (a < 0xC000) {
      if (special_ == 0xFC && s.ram & 16) return 0;                        // the camera: ready
      if (special_ == 0xFD) return a & 1 ? 0xFF : s.tama[0] == 10 ? 0xF1 : s.tama[0] == 12 ? uint8_t(0xF0 | (s.tama[16] & 15)) : s.tama[0] == 13 ? uint8_t(0xF0 | s.tama[16] >> 4) : 0xF0;
      if (special_ == 0xFE && s.low >= 11) return s.low == 12 ? s.high >> 4 == 6 : s.low == 13;  // Hudson's HuC3: its clock is ready
      if (kind_ == 3 && s.ram >= 8 && s.ram <= 12) return 0;  // the clock
      if (kind_ == 2) return sram_[a & 0x1FF] | 0xF0;
      // The MBC7: held level, and its little memory says that it is ready (Kirby - Tilt 'n' Tumble waits for that).
      if (tilt_) { static const uint8_t level[] = {0, 0, 0xD0, 0x81, 0xD0, 0x81, 0, 0xFF, 1, 1, 1, 1, 1, 1, 1, 1}; return level[a >> 4 & 15]; }
      return sram_[((size_t(s.ram) << 13) | (a & 0x1FFF)) % sram_.size()];
    }
    if (a < 0xE000) return *workAt(a);
    if (a < 0xFE00) return *workAt(uint16_t(a - 0x2000));
    if (a < 0xFEA0) return s.oam[a - 0xFE00];
    if (a < 0xFF00) return 0xFF;
    if (a >= 0xFF80) return s.zero[a - 0xFF80];
    return in(uint8_t(a));
  }

  void press() {
    // Nobody is there at first; then somebody presses Start and A, and waits a moment in between.
    const uint64_t frame = s.clock / kFrame;
    uint8_t pad = 0;
    if (hands_ && hands_ != kNobody && frame > 240) {
      // Others who press: B as well, and then the directions too. (Gex goes on from its first page with B only.)
      static const uint8_t few[] = {0x10, 0x20, 0x80, 0x10}, many[] = {0x10, 0x08, 0x80, 0x01, 0x10, 0x20, 0x04, 0x80, 0x10, 0x02, 0x10, 0x01, 0x80, 0x08, 0x10, 0x20};
      const uint64_t every = hands_ & 1 ? 60 : 45, t = frame - 240, turn = t / every;
      if (t % every < 8) pad = hands_ == 1 ? few[turn % 4] : many[(uint32_t(turn) * 2654435761u ^ uint32_t(hands_) * 2246822519u) >> 13 & 15];
    } else if (!hands_ && frame > 700) {
      const uint64_t t = (frame - 700) % 240;
      if (t < 8) pad = 0x80;                       // Start
      else if (t >= 120 && t < 128) pad = 0x10;    // A
    }
    if (pad & ~s.pad) s.io[0x0F] |= 0x10;
    s.pad = pad;
  }

  uint8_t in(uint8_t r) {
    switch (r) {
      case 0x00: {
        const uint8_t sel = s.io[0] & 0x30;
        uint8_t v = 0x0F;
        if (!(sel & 0x20)) v &= uint8_t(~(s.pad >> 4) & 0x0F);
        if (!(sel & 0x10)) v &= uint8_t(~s.pad & 0x0F);
        return 0xC0 | sel | v;
      }
      case 0x04: return uint8_t((s.clock - s.divider) >> 8);
      case 0x05: count(); return s.io[5];
      case 0x0F: return s.io[0x0F] | 0xE0;
      case 0x26: {
        uint8_t v = (s.io[0x26] & 0x80) | 0x70;
        for (int i = 0; i < 4; ++i) if (s.ends[i] > s.clock) v |= uint8_t(1 << i);
        return v;
      }
      case 0x10: return s.io[0x10] | 0x80;
      case 0x11: case 0x16: return s.io[r] | 0x3F;
      case 0x13: case 0x18: case 0x1B: case 0x1D: case 0x20: return 0xFF;
      case 0x14: case 0x19: case 0x1E: case 0x23: return s.io[r] | 0xBF;
      case 0x1A: return s.io[r] | 0x7F;
      case 0x1C: return s.io[r] | 0x9F;
      case 0x41: {
        const uint64_t in = s.clock - s.line;
        const int mode = !(s.io[0x40] & 0x80) ? 0 : s.ly >= 144 ? 1 : in < 80 ? 2 : in < 252 ? 3 : 0;
        // (With the picture off it says what it said last: Mr. Do! waits for a line right after switching it off there.)
        if (late_ && !(s.io[0x40] & 0x80)) return uint8_t((s.io[0x41] & 0x7C) | 0x80);
        return uint8_t((s.io[0x41] & 0x78) | 0x80 | (s.ly == s.io[0x45] ? 4 : 0) | mode);
      }
      case 0x44: return s.ly;
      case 0x4D: return uint8_t((s.fast ? 0x80 : 0) | (s.io[0x4D] & 1) | 0x7E);
      case 0x55: return !late_ ? 0xFF : s.blocks ? uint8_t(s.blocks - 1) : uint8_t(s.io[0x55] | 0x80);
      case 0x56: return 0x02;
      case 0x70: return s.io[r] | 0xF8;
      case 0x4F: return s.io[r] | 0xFE;
      default: return s.io[r];
    }
  }

  uint64_t period() const {
    static const uint64_t p[] = {1024, 16, 64, 256};
    return p[s.io[7] & 3] >> (s.fast ? 1 : 0);
  }
  void count() {
    if (!(s.io[7] & 4)) {
      s.timer = s.clock;
      return;
    }
    const uint64_t p = period();
    while (s.clock >= s.timer + p) {
      const uint64_t steps = std::min<uint64_t>((s.clock - s.timer) / p, 256 - s.io[5]);
      s.timer += steps * p;
      if (s.io[5] + steps >= 256) s.io[5] = s.io[6], s.io[0x0F] |= 4;
      else s.io[5] = uint8_t(s.io[5] + steps);
    }
  }
  void plan() {
    uint64_t next = s.clock + kFrame;
    if (s.io[0x40] & 0x80) next = s.line + (s.part ? kLine : s.ly < 144 ? 252 : late_ && s.ly == 144 ? kSooner : kLine);
    if (s.io[7] & 4) next = std::min(next, s.timer + uint64_t(256 - s.io[5]) * period());
    if (s.serial) next = std::min(next, s.serial);
    s.event = next;
  }
  void events() {
    count();
    if (s.serial && s.clock >= s.serial) s.serial = 0, s.io[1] = 0xFF, s.io[2] &= 0x7F, s.io[0x0F] |= 8;
    if (s.io[0x40] & 0x80) {
      for (;;) {
        if (!s.part && s.ly < 144) {
          if (s.clock < s.line + 252) break;
          s.part = 1;
          if (s.blocks) block(), --s.blocks;
          if (s.io[0x41] & 8) s.io[0x0F] |= 2;
          continue;
        }
        if (late_ && !s.part && s.ly == 144) {
          if (s.clock < s.line + kSooner) break;
          s.part = 1;
          s.io[0x0F] |= s.io[0x41] & 0x10 ? 3 : 1;
          press();
          continue;
        }
        if (s.clock < s.line + kLine) break;
        s.line += kLine, s.part = 0;
        s.ly = s.ly == 153 ? 0 : uint8_t(s.ly + 1);
        if (s.ly == 144 && !late_) {
          s.io[0x0F] |= 1;
          if (s.io[0x41] & 0x10) s.io[0x0F] |= 2;
          press();
        }
        if (s.ly < 144 && (s.io[0x41] & 0x20)) s.io[0x0F] |= 2;
        if (s.ly == s.io[0x45] && (s.io[0x41] & 0x40)) s.io[0x0F] |= 2;
      }
    } else {
      s.line = s.clock, press();
    }
    plan();
  }

  // One block of a copy into the picture's memory, as a Game Boy Color does it: the places go on by themselves.
  void block() {
    const uint16_t from = uint16_t((s.io[0x51] << 8 | s.io[0x52]) & 0xFFF0), to = uint16_t((s.io[0x53] << 8 | s.io[0x54]) & 0x1FF0);
    for (int i = 0; i < 16; ++i) put(uint16_t(0x8000 | ((to + i) & 0x1FFF)), get(uint16_t(from + i)));
    s.io[0x51] = uint8_t((from + 16) >> 8), s.io[0x52] = uint8_t(from + 16), s.io[0x53] = uint8_t((to + 16) >> 8), s.io[0x54] = uint8_t(to + 16);
  }

  void put(uint16_t a, uint8_t v) {
    if (a < 0x8000) { if (!held_) bank(a, v); return; }
    if (a < 0xA000) { s.video[(a & 0x1FFF) | (s.io[0x4F] & 1) << 13] = v; return; }
    if (a < 0xC000) {
      if (special_ == 0xFC && s.ram & 16) return;
      if (special_ == 0xFD) return tamagotchi(a, v);
      if (special_ == 0xFE && s.low >= 11) { if (s.low == 11) s.high = v; return; }
      if (kind_ == 3 && s.ram >= 8 && s.ram <= 12) return;
      if (kind_ == 2) sram_[a & 0x1FF] = v;
      else sram_[((size_t(s.ram) << 13) | (a & 0x1FFF)) % sram_.size()] = v;
      return;
    }
    if (a < 0xE000) { *workAt(a) = v; return; }
    if (a < 0xFE00) { *workAt(uint16_t(a - 0x2000)) = v; return; }
    if (a < 0xFEA0) { s.oam[a - 0xFE00] = v; return; }
    if (a < 0xFF00) return;
    if (a >= 0xFF80) { s.zero[a - 0xFF80] = v; return; }
    out(uint8_t(a), v);
  }

  // Bandai's TAMA5 (one game): registers of four bits, among them the bank's, and a memory of 32 places behind them.
  void tamagotchi(uint16_t a, uint8_t v) {
    if (a & 1) { s.tama[0] = v & 15; return; }
    if (!s.tama[0]) s.rom = uint16_t((s.rom & 0x10) | (v & 15));
    else s.tama[s.tama[0]] = v & 15;
    if (s.tama[0] == 1) s.rom = uint16_t((s.rom & 15) | (v & 1) << 4);
    if (s.tama[0] == 7) {
      const size_t at = size_t((s.tama[6] & 1) << 4 | (v & 15));
      if (s.tama[6] >> 1 == 0) sram_[at] = uint8_t(s.tama[5] << 4 | s.tama[4]);
      s.tama[16] = s.tama[6] >> 1 == 1 ? sram_[at] : 0;
    }
    map();
  }

  void bank(uint16_t a, uint8_t v) {
    switch (kind_) {
      case 0: return;
      case 1:
        if (a < 0x2000) s.ramOn = (v & 15) == 10;
        else if (a < 0x4000) s.low = v & 0x1F ? v & 0x1F : 1;
        else if (a < 0x6000) s.high = v & 3;
        else s.way = v & 1;
        s.rom = uint16_t(s.low | (banks_ > 32 ? s.high << 5 : 0)), s.ram = s.way ? s.high : 0;
        if (multi_) s.rom = uint16_t((s.low & 15) | s.high << 4), s.ram = 0;
        break;
      case 2:
        if (a < 0x4000 && (a & 0x100)) s.rom = v & 15 ? v & 15 : 1;
        break;
      case 3:
        if (a >= 0x2000 && a < 0x4000) s.rom = v ? v & (banks_ > 128 ? 0xFF : 0x7F) : 1;
        else if (a >= 0x4000 && a < 0x6000) s.ram = v & (special_ == 0xFC ? 31 : 15);
        else if (a < 0x2000 && special_ == 0xFE) s.low = v & 15;
        break;
      case 6:
        if (a >= 0x2000 && a < 0x4000) s.rom = v & 0x3F ? v & 0x3F : 1;
        else if (a >= 0x4000 && a < 0x6000) s.ram = v & 3;
        break;
      default:
        if (a >= 0x2000 && a < 0x3000) s.rom = uint16_t((s.rom & 0x100) | v);
        else if (a >= 0x3000 && a < 0x4000) s.rom = uint16_t((s.rom & 0xFF) | (v & 1) << 8);
        else if (a >= 0x4000 && a < 0x6000) s.ram = v & 15;
    }
    map();
  }

  void out(uint8_t r, uint8_t v) {
    if (r >= 0x10 && r < 0x40) {
      if (r != 0x26 && r < 0x30 && !(s.io[0x26] & 0x80)) return;  // switched off: deaf
      writes_.push_back({s.clock, uint16_t(r - 0x10), v});
      s.io[r] = v;
      if (r == 0x26 && !(v & 0x80)) {
        std::memset(&s.io[0x10], 0, 0x16);
        for (auto& e : s.ends) e = 0;
      }
      const int ch = r == 0x14 ? 0 : r == 0x19 ? 1 : r == 0x1E ? 2 : r == 0x23 ? 3 : -1;
      if (ch >= 0 && (v & 0x80)) {
        static const int lengths[] = {0x11, 0x16, 0x1B, 0x20};
        const int most = ch == 2 ? 256 : 64;
        const bool loud = ch == 2 ? (s.io[0x1A] & 0x80) != 0 : (s.io[ch == 0 ? 0x12 : ch == 1 ? 0x17 : 0x21] & 0xF8) != 0;
        s.ends[ch] = !loud ? 0 : v & 0x40 ? s.clock + uint64_t(most - (s.io[lengths[ch]] & (most - 1))) * 16384 : ~uint64_t(0);
      }
      if ((r == 0x12 && !(v & 0xF8)) || (r == 0x1A && !(v & 0x80)) || (r == 0x17 && !(v & 0xF8)) || (r == 0x21 && !(v & 0xF8))) s.ends[r == 0x12 ? 0 : r == 0x17 ? 1 : r == 0x1A ? 2 : 3] = 0;
      return;
    }
    switch (r) {
      case 0x02:
        s.io[2] = v;
        if ((v & 0x81) == 0x81) s.serial = s.clock + 4096, plan();
        return;
      case 0x04: s.divider = s.clock; return;
      case 0x05: count(), s.io[5] = v, plan(); return;
      case 0x06: count(), s.io[6] = v; return;
      case 0x07: count(), s.io[7] = v, s.timer = s.clock, plan(); return;
      case 0x0F: s.io[0x0F] = v & 0x1F; return;
      case 0x40: {
        const bool was = s.io[0x40] & 0x80;
        if (late_ && was && !(v & 0x80)) s.io[0x41] = uint8_t((s.io[0x41] & ~4) | (s.ly == s.io[0x45] ? 4 : 0));
        s.io[0x40] = v;
        if (was != bool(v & 0x80)) s.ly = 0, s.part = 0, s.line = s.clock, plan();
        return;
      }
      case 0x41: s.io[0x41] = late_ ? uint8_t((v & 0x78) | (s.io[0x41] & 4)) : v; return;
      case 0x44: return;
      case 0x46:
        s.io[0x46] = v;
        for (int i = 0; i < 0xA0; ++i) s.oam[i] = get(uint16_t(v << 8 | i));
        return;
      case 0x4D: s.io[0x4D] = uint8_t((s.io[0x4D] & 0x80) | (v & 1)); return;
      case 0x55: {
        if (!s.colour) return;
        if (late_) {
          s.io[0x55] = 0xFF;
          if (s.blocks && !(v & 0x80)) s.io[0x55] = uint8_t(0x80 | (s.blocks - 1)), s.blocks = 0;
          else if (v & 0x80 && s.io[0x40] & 0x80) s.blocks = uint8_t((v & 0x7F) + 1);
          else for (int i = 0; i <= (v & 0x7F); ++i) block();
          return;
        }
        const uint16_t from = uint16_t((s.io[0x51] << 8 | s.io[0x52]) & 0xFFF0), to = uint16_t((s.io[0x53] << 8 | s.io[0x54]) & 0x1FF0);
        for (int i = 0; i < ((v & 0x7F) + 1) * 16; ++i) put(uint16_t(0x8000 | ((to + i) & 0x1FFF)), get(uint16_t(from + i)));
        return;
      }
      default: s.io[r] = v;
    }
  }

  void push(uint16_t v) {
    s.sp = uint16_t(s.sp - 2);
    put(uint16_t(s.sp + 1), uint8_t(v >> 8)), put(s.sp, uint8_t(v));
  }

  template <class W> void go(uint64_t until, W* watch);
  bool still_ = false;
  bool hold_ = false, held_ = false;  // the banks stay while a function of the recipe runs; one runs now
};

// --- The processor -------------------------------------------------------------------------------------------------

template <class W>
void GameBoy::go(uint64_t until, W* watch) {
  auto enter = [&](bool interrupt) {
    if (watch) {
      uint8_t r[kRegisters];
      registersTo(r);
      watch->now = s.clock;
      watch->enter(functionAt(s.pc), s.sp, interrupt, r, mapperNow());
    }
  };
  auto jumped = [&] {
    if (watch) {
      uint8_t r[kRegisters];
      registersTo(r);
      watch->now = s.clock;
      watch->jump(functionAt(s.pc), s.sp, r, mapperNow());
    }
  };
  auto rd = [&](uint16_t a) -> uint8_t {
    if (watch) {
      if (a >= 0x8000) watch->read(a);
      else watch->cartridge(functionAt(a));
    }
    wild += a < 0x0150;  // (where interrupts begin, and the cartridge's head)
    return get(a);
  };
  auto wr = [&](uint16_t a, uint8_t v) {
    if (watch) {
      watch->now = s.clock;
      if (a >= 0xFF10 && a < 0xFF40) watch->sound();
      else if (a >= 0xA000 && (a < 0xFF00 || a >= 0xFF80)) watch->write(a, v);
    }
    put(a, v);
  };
  auto fetch = [&]() -> uint8_t { return get(s.pc++); };
  auto word = [&]() -> uint16_t {
    const uint16_t v = uint16_t(get(s.pc) | get(uint16_t(s.pc + 1)) << 8);
    s.pc = uint16_t(s.pc + 2);
    return v;
  };
  auto pop = [&]() -> uint16_t {
    const uint16_t v = uint16_t(get(s.sp) | get(uint16_t(s.sp + 1)) << 8);
    s.sp = uint16_t(s.sp + 2);
    return v;
  };
  auto HL = [&] { return uint16_t(s.h << 8 | s.l); };
  auto setHL = [&](uint16_t v) { s.h = uint8_t(v >> 8), s.l = uint8_t(v); };
  auto flags = [&](bool z, bool n, bool h, bool c) { s.f = uint8_t(z << 7 | n << 6 | h << 5 | c << 4); };
  auto alu = [&](int op, uint8_t v) {
    const int a = s.a, carry = (s.f >> 4) & 1;
    int r;
    switch (op) {
      case 0: r = a + v, flags(!(r & 255), false, (a & 15) + (v & 15) > 15, r > 255), s.a = uint8_t(r); break;
      case 1: r = a + v + carry, flags(!(r & 255), false, (a & 15) + (v & 15) + carry > 15, r > 255), s.a = uint8_t(r); break;
      case 2: r = a - v, flags(!(r & 255), true, (a & 15) < (v & 15), r < 0), s.a = uint8_t(r); break;
      case 3: r = a - v - carry, flags(!(r & 255), true, (a & 15) < (v & 15) + carry, r < 0), s.a = uint8_t(r); break;
      case 4: s.a &= v, flags(!s.a, false, true, false); break;
      case 5: s.a ^= v, flags(!s.a, false, false, false); break;
      case 6: s.a |= v, flags(!s.a, false, false, false); break;
      default: r = a - v, flags(!(r & 255), true, (a & 15) < (v & 15), r < 0);
    }
  };
  auto getR = [&](int i) -> uint8_t {
    switch (i) {
      case 0: return s.b; case 1: return s.c; case 2: return s.d; case 3: return s.e;
      case 4: return s.h; case 5: return s.l; case 6: return rd(HL()); default: return s.a;
    }
  };
  auto setR = [&](int i, uint8_t v) {
    switch (i) {
      case 0: s.b = v; break; case 1: s.c = v; break; case 2: s.d = v; break; case 3: s.e = v; break;
      case 4: s.h = v; break; case 5: s.l = v; break; case 6: wr(HL(), v); break; default: s.a = v;
    }
  };
  auto getRR = [&](int i) -> uint16_t { return i == 0 ? uint16_t(s.b << 8 | s.c) : i == 1 ? uint16_t(s.d << 8 | s.e) : i == 2 ? HL() : s.sp; };
  auto setRR = [&](int i, uint16_t v) {
    if (i == 0) s.b = uint8_t(v >> 8), s.c = uint8_t(v);
    else if (i == 1) s.d = uint8_t(v >> 8), s.e = uint8_t(v);
    else if (i == 2) setHL(v);
    else {
      if (watch) watch->switched(s.sp, v);
      s.sp = v;
    }
  };
  auto cond = [&](int i) { return i == 0 ? !(s.f & 0x80) : i == 1 ? (s.f & 0x80) != 0 : i == 2 ? !(s.f & 0x10) : (s.f & 0x10) != 0; };
  auto rot = [&](int op, uint8_t v) -> uint8_t {
    const int carry = (s.f >> 4) & 1;
    int c;
    uint8_t r;
    switch (op) {
      case 0: c = v >> 7, r = uint8_t(v << 1 | c); break;
      case 1: c = v & 1, r = uint8_t(v >> 1 | c << 7); break;
      case 2: c = v >> 7, r = uint8_t(v << 1 | carry); break;
      case 3: c = v & 1, r = uint8_t(v >> 1 | carry << 7); break;
      case 4: c = v >> 7, r = uint8_t(v << 1); break;
      case 5: c = v & 1, r = uint8_t(v >> 1 | (v & 0x80)); break;
      case 6: c = 0, r = uint8_t(v << 4 | v >> 4); break;
      default: c = v & 1, r = uint8_t(v >> 1);
    }
    flags(!r, false, false, c);
    return r;
  };

  while (s.clock < until && !s.lost) {
    if (s.clock >= s.event) events();
    if (s.soon && --s.soon == 0) s.ime = true;  // (one instruction after EI: before the next one is begun)
    const uint8_t pending = s.io[0x0F] & s.zero[0x7F] & 0x1F;
    if (pending) {
      s.halt = false;
      if (s.ime && !s.soon && !still_) {
        int i = 0;
        while (!(pending & (1 << i))) ++i;
        s.io[0x0F] &= uint8_t(~(1 << i));
        s.ime = false;
        push(s.pc);
        s.pc = uint16_t(0x40 + i * 8);
        s.clock += 20 >> (s.fast ? 1 : 0);
        enter(true);
      }
    }
    if (s.halt || s.pc == kRest) {
      if (s.pc == kRest) s.halt = true;
      s.clock = std::max(s.clock + 1, std::min(until, s.event));
      continue;
    }
    if (s.pc >= 0x8000 && s.pc < 0xA000) { s.lost = true; break; }
    const uint8_t op = fetch();
    if (s.twice) s.twice = 0, s.pc = uint16_t(s.pc - 1);
    int cycles = 4;
    switch (op) {
      case 0x00: break;
      case 0x01: case 0x11: case 0x21: case 0x31: setRR(op >> 4, word()), cycles = 12; break;
      case 0x02: wr(getRR(0), s.a), cycles = 8; break;
      case 0x12: wr(getRR(1), s.a), cycles = 8; break;
      case 0x22: wr(HL(), s.a), setHL(uint16_t(HL() + 1)), cycles = 8; break;
      case 0x32: wr(HL(), s.a), setHL(uint16_t(HL() - 1)), cycles = 8; break;
      case 0x0A: s.a = rd(getRR(0)), cycles = 8; break;
      case 0x1A: s.a = rd(getRR(1)), cycles = 8; break;
      case 0x2A: s.a = rd(HL()), setHL(uint16_t(HL() + 1)), cycles = 8; break;
      case 0x3A: s.a = rd(HL()), setHL(uint16_t(HL() - 1)), cycles = 8; break;
      case 0x03: case 0x13: case 0x23: case 0x33: setRR(op >> 4, uint16_t(getRR(op >> 4) + 1)), cycles = 8; break;
      case 0x0B: case 0x1B: case 0x2B: case 0x3B: setRR(op >> 4, uint16_t(getRR(op >> 4) - 1)), cycles = 8; break;
      case 0x04: case 0x0C: case 0x14: case 0x1C: case 0x24: case 0x2C: case 0x34: case 0x3C: {
        const int i = op >> 3;
        const uint8_t v = uint8_t(getR(i) + 1);
        setR(i, v);
        s.f = uint8_t((s.f & 0x10) | (!v) << 7 | (!(v & 15)) << 5);
        cycles = i == 6 ? 12 : 4;
        break;
      }
      case 0x05: case 0x0D: case 0x15: case 0x1D: case 0x25: case 0x2D: case 0x35: case 0x3D: {
        const int i = op >> 3;
        const uint8_t v = uint8_t(getR(i) - 1);
        setR(i, v);
        s.f = uint8_t((s.f & 0x10) | (!v) << 7 | 0x40 | ((v & 15) == 15) << 5);
        cycles = i == 6 ? 12 : 4;
        break;
      }
      case 0x06: case 0x0E: case 0x16: case 0x1E: case 0x26: case 0x2E: case 0x36: case 0x3E: {
        const uint8_t v = fetch();
        setR(op >> 3, v), cycles = (op >> 3) == 6 ? 12 : 8;
        break;
      }
      case 0x07: case 0x0F: case 0x17: case 0x1F: s.a = rot(op >> 3, s.a), s.f &= 0x7F; break;
      case 0x08: {
        const uint16_t a = word();
        wr(a, uint8_t(s.sp)), wr(uint16_t(a + 1), uint8_t(s.sp >> 8)), cycles = 20;
        break;
      }
      case 0x09: case 0x19: case 0x29: case 0x39: {
        const int x = HL(), y = getRR(op >> 4), r = x + y;
        s.f = uint8_t((s.f & 0x80) | ((x & 0xFFF) + (y & 0xFFF) > 0xFFF) << 5 | (r > 0xFFFF) << 4);
        setHL(uint16_t(r)), cycles = 8;
        break;
      }
      case 0x10:
        fetch();
        if (s.io[0x4D] & 1 && s.colour) count(), s.fast = !s.fast, s.io[0x4D] = 0, s.clock += 8192, plan();
        break;
      case 0x18: {
        const int8_t d = int8_t(fetch());
        s.pc = uint16_t(s.pc + d), cycles = 12;
        break;
      }
      case 0x20: case 0x28: case 0x30: case 0x38: {
        const int8_t d = int8_t(fetch());
        cycles = 8;
        if (cond((op >> 3) & 3)) s.pc = uint16_t(s.pc + d), cycles = 12;
        break;
      }
      case 0x27: {
        int v = s.a;
        bool carry = s.f & 0x10;
        if (!(s.f & 0x40)) {
          if ((s.f & 0x20) || (v & 15) > 9) v += 6;
          if (carry || v > 0x9F) v += 0x60, carry = true;
        } else {
          if (s.f & 0x20) v = (v - 6) & 0xFF;
          if (carry) v -= 0x60;
        }
        s.a = uint8_t(v);
        s.f = uint8_t((s.f & 0x40) | (!s.a) << 7 | carry << 4);
        break;
      }
      case 0x2F: s.a = uint8_t(~s.a), s.f |= 0x60; break;
      case 0x37: s.f = uint8_t((s.f & 0x80) | 0x10); break;
      case 0x3F: s.f = uint8_t((s.f & 0x90) ^ 0x10); break;
      case 0x76:
        // (With no interrupt let in, but one waiting, the console does not stop, and reads the next byte twice: The Smurfs.)
        if (late_ && !s.ime && !s.soon && s.io[0x0F] & s.zero[0x7F] & 0x1F) s.twice = 1;
        else s.halt = true;
        break;
      case 0xC0: case 0xC8: case 0xD0: case 0xD8:
        cycles = 8;
        if (cond((op >> 3) & 3)) {
          s.pc = pop(), cycles = 20;
          if (watch) watch->left(s.sp);
        }
        break;
      case 0xC9: case 0xD9:
        s.pc = pop(), cycles = 16;
        if (op == 0xD9) s.ime = true, s.soon = 0;
        if (watch) watch->left(s.sp);
        break;
      case 0xC1: case 0xD1: case 0xE1: setRR((op >> 4) & 3, pop()), cycles = 12; break;
      case 0xF1: {
        const uint16_t v = pop();
        s.a = uint8_t(v >> 8), s.f = uint8_t(v & 0xF0), cycles = 12;
        break;
      }
      case 0xC5: case 0xD5: case 0xE5: push(getRR((op >> 4) & 3)), cycles = 16; break;
      case 0xF5: push(uint16_t(s.a << 8 | s.f)), cycles = 16; break;
      case 0xC2: case 0xCA: case 0xD2: case 0xDA: {
        const uint16_t a = word();
        cycles = 12;
        if (cond((op >> 3) & 3)) s.pc = a, cycles = 16, jumped();
        break;
      }
      case 0xC3: s.pc = word(), cycles = 16, jumped(); break;
      case 0xE9: s.pc = HL(), jumped(); break;
      case 0xC4: case 0xCC: case 0xD4: case 0xDC: {
        const uint16_t a = word();
        cycles = 12;
        if (cond((op >> 3) & 3)) push(s.pc), s.pc = a, cycles = 24, enter(false);
        break;
      }
      case 0xCD: {
        const uint16_t a = word();
        push(s.pc), s.pc = a, cycles = 24, enter(false);
        break;
      }
      case 0xC7: case 0xCF: case 0xD7: case 0xDF: case 0xE7: case 0xEF: case 0xF7: case 0xFF:
        // (An endless row of FF: it ran into empty space.)
        if (op == 0xFF && get(0x38) == 0xFF) { s.lost = true; break; }
        push(s.pc), s.pc = op & 0x38, cycles = 16, enter(false);
        break;
      case 0xC6: case 0xCE: case 0xD6: case 0xDE: case 0xE6: case 0xEE: case 0xF6: case 0xFE: alu((op >> 3) & 7, fetch()), cycles = 8; break;
      case 0xE0: wr(uint16_t(0xFF00 | fetch()), s.a), cycles = 12; break;
      case 0xF0: s.a = rd(uint16_t(0xFF00 | fetch())), cycles = 12; break;
      case 0xE2: wr(uint16_t(0xFF00 | s.c), s.a), cycles = 8; break;
      case 0xF2: s.a = rd(uint16_t(0xFF00 | s.c)), cycles = 8; break;
      case 0xEA: wr(word(), s.a), cycles = 16; break;
      case 0xFA: s.a = rd(word()), cycles = 16; break;
      case 0xE8: case 0xF8: {
        const int8_t d = int8_t(fetch());
        const uint16_t r = uint16_t(s.sp + d);
        flags(false, false, (s.sp & 15) + (d & 15) > 15, (s.sp & 255) + (d & 255) > 255);
        if (op == 0xE8) s.sp = r, cycles = 16;
        else setHL(r), cycles = 12;
        break;
      }
      case 0xF9: setRR(3, HL()), cycles = 8; break;
      case 0xF3: s.ime = false, s.soon = 0; break;
      case 0xFB: if (!s.ime && !s.soon) s.soon = 2; break;
      case 0xCB: {
        const uint8_t x = fetch();
        const int i = x & 7, bit = (x >> 3) & 7;
        const uint8_t v = getR(i);
        cycles = i == 6 ? 16 : 8;
        if (x < 0x40) setR(i, rot(bit, v));
        else if (x < 0x80) s.f = uint8_t((s.f & 0x10) | 0x20 | (!(v & (1 << bit))) << 7), cycles = i == 6 ? 12 : 8;
        else if (x < 0xC0) setR(i, uint8_t(v & ~(1 << bit)));
        else setR(i, uint8_t(v | (1 << bit)));
        break;
      }
      case 0xD3: case 0xDB: case 0xDD: case 0xE3: case 0xE4: case 0xEB: case 0xEC: case 0xED: case 0xF4: case 0xFC: case 0xFD: s.lost = true; break;
      default:
        if (op < 0x80) {
          const uint8_t v = getR(op & 7);
          setR((op >> 3) & 7, v), cycles = (op & 7) == 6 || ((op >> 3) & 7) == 6 ? 8 : 4;
        } else {
          alu((op >> 3) & 7, getR(op & 7)), cycles = (op & 7) == 6 ? 8 : 4;
        }
    }
    s.clock += uint64_t(cycles) >> (s.fast ? 1 : 0);
  }
}

// --- The file that comes out ----------------------------------------------------------------------------------------

std::vector<uint8_t> GameBoy::vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const {
  // Many games switch the third voice on and begin it once, when the console is switched on, and from then on only change its
  // pitch and its loudness (Kirby's Dream Land, one game in seven). A song that began without that had no bass. The same goes
  // for a loudness that is set only once: it counts again with every note.
  std::vector<ChipWrite> first, told;
  uint8_t was[0x20] = {};
  bool known = false;
  for (const ChipWrite& w : standing) {
    if (w.where < 0x40) first.push_back(w);
    else if (w.where < 0x60) was[w.where - 0x40] = w.value, known = true;
  }
  if (!known) return vgmOf(standing, writes, from, until, loop, clocksASecond(), 0x80, 4194304, 0xB3, {});
  for (ChipWrite& w : first) if (w.where == 2 || w.where == 7 || w.where == 0x11) w.value = was[w.where];
  uint8_t level = 0;  // how loud the third voice stands
  for (const ChipWrite& w : first) if (w.where == 12) level = w.value;
  const ChipWrite* touched = nullptr;  // the song's first word to the third voice, and the first on its loudness
  const ChipWrite* loudness = nullptr;
  for (const ChipWrite& w : writes) {
    if (w.time < from || w.where < 10 || w.where > 14) continue;
    if (!touched) touched = &w;
    if (w.where == 12) { loudness = &w; break; }
  }
  if (was[10] & 0x80) {
    // (It is begun without a sound: what still sounds at this moment belongs to the song before.)
    if (was[0x1E]) for (ChipWrite& w : first) if (w.where == 12) w.value = 0;
    for (size_t i = 0; i < first.size(); ++i) if (first[i].where == 10) first[i].value = 0x80;
    if (was[0x1E]) {
      uint8_t high = 0;
      for (const ChipWrite& w : first) if (w.where == 14) high = w.value;
      first.push_back({0, 14, uint8_t(0x80 | (high & 7))});
    }
  }
  // A song that never says how loud, or not at once: as loud as it stood.
  const bool late = was[10] & 0x80 && was[0x1E] && touched && (!loudness || double(loudness->time - touched->time) > clocksASecond() / 20);
  if (!late) return vgmOf(first, writes, from, until, loop, clocksASecond(), 0x80, 4194304, 0xB3, {});
  told.reserve(writes.size() + 1);
  for (const ChipWrite& w : writes) {
    if (&w == touched) told.push_back({w.time, 12, level});
    told.push_back(w);
  }
  return vgmOf(first, told, from, until, loop, clocksASecond(), 0x80, 4194304, 0xB3, {});
}

} // namespace

std::unique_ptr<ChipMachine> gameBoy(std::shared_ptr<const std::vector<uint8_t>> rom, bool late) {
  if (!rom || rom->size() < 0x8000) return nullptr;
  return std::make_unique<GameBoy>(std::move(rom), late);
}

} // namespace gamemusic
