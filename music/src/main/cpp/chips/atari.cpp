// Atari's consoles without a picture and without sound, for watching what a game does with its sound chip (watch.h).
//
// The writes the search sees: TIA (2600, 7800) 0x15-0x1A, its own registers; POKEY (5200, some 7800 cartridges) 0x40-0x4F;
// 0xE00 and 0xF00 a note (mos.h).
#include "mos.h"

namespace gamemusic {

namespace {

constexpr double kTiaVoice = 3579545.0 / 114;  // what the TIA's voices divide, a second

// How high the TIA plays (128 a semitone), 0 = nothing or no tone; 0x8000 on: a noise.
int tiaPitch(uint8_t control, uint8_t divider) {
  static const int cycle[16] = {0, 15, -465, -465, 2, 2, 31, 31, -511, 31, 31, 0, 6, 6, 93, 93};
  const int c = cycle[control & 15];
  if (!c) return 0;
  return c < 0 ? 0x8000 | (control & 15) << 8 | (divider & 31) : halfTones(kTiaVoice / ((divider & 31) + 1) / c);
}
// How high one of POKEY's voices plays. r: its sixteen registers.
int pokeyPitch(const uint8_t* r, int c, double clock, int& loud) {
  const uint8_t control = r[c * 2 + 1], all = r[8];
  loud = control & 0x10 ? 0 : control & 15;
  const bool joined = c & 1 ? all & (c == 1 ? 0x10 : 0x08) : false, upper = c & 1 ? false : (all & (c == 0 ? 0x10 : 0x08)) != 0;
  if (upper) { loud = 0; return 0; }  // (the lower half of a pair: the other one is heard)
  const bool fast = all & (c == 0 || (joined && c == 1) ? 0x40 : c == 2 || (joined && c == 3) ? 0x20 : 0);
  const int low = r[joined ? (c - 1) * 2 : c * 2], n = joined ? r[c * 2] << 8 | low : low;
  const double base = fast ? clock : all & 1 ? clock / 114 : clock / 28;
  const double hertz = base / 2 / (n + (fast ? joined ? 7 : 4 : 1));
  if (hertz > 14000) loud = 0;
  const int kind = control >> 5;
  if (kind == 0 || kind == 4) return 0x8000 | kind << 8 | (n & 0xFF);
  return halfTones(kind == 6 ? hertz / 7.5 : kind == 1 || kind == 3 ? hertz / 15.5 : kind == 2 ? hertz / 7.5 : hertz);
}

// The 2600's and 7800's go-between: 128 bytes of memory, a timer, the switches.
struct Riot {
  uint64_t set;     // when the timer was set (in its own clocks)
  uint32_t every;   // clocks in one step
  uint8_t value;
  uint8_t ram[0x80];
};
uint8_t riotTimer(const Riot& r, uint64_t now) {
  const uint64_t past = now - r.set, steps = past / std::max(1u, r.every);
  if (steps < r.value) return uint8_t(r.value - steps);
  return uint8_t(0xFF - (past - uint64_t(r.value) * r.every));  // (over: it goes on with every clock)
}

// --- The Atari 7800 --------------------------------------------------------------------------------------------------

struct A7800Core : MosCore {
  uint64_t line0;           // when this line began, in halves of a clock
  uint16_t line;
  uint32_t frame;
  uint8_t maria[0x20], tia[0x20];
  uint8_t pokey[0x10];
  bool struck, blank;
  uint16_t list;            // the list of the picture's zones: where it is read
  int8_t left;              // lines of the zone still to come
  bool drawing;
  uint8_t bank;             // of a big cartridge, at 8000 (or where its kind has it)
  uint8_t fire, reset;
  uint32_t draws;           // random numbers POKEY gave
  uint8_t tiaWas[2];        // the TIA's voices beside a POKEY's four: how loud at the last look, and what they played
  uint16_t tiaTone[2];
  Riot riot;
  uint8_t ram[0x1000];      // from 1800
  uint8_t more[0x4000];     // the cartridge's own, at 4000
};

class Atari7800 final : public MosMachine<Atari7800> {
public:
  int loose() const override { return 1; }  // (its tones are out of tune: what sings cannot be told, see prune)
  static constexpr uint16_t kRest = 0x3FF0;  // (nothing lies there)
  enum Kind { Plain, Super, SuperRam, SuperRom, SuperSix, Absolute, Activision };

  explicit Atari7800(std::shared_ptr<const std::vector<uint8_t>> file, bool pal) : file_(std::move(file)) {
    const auto& f = *file_;
    const bool head = f.size() > 128 && !std::memcmp(f.data() + 1, "ATARI7800", 9);
    rom_ = f.data() + (head ? 128 : 0), size_ = f.size() - (head ? 128 : 0);
    int type = head ? f[53] << 8 | f[54] : 0;
    pal_ = head ? (f[57] & 1) != 0 : pal;
    if (!head) {
      // (A copy without a head says nothing: its size, and what its program writes to, do.)
      size_t bank = 0, low = 0;
      for (size_t i = 0; i + 2 < size_; ++i) {
        if (rom_[i] != 0x8D && rom_[i] != 0x8E && rom_[i] != 0x9D) continue;
        bank += rom_[i + 2] == 0xFF && rom_[i + 1] >= 0x80 && rom_[i + 1] < 0x88;
        low += rom_[i + 2] == 0x40 && (rom_[i + 1] == 0x08 || rom_[i + 1] == 0x0F);
        fourth_ += rom_[i + 2] == 0x04 && rom_[i + 1] >= 0x50 && rom_[i + 1] < 0x60;
      }
      static const uint8_t hornet[] = {0xE0, 0xE2, 0x72, 0xFF, 0x00, 0xF3};  // (the only game on its board)
      if (size_ == 0x10000 && !std::memcmp(rom_ + size_ - 6, hornet, 6)) type = 0x200;
      else if (size_ == 0x20000 && bank && rom_[0x1DFF8] == 0xFF && rom_[0x1DFF9] == 0xF7) type = 0x100;
      else if (size_ == 0x24000) type = 0x0A;
      else if (size_ > 0xC000) type = low ? 0x03 : 0x06;
      else type = low && size_ <= 0x8000 ? 1 : 0;
      if (fourth_ >= 2) type |= 0x40;
    }
    kind_ = type & 0x100 ? Activision : type & 0x200 ? Absolute : !(type & 2) ? Plain : type & 8 ? SuperRom : type & 4 ? SuperRam : type & 0x10 ? SuperSix : Super;
    low_ = type & 1, fourth_ = type & 0x40 ? 1 : 0;
    good_ = size_ >= 0x1000 && size_ <= (1 << 20) && (kind_ != Plain || size_ <= 0xC000 || size_ == 0x10000);
    if (kind_ == Activision && size_ < 0x20000) good_ = false;
    if (good_) power(), good_ = s.pc >= 0x4000 && !(get(s.pc) == 0xFF && get(uint16_t(s.pc + 1)) == 0xFF);
  }
  bool good() const { return good_; }

  void power() override {
    std::memset(static_cast<void*>(&s), 0, sizeof s);
    writes_.clear();
    s.sp = 0xFF, s.p = 0x24, s.blank = true, s.riot.every = 1024, s.riot.value = 0xFF;
    s.pc = uint16_t(get(0xFFFC) | get(0xFFFD) << 8);
    s.event = 113;
    // (Memory at 4000 or the bank before the last? What a game never writes to stays what the cartridge has there.)
    if (kind_ == SuperRam && size_ >= 0x8000) std::memcpy(s.more, rom_ + size_ - 0x8000, sizeof s.more);
  }
  double clocksASecond() const override { return pal_ ? 1773447.0 : 1789772.5; }
  double clocksAFrame() const override { return 113.5 * lines(); }
  void sit(int hands, int) override { hands_ = hands; }
  int hands() const override { return hands_; }
  void poke(uint16_t address, uint8_t value) override { put(address, value); }
  uint8_t peek(uint16_t address) const override { return ramHere(address) ? const_cast<Atari7800*>(this)->get(address) : 0; }
  std::pair<const uint8_t*, size_t> program() const { return {rom_, size_}; }
  bool reaches(size_t from, uint32_t function) const {
    if (kind_ == Plain || (function >> 16) == 0xFF) return true;
    return from >> 14 == (function >> 16) || from >= size_ - 0x4000 || (kind_ == Activision && from >= 0x18000);
  }
  uint8_t cartridge(uint32_t where) const override {
    const uint16_t a = uint16_t(where);
    if (a < 0x4000) return ramHere(a) ? const_cast<Atari7800*>(this)->get(a) : 0;
    const uint32_t bank = where >> 16;
    return bank == 0xFF || kind_ == Plain ? romAt(a, s.bank) : rom_[(size_t(bank) << 14 | (a & 0x3FFF)) % size_];
  }
  uint64_t mapperNow() const { return s.bank; }
  void mapperTo(uint64_t v) { s.bank = uint8_t(v); }

  void heard(const ChipWrite& w) override { sound(w.where, w.value); }
  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    for (uint16_t r = 0x15; r <= 0x1A; ++r) out.push_back({0, r, s.tia[r]});
    if (low_ || fourth_) for (uint16_t r = 0; r < 9; ++r) out.push_back({0, uint16_t(0x40 | r), s.pokey[r]});
    if (low_ || fourth_) out.push_back({0, 0x4F, s.pokey[15]});
    return out;
  }
  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const override {
    const bool pokey = low_ || fourth_;
    auto memory = [](const ChipWrite& w, std::vector<uint8_t>& out) {
      if (w.where >= 0x15 && w.where <= 0x1A) out.insert(out.end(), {0x4A, uint8_t(w.where), w.value});
      else if (w.where >= 0x40 && w.where < 0x50) out.insert(out.end(), {0xBB, uint8_t(w.where & 15), w.value});
      return true;
    };
    auto out = vgmOf(standing, writes, from, until, loop, clocksASecond(), 0x100, uint32_t(clocksASecond() * 2), 0x4A, memory);
    if (pokey) for (int i = 0; i < 4; ++i) out[size_t(0xB0 + i)] = uint8_t(uint32_t(clocksASecond()) >> (8 * i));
    return out;
  }

  // --- For the processor ---
  bool nmi() {
    const bool on = s.struck;
    s.struck = false;
    return on;
  }
  bool nowhere(uint16_t a) const { return (a < 0x4000 && !ramHere(a)) || a == 0xFFFF; }
  uint32_t slow(uint16_t a) const { return a < 0x20 || (a >= 0x280 && a < 0x300) ? 1 : 0; }
  bool ramHere(uint16_t a) const {
    if (a < 0x200) return (a & 0xFF) >= 0x40;
    if (a >= 0x1800 && a < 0x2800) return true;
    return (a >= 0x480 && a < 0x500) || (a >= 0x4000 && a < 0x8000 && kind_ == SuperRam);
  }
  uint16_t ramAt(uint16_t a) const { return a >= 0x2000 && a < 0x2200 && (a & 0xFF) >= 0x40 ? uint16_t(a & 0x1FF) : a; }
  uint32_t functionAt(uint16_t a) const {
    if (kind_ == Plain || a < 0x4000) return a;
    if (kind_ == Activision) return a >= 0xA000 && a < 0xE000 ? uint32_t(s.bank & 7) << 16 | a : 0xFFu << 16 | a;
    if (kind_ == Absolute) return a < 0x8000 ? uint32_t(s.bank & 1) << 16 | a : 0xFFu << 16 | a;
    return a >= 0x8000 && a < 0xC000 ? uint32_t(window()) << 16 | a : 0xFFu << 16 | a;
  }
  uint32_t cartridgeAt(uint16_t a) const { return functionAt(a); }
  bool soundAt(uint16_t a, uint8_t) const { return (a & 0xFFE0) == 0 ? a >= 0x15 && a <= 0x1A : (low_ && a >= 0x4000 && a < 0x4010) || (fourth_ && a >= 0x450 && a < 0x460); }

  uint8_t get(uint16_t a) {
    if (a >= 0x4000) {
      if (a < 0x8000 && kind_ == SuperRam) return s.more[a & 0x3FFF];
      if (low_ && a < 0x4010) return pokeyIn(a & 15);
      return romAt(a, s.bank);
    }
    if (a < 0x200) {
      if ((a & 0xFF) >= 0x40) return s.ram[0x800 + a];
      return (a & 0xFF) < 0x20 ? tiaIn(a & 0x1F) : (a & 0x1F) == 8 ? uint8_t(s.blank ? 0x80 : 0) : 0;
    }
    if (a >= 0x1800 && a < 0x2800) return s.ram[a - 0x1800];
    if (a >= 0x480 && a < 0x500) return s.riot.ram[a & 0x7F];
    if (a >= 0x280 && a < 0x300) return riotIn(a);
    if (fourth_ && a >= 0x450 && a < 0x460) return pokeyIn(a & 15);
    return 0xFF;
  }
  void put(uint16_t a, uint8_t v) {
    if (a >= 0x4000) {
      if (a < 0x8000 && kind_ == SuperRam) s.more[a & 0x3FFF] = v;
      else if (low_ && a < 0x4010) writes_.push_back({s.clock, uint16_t(0x40 | (a & 15)), v}), sound(uint16_t(0x40 | (a & 15)), v);
      else if (!held_) board(a, v);
      return;
    }
    if (a < 0x200) {
      const uint8_t b = uint8_t(a);
      if (b >= 0x40) { s.ram[0x800 + a] = v; return; }
      if (b < 0x20) {
        if (b >= 0x15 && b <= 0x1A) writes_.push_back({s.clock, b, v});
        sound(b, v);
        return;
      }
      s.maria[b & 0x1F] = v;
      if (b == 0x24) s.clock = std::max(s.clock, s.event);  // (the rest of the line)
      return;
    }
    if (a >= 0x1800 && a < 0x2800) s.ram[a - 0x1800] = v;
    else if (a >= 0x480 && a < 0x500) s.riot.ram[a & 0x7F] = v;
    else if (fourth_ && a >= 0x450 && a < 0x460) writes_.push_back({s.clock, uint16_t(0x40 | (a & 15)), v}), sound(uint16_t(0x40 | (a & 15)), v);
    else if (a >= 0x280 && a < 0x300 && (a & 0x14) == 0x14) {
      static const uint32_t every[] = {1, 8, 64, 1024};
      s.riot.set = riotClock(), s.riot.every = every[a & 3], s.riot.value = v;
    }
  }
  void events() {
    while (s.clock * 2 >= s.line0 + 227) {
      s.line0 += 227;
      if (++s.line >= lines()) s.line = 0, ++s.frame, press();
      picture();
    }
    s.event = (s.line0 + 228) / 2;
    listen();
  }

  A7800Core s;

private:
  std::shared_ptr<const std::vector<uint8_t>> file_;
  const uint8_t* rom_ = nullptr;
  size_t size_ = 0, fourth_ = 0;
  Kind kind_ = Plain;
  bool pal_ = false, low_ = false, good_ = false;
  int hands_ = 0;

  int lines() const { return pal_ ? 312 : 262; }
  size_t window() const { return ((s.bank + (kind_ == SuperRom ? 1u : 0u)) & 0xFF) % std::max<size_t>(1, size_ >> 14); }
  uint8_t romAt(uint16_t a, uint8_t bank) const {
    switch (kind_) {
      case Plain: { const size_t from = 0x10000 - size_; return a >= from ? rom_[a - from] : 0xFF; }
      case Absolute: return a < 0x8000 ? rom_[size_t(bank & 1) << 14 | (a & 0x3FFF)] : rom_[size_ - 0x8000 + (a & 0x7FFF)];
      case Activision:
        if (a >= 0xE000) return rom_[0x1C000 + (a & 0x1FFF)];
        if (a >= 0xA000) return rom_[size_t(bank & 7) << 14 | ((a - 0xA000) & 0x3FFF)];
        return rom_[(a < 0x6000 ? 0x1A000 : a < 0x8000 ? 0x18000 : 0x1E000) + (a & 0x1FFF)];
      default:
        if (a >= 0xC000) return rom_[size_ - 0x4000 + (a & 0x3FFF)];
        if (a >= 0x8000) return rom_[window() << 14 | (a & 0x3FFF)];
        return kind_ == SuperRom ? rom_[a & 0x3FFF] : rom_[(size_ >= 0x8000 ? size_ - 0x8000 : 0) + (a & 0x3FFF)];
    }
  }
  void board(uint16_t a, uint8_t v) {
    if (kind_ == Activision) { if (a >= 0xFF80 && a < 0xFF88) s.bank = a & 7; }
    else if (kind_ == Absolute) { if (a == 0x8000 && (v == 1 || v == 2)) s.bank = uint8_t(v - 1); }
    else if (kind_ != Plain && a >= 0x8000 && a < 0xC000) s.bank = v;
  }
  uint64_t riotClock() const { return s.clock * 2 / 3; }
  uint8_t riotIn(uint16_t a) {
    if (a & 4) return a & 1 ? uint8_t(riotClock() - s.riot.set >= uint64_t(s.riot.value) * s.riot.every ? 0xC0 : 0) : riotTimer(s.riot, riotClock());
    switch (a & 3) {
      case 0: return 0xFF;                                      // (nobody moves a stick)
      case 2: return uint8_t(0x3F & (s.reset ? ~1 : 0xFF));     // the switches: "reset" begins a game
      default: return 0;
    }
  }
  uint8_t tiaIn(int r) const {
    if (r == 0x0C || r == 0x0D) return s.fire && r == 0x0C ? 0 : 0x80;
    if (r >= 0x08 && r < 0x0C) return s.fire && r < 0x0A ? 0x80 : 0;
    return 0;
  }
  uint8_t pokeyIn(int r) {
    if (r == 0x0A) {  // chance
      uint32_t x = ++s.draws * 2654435761u + uint32_t(s.clock);
      x ^= x >> 13, x *= 1540483477u, x ^= x >> 15;
      return uint8_t(x >> 8);
    }
    return 0xFF;
  }
  void sound(int where, uint8_t v) {
    if (where >= 0x40) s.pokey[where & 15] = v;
    else s.tia[where & 0x1F] = v;
    if (where >= 0x40 || (where >= 0x15 && where <= 0x1A)) s.dirty = s.clock + 1;
  }
  void listen() {
    if (!s.dirty || s.clock < s.dirty + 2100) return;
    s.dirty = 0;
    for (int c = 0; c < 2; ++c) {
      const int loud = s.tia[0x19 + c] & 15, pitch = tiaPitch(s.tia[0x15 + c], s.tia[0x17 + c]);
      pair(c, pitch ? loud : 0, pitch);
    }
    if (low_ || fourth_) for (int c = 0; c < 4; ++c) {
      int loud = 0;
      const int pitch = pokeyPitch(s.pokey, c, clocksASecond(), loud);
      voice(c, loud, pitch);
    }
  }
  // (With a POKEY there are six voices: the TIA's two come after its four.)
  void pair(int c, int loud, int pitch) {
    if (!low_ && !fourth_) { voice(c, loud, pitch); return; }
    if (loud && (loud >= s.tiaWas[c] + 3 || !s.tiaWas[c] || std::abs(pitch - int(s.tiaTone[c])) > 90)) {
      s.tiaTone[c] = uint16_t(pitch);
      writes_.push_back({s.clock, 0xE00, uint8_t(pitch >> 8)}), writes_.push_back({s.clock, uint16_t(0xF04 + c), uint8_t(pitch)});
    }
    s.tiaWas[c] = uint8_t(loud);
  }

  // The picture's lines: its lists are read only for the interrupts they ask for.
  void picture() {
    const int top = 16, bottom = pal_ ? 308 : 258;
    if (s.line == bottom) s.blank = true, s.drawing = false;
    if (s.line == top) {
      s.blank = false;
      s.drawing = (s.maria[0x1C] & 0x60) == 0x40;
      s.list = uint16_t(s.maria[0x0C] << 8 | s.maria[0x10]);
      if (s.drawing) zone();
    } else if (s.drawing && --s.left < 0) {
      s.list = uint16_t(s.list + 3);
      zone();
    }
  }
  void zone() {
    const uint8_t first = get(s.list);
    s.left = int8_t(first & 15);
    if ((first & 0x80) && (s.maria[0x1C] & 0x60) == 0x40) s.struck = true;  // (not while the picture is off)
  }
  void press() {
    s.fire = s.reset = 0;
    if (hands_ == kNobody) return;
    if (hands_) {
      const uint64_t every = hands_ & 1 ? 45 : 90;
      if (s.frame < 420 || s.frame % every >= 8) return;
      const uint32_t l = lot(s.frame / every, hands_);
      s.reset = l < 8, s.fire = l >= 12;
      return;
    }
    if (s.frame <= 700) return;
    const uint32_t t = (s.frame - 700) % 240;
    if (t < 8) s.reset = 1;
    else if (t >= 120 && t < 128) s.fire = 1;
  }
};

// --- The Atari 2600 --------------------------------------------------------------------------------------------------
// Its program draws every line itself and sets its two voices once a picture; nothing interrupts it.

struct A2600Core : MosCore {
  uint64_t line0;           // when this line began
  uint32_t lines;           // so many since power()
  uint32_t draws;           // random numbers the cartridge gave
  uint8_t tia[0x40];
  uint8_t io[4];
  uint8_t bank[4];          // which of its pages the cartridge shows, in each of its windows
  uint8_t fire, reset;
  uint64_t dpc;
  uint8_t fetch[8][8];      // of a DPC: the way each of its pointers goes (low, high, top, bottom, flag, is music, counter)
  Riot riot;
  uint8_t more[0x800];      // the cartridge's own memory
};

class Atari2600 final : public MosMachine<Atari2600> {
public:
  int loose() const override { return 1; }
  static constexpr uint16_t kRest = 0x02F0;  // (the switches lie there, no program)
  enum Kind { Plain, F8, F6, F4, Eights, Sixes, Tiger, Decathlon, Cbs, Comma, Ua, Mega, Dpc };

  explicit Atari2600(std::shared_ptr<const std::vector<uint8_t>> file, bool pal) : file_(std::move(file)), pal_(pal) {
    rom_ = file_->data(), size_ = file_->size();
    if (size_ < 0x400 || size_ > 0x80000) return;
    // Which board a cartridge has nothing says: its size does, and what its program reaches for.
    size_t e0 = 0, e7 = 0, f8 = 0, x3f = 0, ua = 0, low = 0;
    for (size_t i = 0; i + 2 < size_; ++i) {
      const uint8_t op = rom_[i];
      if (op == 0x85 && rom_[i + 1] == 0x3F) ++x3f;
      if (op != 0xAD && op != 0x8D && op != 0x2C && op != 0x0C && op != 0xAC && op != 0xAE && op != 0x8E && op != 0x8C) continue;
      const int to = rom_[i + 1] | rom_[i + 2] << 8;
      if ((to & 0xFFF) >= 0xFE0 && (to & 0xFFF) <= 0xFF7 && to & 0x1000) ++((to & 0xFFF) <= 0xFEB ? e7 : e0);
      if (to & 0x1000 && ((to & 0xFFF) == 0xFF8 || (to & 0xFFF) == 0xFF9)) ++f8;
      if (to == 0x240 || to == 0x220) ++ua;
      if (op == 0x20 && (to & 0xE000) == 0xC000) ++low;
    }
    for (size_t i = 0; i + 2 < size_; ++i) if (rom_[i] == 0x20 && rom_[i + 2] >= 0xD0 && rom_[i + 2] < 0xE0) ++low;
    if (size_ <= 0x1000) kind_ = size_ <= 0x800 && comma() ? Comma : size_ == 0x1000 && comma() ? Comma : Plain;
    else if (size_ >= 0x2800 && size_ < 0x2900) kind_ = Dpc;
    else if (size_ < 0x3000) kind_ = size_ == 0x1800 ? Plain : ua >= 2 && !f8 ? Ua : e0 + e7 > f8 + 1 ? Eights : x3f >= 2 && x3f > f8 ? Tiger : !f8 && low >= 3 ? Decathlon : F8;
    else if (size_ < 0x4000) kind_ = Cbs;
    else if (size_ < 0x8000) kind_ = e7 > f8 + 1 ? Sixes : x3f >= 4 && x3f > f8 ? Tiger : F6;
    else if (size_ < 0x10000) kind_ = x3f >= 4 && x3f > f8 ? Tiger : F4;
    else if (size_ == 0x10000) kind_ = x3f >= 4 ? Tiger : Mega;
    else kind_ = Tiger;
    // (128 bytes of memory beside: the same bytes twice where the cartridge has none to show.)
    if (kind_ == F8 || kind_ == F6 || kind_ == F4) {
      super_ = true;
      for (size_t b = 0; b + 0x1000 <= size_ && super_; b += 0x1000) super_ = std::equal(rom_ + b, rom_ + b + 0x80, rom_ + b + 0x80);
    }
    good_ = true;
    // (Guessed wrong? Then its program soon runs into nothing: the other boards of its size in turn.)
    const auto runs = [&] { power(), run(uint64_t(0.6 * clocksASecond()), nullptr); return !s.lost; };
    if (size_ > 0x1000 && kind_ != Dpc && !runs()) {
      const Kind guess = kind_;
      const bool had = super_;
      for (const Kind other : {F8, Decathlon, Sixes, Eights, Cbs, F6, F4, Ua, Tiger, Comma, Plain}) {
        const bool small = other == F8 || other == Decathlon || other == Ua || other == Eights, big = other == F4;
        if (other == guess || (small && size_ > 0x2800) || (big && size_ != 0x8000) || (other == F6 && size_ != 0x4000) || (other == Cbs && size_ < 0x3000)) continue;
        kind_ = other, super_ = false;
        if (runs()) break;
        kind_ = guess, super_ = had;
      }
    }
    power();
  }
  bool good() const { return good_; }

  void power() override {
    std::memset(static_cast<void*>(&s), 0, sizeof s);
    writes_.clear();
    s.sp = 0xFF, s.p = 0x24, s.riot.every = 1024, s.riot.value = 0xFF, s.event = kLine, s.io[0] = 0xFF;
    const uint8_t last = uint8_t(size_ / 0x1000 ? size_ / 0x1000 - 1 : 0);
    s.bank[0] = kind_ == F8 || kind_ == F6 || kind_ == F4 || kind_ == Cbs || kind_ == Mega ? last : kind_ == Dpc ? 1 : kind_ == Eights ? 4 : 0;
    if (kind_ == Eights) s.bank[1] = 5, s.bank[2] = 6;
    s.pc = uint16_t(look(0xFFFC) | look(0xFFFD) << 8);
    if (kind_ == Dpc) s.draws = 1;
  }
  double clocksASecond() const override { return pal_ ? 1182298.0 : 1193181.7; }
  double clocksAFrame() const override { return double(kLine) * (pal_ ? 312 : 262); }
  void sit(int hands, int) override { hands_ = hands; }
  int hands() const override { return hands_; }
  void poke(uint16_t address, uint8_t value) override { put(address, value); }
  uint8_t peek(uint16_t address) const override { return ramHere(address) ? s.riot.ram[address & 0x7F] : 0; }
  std::pair<const uint8_t*, size_t> program() const { return {rom_, size_}; }
  bool reaches(size_t from, uint32_t function) const {
    if (kind_ == Plain || kind_ == Comma || kind_ == Tiger || kind_ == Eights || kind_ == Sixes || (function >> 16) == 0xFF) return true;
    return from >> 12 == function >> 16;
  }
  uint8_t cartridge(uint32_t where) const override {
    const uint16_t a = uint16_t(where);
    if (!(a & 0x1000)) return ramHere(a) ? s.riot.ram[a & 0x7F] : 0;
    const uint32_t bank = where >> 16;
    if (bank == 0xFF || kind_ == Plain || kind_ == Comma) return look(a);
    const size_t each = kind_ == Eights ? 0x400 : kind_ == Sixes || kind_ == Tiger ? 0x800 : 0x1000;
    return rom_[(size_t(bank) * each | (a & (each - 1))) % size_];
  }
  uint64_t mapperNow() const { return uint64_t(s.bank[0]) | uint64_t(s.bank[1]) << 8 | uint64_t(s.bank[2]) << 16 | uint64_t(s.bank[3]) << 24; }
  void mapperTo(uint64_t v) { for (int i = 0; i < 4; ++i) s.bank[i] = uint8_t(v >> (8 * i)); }

  void heard(const ChipWrite& w) override { sound(w.where, w.value); }
  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    for (uint16_t r = 0x15; r <= 0x1A; ++r) out.push_back({0, r, s.tia[r]});
    return out;
  }
  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const override {
    auto memory = [](const ChipWrite& w, std::vector<uint8_t>& out) {
      if (w.where >= 0x15 && w.where <= 0x1A) out.insert(out.end(), {0x4A, uint8_t(w.where), w.value});
      return true;
    };
    return vgmOf(standing, writes, from, until, loop, clocksASecond(), 0x100, uint32_t(clocksASecond() * 3), 0x4A, memory);
  }

  // --- For the processor ---
  bool nowhere(uint16_t a) const { return !(a & 0x1000) && !ramHere(a); }
  bool ramHere(uint16_t a) const { return (a & 0x1280) == 0x80; }
  uint16_t ramAt(uint16_t a) const { return ramHere(a) ? uint16_t(0x80 | (a & 0x7F)) : a; }
  uint32_t functionAt(uint16_t a) const {
    if (!(a & 0x1000)) return a;
    switch (kind_) {
      case Plain: case Comma: return a;
      case Decathlon: return uint32_t(a & 0x2000 ? 0 : 1) << 16 | a;
      case Eights: { const int slot = (a & 0xFFF) >> 10; return uint32_t(slot == 3 ? 0xFF : s.bank[slot]) << 16 | a; }
      case Sixes: case Tiger: return uint32_t(a & 0x800 ? 0xFF : s.bank[0]) << 16 | a;
      default: return uint32_t(s.bank[0]) << 16 | a;
    }
  }
  uint32_t cartridgeAt(uint16_t a) const { return functionAt(a); }
  bool soundAt(uint16_t a, uint8_t) const { return !(a & 0x1080) && (a & 0x3F) >= 0x15 && (a & 0x3F) <= 0x1A; }

  uint8_t get(uint16_t a) {
    if (a & 0x1000) {
      if (!held_) board(a);
      if (kind_ == Dpc && (a & 0xFFF) < 0x40) return dpcIn(a & 0x3F);
      return look(a);
    }
    if (a & 0x80) return a & 0x200 ? riotIn(a) : s.riot.ram[a & 0x7F];
    const int r = a & 15;
    if (r == 12) return s.fire ? 0x0C : 0x8C;
    return uint8_t(r == 13 || (r >= 8 && r < 12) ? 0x80 | r : r);  // (nothing touches; what else lies on the wires)
  }
  void put(uint16_t a, uint8_t v) {
    if (a & 0x1000) {
      if (!held_) board(a);
      const uint16_t at = a & 0xFFF;
      if (super_ && at < 0x80) s.more[at] = v;
      else if (kind_ == Cbs && at < 0x100) s.more[at] = v;
      else if (kind_ == Comma && at >= 0x400 && at < 0x800) s.more[at & 0x3FF] = v;
      else if (kind_ == Sixes && at < 0x400 && s.bank[0] == 7) s.more[at] = v;
      else if (kind_ == Sixes && at >= 0x800 && at < 0x900) s.more[0x400 + (size_t(s.bank[1] & 3) << 8) + (at & 0xFF)] = v;
      else if (kind_ == Dpc && at >= 0x40 && at < 0x80) dpcOut(at & 0x3F, v);
      return;
    }
    if (a & 0x80) {
      if (!(a & 0x200)) { s.riot.ram[a & 0x7F] = v; return; }
      if ((a & 0x14) == 0x14) {
        static const uint32_t every[] = {1, 8, 64, 1024};
        s.riot.set = s.clock, s.riot.every = every[a & 3], s.riot.value = v;
      } else if (!(a & 4)) s.io[a & 3] = v;
      return;
    }
    if (kind_ == Tiger && (a & 0xFF) == 0x3F) { if (!held_) s.bank[0] = uint8_t(v % std::max<size_t>(1, size_ >> 11)); }
    if (kind_ == Ua && !held_) board(a);
    const int r = a & 0x3F;
    if (r >= 0x15 && r <= 0x1A) writes_.push_back({s.clock, uint16_t(r), v});
    sound(r, v);
    if (r == 2) s.clock = std::max(s.clock, s.event);  // (the rest of the line)
  }
  void events() {
    while (s.clock >= s.line0 + kLine) {
      s.line0 += kLine;
      if (++s.lines % (pal_ ? 312 : 262) == 0) press();
    }
    s.event = s.line0 + kLine;
    listen();
  }

  A2600Core s;

private:
  static constexpr uint64_t kLine = 76;
  std::shared_ptr<const std::vector<uint8_t>> file_;
  const uint8_t* rom_ = nullptr;
  size_t size_ = 0;
  Kind kind_ = Plain;
  bool pal_ = false, super_ = false, good_ = false;
  int hands_ = 0;

  // (CommaVid's cartridges have memory where others have nothing: they write to F400 and above, and hold little there.)
  bool comma() const {
    size_t to = 0;
    for (size_t i = 0; i + 2 < size_; ++i) to += (rom_[i] == 0x9D || rom_[i] == 0x99 || rom_[i] == 0x8D) && rom_[i + 2] >= 0xF4 && rom_[i + 2] < 0xF8;
    return to >= 2;
  }
  uint8_t look(uint16_t a) const {
    const uint16_t at = a & 0xFFF;
    switch (kind_) {
      case Plain: return size_ == 0x1800 ? rom_[at] : rom_[at % size_];
      case Comma: return at < 0x400 ? s.more[at] : rom_[at % size_];
      case Decathlon: return rom_[(size_t(a & 0x2000 ? 0 : 1) << 12 | at) % size_];
      case Eights: return rom_[(size_t(at >= 0xC00 ? 7 : s.bank[at >> 10] & 7) << 10 | (at & 0x3FF)) % size_];
      case Tiger: return at < 0x800 ? rom_[(size_t(s.bank[0]) << 11 | at) % size_] : rom_[size_ - 0x800 + (at & 0x7FF)];
      case Sixes:
        // (Of a smaller one the first pages are missing.)
        if (at < 0x800) return s.bank[0] == 7 ? (at >= 0x400 ? s.more[at & 0x3FF] : 0) : rom_[size_t(std::max(0, int(s.bank[0]) - (8 - int(size_ >> 11)))) << 11 | at];
        if (at >= 0x900 && at < 0xA00) return s.more[0x400 + (size_t(s.bank[1] & 3) << 8) + (at & 0xFF)];
        return rom_[size_ - 0x800 + (at & 0x7FF)];
      default:
        if (super_ && at >= 0x80 && at < 0x100) return s.more[at & 0x7F];
        if (kind_ == Cbs && at >= 0x100 && at < 0x200) return s.more[at & 0xFF];
        return rom_[(size_t(s.bank[0]) << 12 | at) % size_];
    }
  }
  // Its pages change when certain places are looked at or written to.
  void board(uint16_t a) {
    const uint16_t at = a & 0xFFF;
    switch (kind_) {
      case F8: case Dpc: if (at == 0xFF8 || at == 0xFF9) s.bank[0] = uint8_t(at - 0xFF8); break;
      case F6: if (at >= 0xFF6 && at <= 0xFF9) s.bank[0] = uint8_t(at - 0xFF6); break;
      case F4: if (at >= 0xFF4 && at <= 0xFFB) s.bank[0] = uint8_t(at - 0xFF4); break;
      case Cbs: if (at >= 0xFF8 && at <= 0xFFA) s.bank[0] = uint8_t(at - 0xFF8); break;
      case Mega: if (at == 0xFF0) s.bank[0] = uint8_t((s.bank[0] + 1) & 15); break;
      case Ua: if (!(a & 0x1000)) { if ((a & 0x1260) == 0x220) s.bank[0] = 0; else if ((a & 0x1260) == 0x240) s.bank[0] = 1; } break;
      case Eights: if (at >= 0xFE0 && at < 0xFF8) s.bank[(at - 0xFE0) >> 3] = at & 7; break;
      case Sixes:
        if (at >= 0xFE0 && at < 0xFE8) s.bank[0] = at & 7;
        else if (at >= 0xFE8 && at < 0xFEC) s.bank[1] = at & 3;
        break;
      default: break;
    }
  }
  uint8_t riotIn(uint16_t a) {
    if (kind_ == Ua && !held_) board(a);
    if (a & 4) {
      const uint64_t past = s.clock - s.riot.set, whole = uint64_t(s.riot.value) * s.riot.every;
      if (a & 1) return past > whole ? 0xC0 : 0;
      return past > whole ? uint8_t(0xFF - (past - whole - 1)) : past ? uint8_t(s.riot.value - 1 - (past - 1) / s.riot.every) : s.riot.value;
    }
    switch (a & 3) {
      case 0: return uint8_t((s.io[0] & s.io[1]) | (0xFF & ~s.io[1]));  // (nobody moves a stick)
      case 2: return uint8_t(0x3F & (s.reset ? ~1 : 0xFF));             // the switches: "reset" begins a game
      default: return s.io[a & 3];
    }
  }
  // Activision's own chip (Pitfall II): eight pointers into 2 KB of pictures; three of them can play a tone each instead, and
  // together they give the first voice's loudness, line after line.
  // (fetch: 0 and 1 its count, 2 top, 3 bottom, 4 whether it is between the two, 5 whether it is a tone.)
  void dpcFlag(uint8_t* f) { if (f[0] == f[2]) f[4] = 0xFF; else if (f[0] == f[3]) f[4] = 0; }
  // The three tones go by a clock of the cartridge's own.
  void dpcClock() {
    const uint64_t to = uint64_t(double(s.clock) * 20000.0 / clocksASecond()), past = to - s.dpc;
    if (!past) return;
    s.dpc = to;
    for (int i = 5; i < 8; ++i) {
      uint8_t* f = s.fetch[i];
      if (!f[5]) continue;
      const int top = f[2] + 1, now = (int(f[0]) + top - int(past % uint64_t(top))) % top;
      f[0] = uint8_t(now), f[4] = now <= f[3] ? 0 : 0xFF;
    }
  }
  uint8_t dpcIn(int r) {
    dpcClock();
    if (r < 4) {
      s.draws ^= s.draws << 3, s.draws = (s.draws << 1 | ((s.draws >> 7 ^ s.draws >> 5 ^ s.draws >> 4 ^ s.draws >> 3 ^ 1) & 1)) & 0xFF;
      return uint8_t(s.draws);
    }
    if (r < 8) {
      static const uint8_t sum[] = {0, 4, 5, 9, 6, 10, 11, 15};
      int which = 0;
      for (int i = 5; i < 8; ++i) if (s.fetch[i][5] && s.fetch[i][4]) which |= 1 << (i - 5);
      return sum[which];
    }
    uint8_t* f = s.fetch[r & 7];
    dpcFlag(f);
    const size_t at = 0x2000 + (0x7FF - ((size_t(f[1]) << 8 | f[0]) & 0x7FF));
    const uint8_t v = at < size_ ? rom_[at] : 0;
    uint8_t out = 0;
    switch (r >> 3) {
      case 1: out = v; break;
      case 2: out = v & f[4]; break;
      case 3: out = uint8_t((v << 4 | v >> 4) & f[4]); break;
      case 4: { uint8_t t = v; for (int i = 0; i < 8; ++i) out = uint8_t(out << 1 | (t & 1)), t >>= 1; out &= f[4]; break; }
      case 5: out = uint8_t((v >> 1 | v << 7) & f[4]); break;
      case 6: out = uint8_t((v << 1 | v >> 7) & f[4]); break;
      default: out = f[4]; break;
    }
    if (r < 0x38 && !(f[5] && (r & 7) >= 5)) { if (!f[0]--) f[1] = uint8_t((f[1] - 1) & 7); }
    return out;
  }
  void dpcOut(int r, uint8_t v) {
    dpcClock();
    uint8_t* f = s.fetch[r & 7];
    switch (r >> 3) {
      case 0:
        // (A tone's height: how many of its clocks go into one swing.)
        if ((r & 7) >= 5 && f[5] && v && v != f[2]) tone((r & 7) - 5, v);
        f[2] = v, f[4] = 0;
        break;
      case 1: f[3] = v; break;
      case 2: f[0] = f[5] && (r & 7) >= 5 ? f[2] : v; break;
      case 3:
        f[1] = v & 7;
        if ((r & 7) >= 5) {
          const uint8_t is = v & 0x10 ? 1 : 0;
          if (is && !f[5] && f[2]) tone((r & 7) - 5, f[2]);
          f[5] = is;
        }
        break;
      case 6: s.draws = 1; break;
      default: break;
    }
  }
  void tone(int c, int top) {
    const int pitch = std::clamp(int(std::lround((69 + 12 * std::log2(20000.0 / (top + 1) / 440.0)) * 128)), 1, 0x7FFF);
    writes_.push_back({s.clock, 0xE00, uint8_t(pitch >> 8)}), writes_.push_back({s.clock, uint16_t(0xF00 | (2 + c)), uint8_t(pitch)});
  }

  void sound(int where, uint8_t v) {
    s.tia[where & 0x3F] = v;
    if (where >= 0x15 && where <= 0x1A) s.dirty = s.clock + 1;
  }
  void listen() {
    if (!s.dirty || s.clock < s.dirty + 1400) return;
    s.dirty = 0;
    for (int c = 0; c < 2; ++c) {
      const int loud = s.tia[0x19 + c] & 15, pitch = tiaPitch(s.tia[0x15 + c], s.tia[0x17 + c]);
      voice(c, pitch ? loud : 0, pitch);
    }
  }
  // hands: 1 nobody, 2 "reset" once, 3 and then the stick's button once, 0 that button again and again; else as the lot falls.
  void press() {
    const uint32_t frame = s.lines / (pal_ ? 312 : 262);
    s.fire = s.reset = 0;
    if (hands_ > 3) {
      const uint64_t every = hands_ & 1 ? 45 : 90;
      if (frame < 420 || frame % every >= 8) return;
      const uint32_t l = lot(frame / every, hands_);
      s.reset = l < 2, s.fire = l >= 12;
      return;
    }
    if (hands_ == 1) return;
    if (hands_) {
      s.reset = frame >= 200 && frame < 208, s.fire = hands_ == 3 && frame >= 380 && frame < 388;
      return;
    }
    if (frame <= 700) return;
    const uint32_t t = (frame - 700) % 3600;
    if (t < 8) s.reset = 1;
    else if (t % 240 >= 120 && t % 240 < 128) s.fire = 1;
  }
};

// --- The Atari 5200 --------------------------------------------------------------------------------------------------
// A cartridge talks to the console's own program (interrupts, the keypad), so that file is needed: atari5200Rom().

struct A5200Core : MosCore {
  uint64_t line0;           // when this line began
  uint64_t timer[3];        // when POKEY's first, second and fourth voice strike next, for games that ask
  uint32_t frame, draws;
  uint16_t line, list;      // where the picture's list is read
  uint8_t left;             // lines of this row still to come
  bool drawing, last, struck;  // last: this row ends with an interrupt
  uint8_t why;              // of the picture's interrupts, which it was
  uint8_t asks, asked;      // POKEY's interrupts: wanted, waiting
  uint8_t key, down, fire;
  uint8_t bank[2];
  uint8_t pokey[0x10], gtia[0x20], antic[0x10];
  uint8_t ram[0x4000];
};

class Atari5200 final : public MosMachine<Atari5200> {
public:
  int loose() const override { return 1; }
  bool detunes() const override { return true; }
  static constexpr uint16_t kRest = 0xDEF0;  // (nothing lies there)
  static constexpr bool kShuts = true;

  explicit Atari5200(std::shared_ptr<const std::vector<uint8_t>> file) : file_(std::move(file)), own_(atari5200Rom()) {
    const auto& f = *file_;
    const size_t head = f.size() > 16 && !std::memcmp(f.data(), "CART", 4) ? 16 : 0;
    rom_ = f.data() + head, size_ = f.size() - head;
    if (own_.size() != 0x800 || size_ < 0x800 || size_ > 0xA000 || (size_ != 0xA000 && (size_ & (size_ - 1)))) return;
    if (size_ == 0x4000) {
      // (Two chips of 8 KB, each seen twice, or one of 16 KB seen twice: the way in which calls lead behind the end of something else.)
      int fits[2] = {};
      for (int way = 0; way < 2; ++way) {
        two_ = way;
        for (size_t i = 0; i + 2 < size_; ++i) {
          if (rom_[i] != 0x20) continue;
          const uint16_t to = uint16_t(rom_[i + 1] | rom_[i + 2] << 8);
          if (to < 0x4004 || to >= 0xC000) continue;
          const uint8_t before = romAt(uint16_t(to - 1)), jump = romAt(uint16_t(to - 3));
          fits[way] += before == 0x60 || before == 0x40 || jump == 0x4C || jump == 0x6C;
        }
      }
      two_ = fits[1] > fits[0];
    }
    good_ = true;
    power();
  }
  bool good() const { return good_; }

  void power() override {
    std::memset(static_cast<void*>(&s), 0, sizeof s);
    writes_.clear();
    s.sp = 0xFF, s.p = 0x24, s.pc = uint16_t(own_[0x7FC] | own_[0x7FD] << 8);
    for (uint64_t& t : s.timer) t = kNeverAgain;
    s.event = 114;
  }
  double clocksASecond() const override { return 1789772.5; }
  double clocksAFrame() const override { return 114.0 * 262; }
  void sit(int hands, int) override { hands_ = hands; }
  int hands() const override { return hands_; }
  void poke(uint16_t address, uint8_t value) override { put(address, value); }
  uint8_t peek(uint16_t address) const override { return address < 0x4000 ? s.ram[address] : 0; }
  std::pair<const uint8_t*, size_t> program() const { return {rom_, size_}; }
  uint8_t cartridge(uint32_t where) const override {
    const uint16_t a = uint16_t(where);
    return a < 0x4000 ? s.ram[a] : a < 0xC000 ? romAt(a) : a >= 0xF800 ? own_[a & 0x7FF] : 0;
  }
  uint64_t mapperNow() const { return s.bank[0] | s.bank[1] << 8; }
  void mapperTo(uint64_t v) { s.bank[0] = uint8_t(v & 3), s.bank[1] = uint8_t(v >> 8 & 3); }

  void heard(const ChipWrite& w) override { sound(w.where & 15, w.value); }
  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    for (uint16_t r = 0; r < 9; ++r) out.push_back({0, uint16_t(0x40 | r), s.pokey[r]});
    out.push_back({0, 0x4F, s.pokey[15]});
    return out;
  }
  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const override {
    auto memory = [](const ChipWrite& w, std::vector<uint8_t>& out) {
      if (w.where >= 0x40 && w.where < 0x50) out.insert(out.end(), {0xBB, uint8_t(w.where & 15), w.value});
      return true;
    };
    return vgmOf(standing, writes, from, until, loop, clocksASecond(), 0xB0, uint32_t(clocksASecond()), 0xBB, memory);
  }

  // --- For the processor ---
  bool nmi() {
    const bool on = s.struck;
    s.struck = false;
    return on;
  }
  bool irq() const { return (s.asked & s.asks) != 0; }
  bool nowhere(uint16_t a) const { return a >= 0xD600 && a < 0xE800; }
  bool ramHere(uint16_t a) const { return a < 0x4000; }
  uint16_t ramAt(uint16_t a) const { return a; }
  uint32_t functionAt(uint16_t a) const { return a; }
  uint32_t cartridgeAt(uint16_t a) const { return a; }
  bool soundAt(uint16_t a, uint8_t) const { return a >= 0xE800 && a < 0xF000 && ((a & 15) < 9 || (a & 15) == 15); }

  uint8_t get(uint16_t a) {
    if (a < 0x4000) return s.ram[a];
    if (a < 0xC000) {
      if (size_ == 0xA000) board(a);
      return romAt(a);
    }
    if (a >= 0xF800) return own_[a & 0x7FF];
    if (a >= 0xE800 && a < 0xF000) return pokeyIn(a & 15);
    if (a < 0xD000) return gtiaIn(a & 0x1F);
    if (a >= 0xD400 && a < 0xD600) {
      if ((a & 15) == 0x0B) return uint8_t(s.line / 2);
      if ((a & 15) == 0x0F) return uint8_t(s.why | 0x1F);
    }
    return 0xFF;
  }
  void put(uint16_t a, uint8_t v) {
    if (a < 0x4000) { s.ram[a] = v; return; }
    if (a < 0xC000) { if (size_ == 0xA000) board(a); return; }
    if (a < 0xD000) { s.gtia[a & 0x1F] = v; return; }
    if (a >= 0xD400 && a < 0xD600) {
      s.antic[a & 15] = v;
      if ((a & 15) == 0x0A) s.clock = std::max(s.clock, s.line0 + 105);  // (the rest of the line)
      if ((a & 15) == 0x0F) s.why = 0;
      return;
    }
    if (a < 0xE800 || a >= 0xF000) return;
    const int r = a & 15;
    if (soundAt(a, v)) writes_.push_back({s.clock, uint16_t(0x40 | r), v}), sound(r, v);
    if (r == 9) for (int i = 0; i < 3; ++i) s.timer[i] = s.asks >> i & 1 ? s.clock + every(i) : kNeverAgain;
    if (r == 14) {
      for (int i = 0; i < 3; ++i) if (!(v >> i & 1)) s.timer[i] = kNeverAgain; else if (s.timer[i] == kNeverAgain) s.timer[i] = s.clock + every(i);
      s.asks = v, s.asked &= v;
    }
    if (r == 9 || r == 14) s.event = std::min(s.event, next());
  }
  void events() {
    while (s.clock >= s.line0 + 114) {
      s.line0 += 114;
      if (++s.line >= 262) s.line = 0;
      picture();
    }
    for (int i = 0; i < 3; ++i) if (s.clock >= s.timer[i]) s.asked |= uint8_t(1 << i), s.timer[i] = std::max(s.timer[i] + every(i), s.clock);
    s.event = next();
    listen();
  }

  A5200Core s;

private:
  std::shared_ptr<const std::vector<uint8_t>> file_;
  std::vector<uint8_t> own_;
  const uint8_t* rom_ = nullptr;
  size_t size_ = 0;
  bool good_ = false, two_ = false;
  int hands_ = 0;

  uint8_t romAt(uint16_t a) const {
    if (size_ == 0xA000) return rom_[a >= 0x8000 ? 0x8000 | (a & 0x1FFF) : a < 0x5000 ? size_t(s.bank[0]) << 12 | (a & 0xFFF) : 0x4000 | size_t(s.bank[1]) << 12 | (a & 0xFFF)];
    if (two_) return rom_[(a & 0x8000 ? 0x2000 : 0) | (a & 0x1FFF)];
    return rom_[size_t(a - 0x4000) & (size_ - 1)];
  }
  // (The one game with 40 KB: its two lower windows change when one of four places in them is touched.)
  void board(uint16_t a) {
    if (a < 0x6000 && (a & 0xFFF) >= 0xFF6 && (a & 0xFFF) <= 0xFF9 && !held_) s.bank[a >= 0x5000] = uint8_t((a & 0xFFF) - 0xFF6);
  }
  uint64_t every(int timer) const {
    const uint8_t all = s.pokey[8];
    const int c = timer == 2 ? 3 : timer;
    const bool joined = c == 1 ? all & 0x10 : c == 3 ? all & 0x08 : false;
    const bool fast = c == 0 || (c == 1 && joined) ? all & 0x40 : c == 3 && joined ? all & 0x20 : false;
    const int n = joined ? s.pokey[c * 2] << 8 | s.pokey[(c - 1) * 2] : s.pokey[c * 2];
    return fast ? uint64_t(n + (joined ? 7 : 4)) : uint64_t(n + 1) * (all & 1 ? 114 : 28);
  }
  uint64_t next() const { return std::min({s.line0 + 114, s.timer[0], s.timer[1], s.timer[2]}); }
  uint8_t gtiaIn(int r) const {
    if (r >= 0x10 && r < 0x14) return s.fire && r == 0x10 ? 0 : 1;
    if (r == 0x14) return 0x0F;  // (an American console)
    return r == 0x1F ? 0x0F : 0;
  }
  uint8_t pokeyIn(int r) {
    if (r < 8) return 114;  // the sticks stand in the middle
    if (r == 8) return 0;
    if (r == 9) return s.key;
    if (r == 10) {  // chance
      uint32_t x = ++s.draws * 2654435761u + uint32_t(s.clock);
      x ^= x >> 13, x *= 1540483477u, x ^= x >> 15;
      return uint8_t(x >> 8);
    }
    if (r == 14) return uint8_t(~s.asked);
    if (r == 15) return s.down ? 0xFB : 0xFF;
    return 0xFF;
  }
  void sound(int r, uint8_t v) {
    s.pokey[r & 15] = v;
    if (r < 9) s.dirty = s.clock + 1;
  }
  void listen() {
    if (!s.dirty || s.clock < s.dirty + 2100) return;
    s.dirty = 0;
    for (int c = 0; c < 4; ++c) {
      int loud = 0;
      const int pitch = pokeyPitch(s.pokey, c, clocksASecond(), loud);
      voice(c, loud, pitch);
    }
  }

  // The picture's lines: its list is read only for the interrupts it asks for.
  void picture() {
    if (s.line == 8) s.drawing = (s.antic[0] & 0x20) != 0, s.list = uint16_t(s.antic[3] << 8 | s.antic[2]), s.left = 0;
    if (s.line >= 8 && s.line < 248 && s.drawing) {
      if (!s.left) row();
      if (s.left && !--s.left && s.last) strike(0x80);
    }
    if (s.line == 248) s.drawing = false, strike(0x40), ++s.frame, press();
  }
  void strike(uint8_t which) {
    s.why = which;
    if (s.antic[14] & which) s.struck = true;
  }
  uint8_t listed() {
    const uint8_t v = cartridge(s.list);
    s.list = uint16_t((s.list & 0xFC00) | ((s.list + 1) & 0x3FF));
    return v;
  }
  void row() {
    static const uint8_t high[16] = {1, 1, 8, 10, 8, 16, 8, 16, 8, 4, 4, 2, 1, 2, 1, 1};
    const uint8_t op = listed();
    s.last = op & 0x80, s.left = high[op & 15];
    if (!(op & 15)) { s.left = uint8_t((op >> 4 & 7) + 1); return; }
    if ((op & 15) != 1) { if (op & 0x40) listed(), listed(); return; }
    const uint8_t low = listed();
    s.list = uint16_t(low | listed() << 8);
    if (op & 0x40) s.drawing = false;
  }
  void press() {
    uint8_t key = 0;
    s.fire = 0;
    if (hands_) {
      const uint64_t every = hands_ & 1 ? 45 : 90;
      if (hands_ != kNobody && s.frame >= 420 && s.frame % every < 8) {
        const uint32_t l = lot(s.frame / every, hands_);
        key = l < 8 ? 0x18 : l == 8 ? 0x1E : l == 9 ? 0x06 : 0, s.fire = l >= 12;  // start, 1, *
      }
    } else if (s.frame > 700) {
      const uint32_t t = (s.frame - 700) % 240;
      key = t < 8 ? 0x18 : 0, s.fire = t >= 120 && t < 128;
    }
    if (key && !s.down) s.key = key, s.asked |= s.asks & 0x40;
    s.down = key != 0;
  }
};

// --- Atari's 8-bit computers ------------------------------------------------------------------------------------------
// The 800XL: the 5200's chips in other places, 64 KB, and an operating system that is needed as a file (atariComputerRoms()).
// A cartridge, a disk (.atr, .atx) or a program (.xex). What the drive does happens at once: the system's one way to it, SIOV,
// leads here instead.

struct A800Core : MosCore {
  uint64_t line0;
  uint64_t timer[4];        // POKEY's first, second and fourth voice; the serial line
  uint64_t busy;            // until when the drive works
  uint32_t frame, draws, more;  // more: where the program file goes on
  uint16_t line, list;
  uint8_t left;
  bool drawing, last, struck;
  uint8_t why, asks, asked;
  uint8_t key, down, fire, start;
  uint8_t bank, out;        // out: the cartridge has switched itself off
  uint8_t port[2], ways[2], control[2];
  uint8_t pokey[0x10], gtia[0x20], antic[0x10];
  uint8_t ram[0x10000];
};

class Atari800 final : public MosMachine<Atari800> {
public:
  int loose() const override { return 1; }
  bool detunes() const override { return true; }
  static constexpr uint16_t kRest = 0xD7E0;  // (nothing lies there)
  static constexpr bool kShuts = true;
  static constexpr bool kProgramInRam = true;

  Atari800(std::shared_ptr<const std::vector<uint8_t>> file, bool pal) : file_(std::move(file)), pal_(pal) {
    const auto& f = *file_;
    if (f.size() < 0x100) return;
    const size_t head = f.size() > 16 && !std::memcmp(f.data(), "CART", 4) ? 16 : 0;
    if (f[0] == 0x96 && f[1] == 0x02 && f.size() > 400) kind_ = Disk, sector_ = size_t(f[4] | f[5] << 8);
    else if (!std::memcmp(f.data(), "AT8X", 4)) kind_ = Tracks, sector_ = 128, tracks();
    else if (f[0] == 0xFF && f[1] == 0xFF && !(f[2] == 0xFF && f[3] == 0xFF) && (f[2] | f[3] << 8) <= (f[4] | f[5] << 8)) kind_ = Program;
    else if ((f.size() - head) % 0x2000 == 0 && f.size() - head <= 0x100000) kind_ = Cartridge, rom_ = f.data() + head, size_ = f.size() - head;
    else return;
    // The XL's system. (Some early games know their way about in the 800's and are lost in it.)
    good_ = with(atariComputerRoms()[0]);
    if (good_ && kind_ != Cartridge) run(uint64_t(clocksASecond() * 60), nullptr);
    if (!good_ || s.lost) good_ = with(atariComputerRoms()[1]) || (good_ && with(atariComputerRoms()[0]));
    if (good_) power();
  }
  bool good() const { return good_; }

  void power() override {
    std::memset(static_cast<void*>(&s), 0, sizeof s);
    writes_.clear();
    s.port[0] = s.port[1] = 0xFF;
    s.sp = 0xFF, s.p = 0x24, s.pc = uint16_t(own_[0x3FFC] | own_[0x3FFD] << 8);
    for (uint64_t& t : s.timer) t = kNeverAgain;
    s.event = 114, s.more = 2;
  }
  double clocksASecond() const override { return pal_ ? 1773447.5 : 1789772.5; }
  double clocksAFrame() const override { return 114.0 * lines(); }
  void sit(int hands, int) override { hands_ = hands; }
  int hands() const override { return hands_; }
  void poke(uint16_t address, uint8_t value) override { put(address, value); }
  uint8_t peek(uint16_t address) const override { return ramHere(address) ? s.ram[address] : 0; }
  std::pair<const uint8_t*, size_t> program() const { return rom_ ? std::pair<const uint8_t*, size_t>{rom_, size_} : std::pair<const uint8_t*, size_t>{s.ram, 0x10000}; }
  uint8_t cartridge(uint32_t where) const override {
    const uint16_t a = uint16_t(where);
    return a >= 0xD000 && a < 0xD800 ? a >= 0xD600 && a < 0xD700 ? loader(a) : 0 : at(a);
  }
  uint64_t mapperNow() const { return uint64_t(s.bank) | uint64_t(s.out) << 8 | uint64_t(s.port[1]) << 16 | uint64_t(s.ways[1]) << 24; }
  void mapperTo(uint64_t v) { s.bank = uint8_t(v), s.out = uint8_t(v >> 8), s.port[1] = uint8_t(v >> 16), s.ways[1] = uint8_t(v >> 24); }

  void heard(const ChipWrite& w) override { sound(w.where & 15, w.value); }
  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    for (uint16_t r = 0; r < 9; ++r) out.push_back({0, uint16_t(0x40 | r), s.pokey[r]});
    out.push_back({0, 0x4F, s.pokey[15]});
    return out;
  }
  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const override {
    auto memory = [](const ChipWrite& w, std::vector<uint8_t>& out) {
      if (w.where >= 0x40 && w.where < 0x50) out.insert(out.end(), {0xBB, uint8_t(w.where & 15), w.value});
      return true;
    };
    return vgmOf(standing, writes, from, until, loop, clocksASecond(), 0xB0, uint32_t(clocksASecond()), 0xBB, memory);
  }

  // --- For the processor ---
  bool nmi() {
    const bool on = s.struck;
    s.struck = false;
    return on;
  }
  bool irq() const { return (s.asked & s.asks) != 0; }
  bool nowhere(uint16_t a) const { return a >= 0xD000 && a < 0xD800 && (a & 0xFF00) != 0xD600; }
  bool ramHere(uint16_t a) const { return a < 0xD000 || a >= 0xD800 ? a < 0x8000 || (a < 0xC000 ? !in(a) : !system()) : false; }
  uint16_t ramAt(uint16_t a) const { return a; }
  uint32_t functionAt(uint16_t a) const { return a; }
  uint32_t cartridgeAt(uint16_t a) const { return a; }
  bool soundAt(uint16_t a, uint8_t) const { return (a & 0xFF00) == 0xD200 && ((a & 15) < 9 || (a & 15) == 15); }

  uint8_t get(uint16_t a) {
    if (a < 0xD000 || a >= 0xD800) return at(a);
    switch (a >> 8 & 7) {
      case 0: return gtiaIn(a & 0x1F);
      case 2: return pokeyIn(a & 15);
      case 3: {
        const int n = a & 1;
        if (a & 2) return uint8_t(s.control[n] & 0x3F);
        return s.control[n] & 4 ? uint8_t((s.port[n] & s.ways[n]) | (0xFF & ~s.ways[n])) : s.ways[n];
      }
      case 4:
        if ((a & 15) == 0x0B) return uint8_t(s.line / 2);
        if ((a & 15) == 0x0F) return uint8_t(s.why | 0x1F);
        return 0xFF;
      case 6: return loader(a);
      case 7: return a == 0xD7F2 ? kind_ == Program && s.more < file_->size() : a == 0xD7F3 ? s.clock < s.busy : 0xFF;
    }
    return 0xFF;
  }
  void put(uint16_t a, uint8_t v) {
    if (a < 0xD000 || a >= 0xD800) { if (ramHere(a)) s.ram[a] = v; return; }
    const int r = a & 15;
    switch (a >> 8 & 7) {
      case 0: s.gtia[a & 0x1F] = v; return;
      case 3:
        if (a & 2) s.control[a & 1] = v;
        else (s.control[a & 1] & 4 ? s.port : s.ways)[a & 1] = v;
        return;
      case 4:
        s.antic[r] = v;
        if (r == 0x0A) s.clock = std::max(s.clock, s.line0 + 105);  // (the rest of the line)
        if (r == 0x0F) s.why = 0;
        return;
      case 5: if (size_ > 0x4000 && !held_) s.bank = v & 0x7F, s.out = v >> 7; return;
      case 7: if (a == 0xD7F0) drive(); else if (a == 0xD7F1) load(); return;
      case 2: break;
      default: return;
    }
    if (soundAt(a, v)) writes_.push_back({s.clock, uint16_t(0x40 | r), v}), sound(r, v);
    if (r == 9) for (int i = 0; i < 3; ++i) s.timer[i] = s.asks >> i & 1 ? s.clock + every(i) : kNeverAgain;
    if (r == 13) s.timer[3] = s.clock + 900;
    if (r == 14) {
      for (int i = 0; i < 3; ++i) if (!(v >> i & 1)) s.timer[i] = kNeverAgain; else if (s.timer[i] == kNeverAgain) s.timer[i] = s.clock + every(i);
      s.asks = v, s.asked &= v;
    }
    if (r == 9 || r == 13 || r == 14) s.event = std::min(s.event, next());
  }
  void events() {
    while (s.clock >= s.line0 + 114) {
      s.line0 += 114;
      if (++s.line >= lines()) s.line = 0;
      picture();
    }
    for (int i = 0; i < 3; ++i) if (s.clock >= s.timer[i]) s.asked |= uint8_t(1 << i), s.timer[i] = std::max(s.timer[i] + every(i), s.clock);
    if (s.clock >= s.timer[3]) s.asked |= s.asks & 0x18, s.timer[3] = kNeverAgain;
    s.event = next();
    listen();
  }

  A800Core s;

private:
  enum Kind { Cartridge, Disk, Tracks, Program };
  bool with(const std::vector<uint8_t>& system) {
    own_ = system;
    if (own_.size() == 0x2800) own_.insert(own_.begin(), 0x1800, 0xFF);  // (the 800's: D800 on)
    if (own_.size() != 0x4000 || own_[0x2459] != 0x4C) return false;
    old_ = own_[0] == 0xFF && own_[1] == 0xFF;
    // Whoever calls the drive: STA D7F0, wait while D7F3 says so, LDY 0303, RTS.
    const size_t way = size_t((own_[0x245A] | own_[0x245B] << 8) - 0xC000);
    static const uint8_t here[] = {0x8D, 0xF0, 0xD7, 0xAD, 0xF3, 0xD7, 0xD0, 0xFB, 0xAC, 0x03, 0x03, 0x60};
    if (way + sizeof here > own_.size()) return false;
    // (The XL adds up its own program at the start; the sum of the first half stands at C000.)
    int sum = own_[0] | own_[1] << 8;
    for (size_t i = 0; i < sizeof here; ++i) sum += here[i] - own_[way + i];
    std::copy(here, here + sizeof here, own_.begin() + ptrdiff_t(way));
    if (!old_ && way < 0x2000) own_[0] = uint8_t(sum), own_[1] = uint8_t(sum >> 8);
    power();
    return true;
  }
  struct Sector { uint8_t number, status; uint16_t at; uint32_t from; };
  std::shared_ptr<const std::vector<uint8_t>> file_;
  std::vector<uint8_t> own_;
  const uint8_t* rom_ = nullptr;
  size_t size_ = 0, sector_ = 128;
  Kind kind_ = Cartridge;
  std::vector<std::vector<Sector>> tracks_;
  bool good_ = false, old_ = false, pal_ = false;
  int hands_ = 0;

  int lines() const { return pal_ ? 312 : 262; }
  // Whether the system's own program shows at C000 and D800, and the cartridge at this place.
  bool system() const { return old_ || ((s.port[1] & s.ways[1]) | uint8_t(~s.ways[1])) & 1; }
  bool in(uint16_t a) const { return rom_ && !s.out && a >= (size_ > 0x2000 ? 0x8000 : 0xA000) && a < 0xC000; }
  uint8_t at(uint16_t a) const {
    if (a < 0x8000) {
      if (a >= 0x5000 && a < 0x5800 && !old_ && system() && !(((s.port[1] & s.ways[1]) | uint8_t(~s.ways[1])) & 0x80)) return own_[size_t(a - 0x5000) + 0x1000];
      return s.ram[a];
    }
    if (a < 0xC000) {
      if (!in(a)) return s.ram[a];
      if (size_ <= 0x4000) return rom_[(a - (size_ > 0x2000 ? 0x8000 : 0xA000)) % size_];
      return a < 0xA000 ? rom_[((size_t(s.bank) << 13) % size_) | (a & 0x1FFF)] : rom_[size_ - 0x2000 + (a & 0x1FFF)];
    }
    return system() ? own_[a - 0xC000] : s.ram[a];
  }

  // --- The drive ---
  // A program file: each part says where it belongs; one that sets 02E2 wants to be called before the next.
  uint8_t loader(uint16_t a) const {
    static const uint8_t code[] = {
        0xA9, 0x1B, 0x8D, 0xE2, 0x02, 0xA9, 0xD6, 0x8D, 0xE3, 0x02,  // the call's place: an RTS
        0x8D, 0xF1, 0xD7,                                            // load
        0x20, 0x18, 0xD6,
        0xAD, 0xF2, 0xD7, 0xD0, 0xEB,                                // more to come: again
        0x6C, 0xE0, 0x02,                                            // begin
        0x6C, 0xE2, 0x02, 0x60};
    return (a & 0xFF) < sizeof code ? code[a & 0xFF] : 0xEA;
  }
  void load() {
    const auto& f = *file_;
    while (s.more + 4 <= f.size()) {
      if (f[s.more] == 0xFF && f[s.more + 1] == 0xFF) { s.more += 2; continue; }
      const uint32_t from = f[s.more] | f[s.more + 1] << 8, to = f[s.more + 2] | f[s.more + 3] << 8;
      const bool first = s.more == 2;
      s.more += 4;
      if (to < from) { s.more = uint32_t(f.size()); return; }
      if (first) s.ram[0x2E0] = uint8_t(from), s.ram[0x2E1] = uint8_t(from >> 8);
      for (uint32_t a = from; a <= to && s.more < f.size(); ++a) put(uint16_t(a), f[s.more++]);
      if (from <= 0x2E3 && to >= 0x2E2) return;
    }
    s.more = uint32_t(f.size());
  }
  // .atx: every track as it lies on the disk, sectors with the same number and unreadable ones too.
  void tracks() {
    const auto& f = *file_;
    auto word = [&](size_t i) { return i + 2 <= f.size() ? uint32_t(f[i] | f[i + 1] << 8) : 0; };
    auto four = [&](size_t i) { return word(i) | word(i + 2) << 16; };
    size_t at = four(28);
    while (at + 32 <= f.size()) {
      const uint32_t size = four(at);
      if (size < 32) break;
      if (word(at + 4) == 0) {
        const size_t track = f[at + 8];
        if (tracks_.size() <= track) tracks_.resize(track + 1);
        for (size_t c = at + four(at + 20); c + 8 <= std::min(at + size, f.size()) && four(c) >= 8; c += four(c))
          if (f[c + 4] == 1)
            for (size_t k = c + 8; k + 8 <= c + four(c) && k + 8 <= f.size(); k += 8) tracks_[track].push_back({f[k], f[k + 1], uint16_t(word(k + 2)), uint32_t(at + four(k + 4))});
      }
      at += size;
    }
  }
  int read(int number, uint16_t to) {
    const auto& f = *file_;
    if (kind_ == Program) {  // (a disk with one sector that leads to the loader)
      if (number != 1) return 139;
      static const uint8_t boot[] = {0, 1, 0, 7, 0x40, 7, 0x4C, 0x00, 0xD6};
      for (size_t i = 0; i < 128; ++i) put(uint16_t(to + i), i < sizeof boot ? boot[i] : 0);
      return 1;
    }
    if (number < 1) return 139;
    if (kind_ == Disk) {
      // (The first three sectors always have 128 bytes; some copies give them 256 all the same.)
      const bool full = sector_ == 256 && (f.size() - 16) % 256 == 0;
      const size_t size = number <= 3 ? 128 : sector_, from = 16 + (number <= 3 || sector_ == 128 ? size_t(number - 1) * (number <= 3 && !full ? 128 : sector_) : full ? size_t(number - 1) * 256 : 384 + size_t(number - 4) * sector_);
      if (from + size > f.size()) return 139;
      for (size_t i = 0; i < size; ++i) put(uint16_t(to + i), f[from + i]);
      return 1;
    }
    const size_t track = size_t(number - 1) / 18;
    if (track >= tracks_.size()) return 139;
    // The next one with this number that comes round (a turn: 26,042 steps of 8 µs), a read taking a little less than half a turn.
    const double turn = 26042 * 8e-6 * clocksASecond();
    s.busy = std::max(s.busy, s.clock) + uint64_t(turn * 0.45);
    const int now = int(std::fmod(double(s.busy), turn) / turn * 26042);
    const Sector* best = nullptr;
    int wait = 1 << 30;
    for (const Sector& x : tracks_[track]) if (x.number == (number - 1) % 18 + 1) if (const int w = (int(x.at) - now + 26042) % 26042; w < wait) wait = w, best = &x;
    if (!best || best->status & 0x10) { s.ram[0x2EA] = 0x04, s.ram[0x2EB] = 0xEF; return 144; }
    s.busy += uint64_t(double(wait) / 26042 * turn);
    for (size_t i = 0; i < 128 && best->from + i < f.size(); ++i) put(uint16_t(to + i), f[best->from + i]);
    s.ram[0x2EB] = uint8_t(~best->status);
    return best->status & 0x2E ? 144 : 1;
  }
  void drive() {
    const uint8_t device = uint8_t(s.ram[0x300] + s.ram[0x301] - 1), what = s.ram[0x302];
    const uint16_t to = uint16_t(s.ram[0x304] | s.ram[0x305] << 8);
    int said = 138;  // (nobody answers)
    if (kind_ != Cartridge && s.ram[0x300] == 0x31 && device == 0x31) {
      if (what == 0x52) said = read(s.ram[0x30A] | s.ram[0x30B] << 8, to);
      else if (what == 0x53) {
        const uint8_t state[] = {uint8_t(kind_ == Disk && sector_ == 256 ? 0x30 : 0x10), 0xFF, 0xE0, 0};
        for (int i = 0; i < 4; ++i) put(uint16_t(to + i), state[i]);
        said = 1;
      } else said = what == 0x50 || what == 0x57 ? 144 : 139;  // (the disk is protected; no other orders)
    }
    s.ram[0x303] = uint8_t(said), s.ram[0x30] = uint8_t(said);
  }

  uint64_t every(int timer) const {
    const uint8_t all = s.pokey[8];
    const int c = timer == 2 ? 3 : timer;
    const bool joined = c == 1 ? all & 0x10 : c == 3 ? all & 0x08 : false;
    const bool fast = c == 0 || (c == 1 && joined) ? all & 0x40 : c == 3 && joined ? all & 0x20 : false;
    const int n = joined ? s.pokey[c * 2] << 8 | s.pokey[(c - 1) * 2] : s.pokey[c * 2];
    return fast ? uint64_t(n + (joined ? 7 : 4)) : uint64_t(n + 1) * (all & 1 ? 114 : 28);
  }
  uint64_t next() const { return std::min({s.line0 + 114, s.timer[0], s.timer[1], s.timer[2], s.timer[3]}); }
  uint8_t gtiaIn(int r) const {
    if (r == 0x10) return s.fire ? 0 : 1;
    if (r == 0x13) return old_ || (rom_ && !s.out) ? 1 : 0;  // (the XL sees here whether a cartridge is in)
    if (r > 0x10 && r < 0x13) return 1;
    if (r == 0x14) return pal_ ? 1 : 0x0F;
    return r == 0x1F ? uint8_t(7 & ~s.start) : 0;
  }
  uint8_t pokeyIn(int r) {
    if (r < 8) return 228;  // no paddles
    if (r == 8) return 0;
    if (r == 9) return s.key;
    if (r == 10) {  // chance
      uint32_t x = ++s.draws * 2654435761u + uint32_t(s.clock);
      x ^= x >> 13, x *= 1540483477u, x ^= x >> 15;
      return uint8_t(x >> 8);
    }
    if (r == 14) return uint8_t(~s.asked);
    if (r == 15) return s.down ? 0xFB : 0xFF;
    return 0xFF;
  }
  void sound(int r, uint8_t v) {
    s.pokey[r & 15] = v;
    if (r < 9) s.dirty = s.clock + 1;
  }
  void listen() {
    if (!s.dirty || s.clock < s.dirty + 2100) return;
    s.dirty = 0;
    for (int c = 0; c < 4; ++c) {
      int loud = 0;
      const int pitch = pokeyPitch(s.pokey, c, clocksASecond(), loud);
      voice(c, loud, pitch);
    }
  }

  void picture() {
    if (s.line == 8) s.drawing = (s.antic[0] & 0x20) != 0, s.list = uint16_t(s.antic[3] << 8 | s.antic[2]), s.left = 0;
    if (s.line >= 8 && s.line < 248 && s.drawing) {
      if (!s.left) row();
      if (s.left && !--s.left && s.last) strike(0x80);
    }
    if (s.line == 248) s.drawing = false, strike(0x40), ++s.frame, press();
  }
  void strike(uint8_t which) {
    s.why = which;
    if (s.antic[14] & which) s.struck = true;
  }
  uint8_t listed() {
    const uint8_t v = cartridge(s.list);
    s.list = uint16_t((s.list & 0xFC00) | ((s.list + 1) & 0x3FF));
    return v;
  }
  void row() {
    static const uint8_t high[16] = {1, 1, 8, 10, 8, 16, 8, 16, 8, 4, 4, 2, 1, 2, 1, 1};
    const uint8_t op = listed();
    s.last = op & 0x80, s.left = high[op & 15];
    if (!(op & 15)) { s.left = uint8_t((op >> 4 & 7) + 1); return; }
    if ((op & 15) != 1) { if (op & 0x40) listed(), listed(); return; }
    const uint8_t low = listed();
    s.list = uint16_t(low | listed() << 8);
    if (op & 0x40) s.drawing = false;
  }
  // START, the stick's button, the space bar, now and then SELECT.
  void press() {
    uint8_t key = 0;
    s.fire = s.start = 0;
    if (hands_) {
      const uint64_t every = hands_ & 1 ? 45 : 90;
      if (hands_ != kNobody && s.frame >= 420 && s.frame % every < 8) {
        const uint32_t l = lot(s.frame / every, hands_);
        s.start = l < 9 ? 1 : l == 9 ? 2 : l == 10 ? 4 : 0, key = l == 11 ? 0x21 : l == 12 ? 0x0C : l == 13 ? 0x1F : 0, s.fire = l > 13;
      }
    } else if (s.frame > 700) {
      const uint32_t t = (s.frame - 700) % 360;
      s.start = t < 8, s.fire = t >= 120 && t < 128, key = t >= 240 && t < 248 ? 0x21 : 0;
    }
    if (key && !s.down) s.key = key, s.asked |= s.asks & 0x40;
    s.down = key != 0;
  }
};

constexpr HomeMachine kHomes[] = {
    {"rom.a80", "atari800", "Atari 8-bit sequence", 0, ""},
    {"rom.a52", "a5200", "Atari 5200 sequence", 0, ""},
    {"rom.a26", "a2600", "Atari 2600 sequence", 0, ""},
    {"rom.a78", "a7800", "Atari 7800 sequence", 128, "ATARI7800"},
    {"rom.st", "atarist", "Atari ST sequence", 0, ""},
    {"rom.adf", "amiga", "Amiga sequence", 0, ""},
    {"rom.lnx", "lynx", "Lynx sequence", 64, "LYNX"},
    {"rom.tap", "c64", "C64 sequence", 0, ""},
    {"rom.crt", "c64", "C64 sequence", 0, ""},
    {"rom.d64", "c64", "C64 sequence", 0, ""},
    {"rom.on.d64", "c64", "C64 sequence", 0, ""},
    {"rom.on.tap", "c64", "C64 sequence", 0, ""},
    {"rom.on.crt", "c64", "C64 sequence", 0, ""},
    {"rom.v20", "vic20", "VIC-20 sequence", 0, ""},
};

}  // namespace

const HomeMachine* homeMachine(const std::string& file) {
  for (const HomeMachine& h : kHomes) if (file == h.file) return &h;
  return nullptr;
}
std::unique_ptr<ChipMachine> homeMachineFor(const std::string& file, std::shared_ptr<const std::vector<uint8_t>> rom, int mode) {
  if (file == "rom.a78") return atari7800(std::move(rom), mode & 4);
  if (file == "rom.a26") return atari2600(std::move(rom), mode & 4);
  if (file == "rom.a52") return atari5200(std::move(rom));
  if (file == "rom.a80") return atari800(std::move(rom), mode & 4);
  if (file == "rom.st") return atariSt(std::move(rom), mode & 4);
  if (file == "rom.adf") return amiga500(std::move(rom), mode & 4);
  if (file == "rom.lnx") return atariLynx(std::move(rom));
  if (file == "rom.v20") return vic20(std::move(rom), mode & 4);
  if (file == "rom.on.tap") return commodore64(std::move(rom), false, true);
  if (file == "rom.on.d64" || file == "rom.on.crt") return commodore64(std::move(rom), !(mode & 4), true);
  if (file == "rom.tap" || file == "rom.crt" || file == "rom.d64") return commodore64(std::move(rom), !(mode & 4) && file != "rom.tap");
  return nullptr;
}

std::vector<uint8_t>& atari5200Rom() {
  static std::vector<uint8_t> all;
  return all;
}
std::unique_ptr<ChipMachine> atari5200(std::shared_ptr<const std::vector<uint8_t>> rom) {
  if (!rom || rom->size() < 0x800) return nullptr;
  auto machine = std::make_unique<Atari5200>(std::move(rom));
  if (!machine->good()) return nullptr;
  return machine;
}

std::array<std::vector<uint8_t>, 2>& atariComputerRoms() {
  static std::array<std::vector<uint8_t>, 2> all;
  return all;
}
std::unique_ptr<ChipMachine> atari800(std::shared_ptr<const std::vector<uint8_t>> file, bool pal) {
  if (!file) return nullptr;
  auto machine = std::make_unique<Atari800>(std::move(file), pal);
  if (!machine->good()) return nullptr;
  return machine;
}

std::unique_ptr<ChipMachine> atari2600(std::shared_ptr<const std::vector<uint8_t>> rom, bool pal) {
  if (!rom || rom->size() < 0x400) return nullptr;
  auto machine = std::make_unique<Atari2600>(std::move(rom), pal);
  if (!machine->good()) return nullptr;
  return machine;
}

std::unique_ptr<ChipMachine> atari7800(std::shared_ptr<const std::vector<uint8_t>> rom, bool pal) {
  if (!rom || rom->size() < 0x1000) return nullptr;
  auto machine = std::make_unique<Atari7800>(std::move(rom), pal);
  if (!machine->good()) return nullptr;
  return machine;
}

}  // namespace gamemusic
