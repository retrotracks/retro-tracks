// Atari's Lynx without a picture and without sound, for watching what a game does with its sound chip (watch.h): the 65C02 with
// its 64 KB of memory, Mikey's eight timers and their interrupts, Suzy's arithmetic, and the cartridge, which is read byte by
// byte through a window. A game's program lies in memory, put there by its own loader; the first piece of that loader is signed
// and is unpacked here as the console does.
//
// The writes the search sees: 0x20-0x3F Mikey's voices, eight registers each, 0x40-0x43 how loud on each side, 0x44 and 0x50
// which voice on which side; 0xE00 and 0xF00 a note (mos.h).
#include "mos.h"

#include <array>

namespace gamemusic {

namespace {

// The console's processor and its bus want 4 to 5 beats of 16 MHz for a byte: 4.5 here. Its timers count microseconds.
constexpr double kLynxClock = 16e6 / 4.5;
constexpr uint64_t kPart = 9;     // so many 32nds of a microsecond are one of these clocks
constexpr uint64_t kPicture = 59259;  // clocks, 60 a second

struct LynxTimer {
  uint8_t backup, control, count, status;
  uint64_t base;  // when `count` was so many, in 32nds of a microsecond
};

struct LynxCore : MosCore {
  LynxTimer timer[8];
  uint8_t waiting;          // interrupts asked for, a bit for each timer
  uint8_t map;              // FFF9: which of the chips lie over the memory
  uint8_t direction, port;  // FD8A, FD8B
  uint8_t strobe, block;    // the cartridge: its shift register
  uint16_t place;           // and its counter
  uint8_t serial, sent;     // the cable: its control, the byte that came back
  bool came;
  uint8_t voice[0x40];      // FD20-FD5F as they were written
  uint8_t mikey[0x100];     // the rest of Mikey, what was put there
  uint8_t suzy[0x100];
  bool sign, gather, carried;
  uint8_t keys, side;
  uint32_t frame;
  uint64_t next;            // when the next picture begins
  uint32_t draws;
  uint8_t ram[0x10000];
};

class Lynx final : public MosMachine<Lynx> {
public:
  static constexpr bool kCmos = true;
  static constexpr bool kProgramInRam = true;
  static constexpr uint16_t kRest = 0xFDF0;  // (nothing lies there)

  explicit Lynx(std::shared_ptr<const std::vector<uint8_t>> file) : file_(std::move(file)) {
    const auto& f = *file_;
    if (f.size() > 64 && !std::memcmp(f.data(), "LYNX", 4)) {
      rom_ = f.data() + 64, size_ = f.size() - 64;
      page_ = f[4] | f[5] << 8, page2_ = f[6] | f[7] << 8;
    } else if (f.size() > 10 && f[0] == 0x80 && f[1] == 0x08 && !std::memcmp(f.data() + 6, "BS93", 4)) {
      // (A program without a cartridge: where it goes, how long it is with these ten bytes.)
      at_ = f[2] << 8 | f[3], rom_ = f.data() + 10, size_ = std::min(f.size(), size_t(f[4] << 8 | f[5])) - std::min<size_t>(10, f.size());
      size_ = std::min(size_, f.size() - 10);
      good_ = at_ >= 0x80 && size_ > 64;
    } else rom_ = f.data(), size_ = f.size();
    if (!at_) {
      if (!page_) for (page_ = 256; page_ < 2048 && size_t(page_) * 256 < size_;) page_ *= 2;
      good_ = size_ >= 0x800 && size_ <= (2u << 20) && (page_ == 256 || page_ == 512 || page_ == 1024 || page_ == 2048) && unpack(0, first_);
    }
    if (good_) power();
  }
  bool good() const { return good_; }

  void power() override {
    std::memset(static_cast<void*>(&s), 0, sizeof s);
    writes_.clear();
    s.sp = 0xFF, s.p = 0x24, s.y = 2, s.pc = 0x200;
    s.direction = 3, s.port = 2;
    s.next = kPicture;
    set(0, 0, 0x9E), set(0, 1, 0x18), set(2, 0, 0x68), set(2, 1, 0x1F);
    s.mikey[0x92] = 0x0D, s.mikey[0x93] = 0x29, s.mikey[0x95] = 0x20;
    if (at_) {
      s.pc = uint16_t(at_);
      std::memcpy(s.ram + at_, rom_, std::min(size_, size_t(0xFFF8 - at_)));
    } else {
      std::memcpy(s.ram + 0x200, first_.data(), first_.size());
      s.place = uint16_t(firstBytes_), s.ram[5] = uint8_t(first_.size()), s.ram[6] = 2;
    }
    s.event = 1;
  }
  double clocksASecond() const override { return kLynxClock; }
  double clocksAFrame() const override { return double(kPicture); }
  void sit(int hands, int) override { hands_ = hands; }
  int hands() const override { return hands_; }
  void poke(uint16_t address, uint8_t value) override { put(address, value); }
  uint8_t peek(uint16_t address) const override { return ramHere(address) ? s.ram[address] : 0; }
  std::pair<const uint8_t*, size_t> program() const { return {s.ram, 0xFC00}; }
  uint8_t cartridge(uint32_t where) const override { return s.ram[where & 0xFFFF]; }
  bool addressed() const override { return true; }
  int loose() const override { return 1; }

  void heard(const ChipWrite& w) override { sound(w.where, w.value); }
  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    for (int c = 0; c < 4; ++c) for (const int r : {0, 1, 3, 4, 6, 7, 2, 5}) out.push_back({0, uint16_t(0x20 + c * 8 + r), s.voice[c * 8 + r]});
    for (const int r : {0x40, 0x41, 0x42, 0x43, 0x44, 0x50}) out.push_back({0, uint16_t(r), s.voice[r - 0x20]});
    return out;
  }
  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const override {
    auto memory = [](const ChipWrite& w, std::vector<uint8_t>& out) {
      if (w.where >= 0x20 && w.where <= 0x50) out.insert(out.end(), {0x40, uint8_t(w.where), w.value});
      return true;
    };
    return vgmOf(standing, writes, from, until, loop, clocksASecond(), 0xE4, 16000000, 0x40, memory);
  }

  // --- For the processor ---
  bool irq() const { return s.waiting != 0; }
  bool nowhere(uint16_t a) const { return a >= 0xFC00 && a < 0xFE00 && !ramHere(a); }
  bool ramHere(uint16_t a) const {
    if (a < 0xFC00) return true;
    if (a < 0xFD00) return s.map & 1;
    if (a < 0xFE00) return s.map & 2;
    if (a < 0xFFF8) return s.map & 4;
    return a == 0xFFF8 || (a >= 0xFFFA && (s.map & 8));
  }
  uint16_t ramAt(uint16_t a) const { return a; }
  uint32_t functionAt(uint16_t a) const { return a; }
  uint32_t cartridgeAt(uint16_t a) const { return a; }
  bool soundAt(uint16_t a, uint8_t) const { return a >= 0xFD20 && a < 0xFD40 && (a & 7) != 2; }  // (not the samples a game plays by hand)

  uint8_t get(uint16_t a) {
    if (a < 0xFC00 || ramHere(a)) return s.ram[a];
    if (a < 0xFD00) return suzyIn(uint8_t(a));
    if (a < 0xFE00) return mikeyIn(uint8_t(a));
    if (a == 0xFFF9) return s.map;
    if (a >= 0xFFFA) return a == 0xFFFA || a == 0xFFFC || a == 0xFFFE ? 0x80 : 0xFF;
    // The console's own program: what games ask it for is done in put(), at two places of Mikey's nobody uses.
    static const uint8_t choose[] = {0x8D, 0xFE, 0xFD, 0xA9, 0x00, 0xA2, 0x02, 0x60}, load[] = {0x8D, 0xFD, 0xFD, 0xA9, 0x00, 0xAA, 0xA0, 0x02, 0x4C, 0x00, 0x02};
    if (a < 0xFE00 + sizeof choose) return choose[a - 0xFE00];
    if (a >= 0xFE4A && a < 0xFE4A + sizeof load) return load[a - 0xFE4A];
    return a == 0xFF80 ? 0xDB : 0;
  }
  void put(uint16_t a, uint8_t v) {
    if (a < 0xFC00 || ramHere(a)) { s.ram[a] = v; return; }
    if (a < 0xFD00) suzyOut(uint8_t(a), v);
    else if (a < 0xFE00) mikeyOut(uint8_t(a), v);
    else if (a == 0xFFF9) s.map = v;
  }
  void events() {
    const uint64_t now = s.clock * kPart;
    uint64_t next = (s.clock + 4000) * kPart;
    for (int t = 0; t < 8; ++t) {
      for (uint64_t at = over(t); at <= now; at = over(t)) s.timer[t].base = at, s.timer[t].count = 0, borrow(t, at);
      next = std::min(next, over(t));
    }
    while (s.clock >= s.next) s.next += kPicture, ++s.frame, press();
    listen();
    s.event = std::max(s.clock + 1, next / kPart + 1);
    if (s.dirty) s.event = std::min(s.event, std::max(s.clock + 1, s.dirty + kQuiet));
  }

  LynxCore s;

private:
  static constexpr uint64_t kQuiet = 2600;
  std::shared_ptr<const std::vector<uint8_t>> file_;
  const uint8_t* rom_ = nullptr;
  size_t size_ = 0;
  int page_ = 0, page2_ = 0, at_ = 0, hands_ = 0;
  bool good_ = false;
  std::vector<uint8_t> first_;
  size_t firstBytes_ = 0;

  // --- The cartridge ---
  uint8_t cart(bool second) {
    const size_t page = size_t(second ? page2_ : page_), at = (second ? size_t(page_) * 256 : 0) + size_t(s.block) * page + (page ? s.place & (page - 1) : 0);
    const uint8_t v = page && at < size_ ? rom_[at] : 0xFF;
    if (!(s.strobe & 1)) ++s.place;
    return v;
  }
  void strobed(uint8_t v) {
    if ((v & 1) && !(s.strobe & 1)) s.block = uint8_t(s.block << 1 | ((s.port >> 1) & 1));
    if (v & 1) s.place = 0;
    s.strobe = v;
  }
  // A signed piece: how many blocks of 51 bytes (256 less that many), each of them a number whose cube, divided by the console's
  // key, leaves 0x15 and fifty bytes that are added up one after the other.
  bool unpack(size_t at, std::vector<uint8_t>& out) {
    static const std::array<uint8_t, 51> key = {0x35, 0xB5, 0xA3, 0x94, 0x28, 0x06, 0xD8, 0xA2, 0x26, 0x95, 0xD7, 0x71, 0xB2, 0x3C, 0xFD, 0x56, 0x1C, 0x4A, 0x19, 0xB6, 0xA3, 0xB0, 0x26, 0x00, 0x36, 0x5A,
                                                0x30, 0x6E, 0x3C, 0x4D, 0x63, 0x38, 0x1B, 0xD4, 0x1C, 0x13, 0x64, 0x89, 0x36, 0x4C, 0xF2, 0xBA, 0x2A, 0x58, 0xF4, 0xFE, 0xE1, 0xFD, 0xAC, 0x7E, 0x79};
    using Number = std::array<uint8_t, 52>;  // (highest byte first, one to spare)
    auto less = [&](const Number& a) {
      if (a[0]) return false;
      return std::memcmp(a.data() + 1, key.data(), 51) < 0;
    };
    auto reduce = [&](Number& a) {
      if (less(a)) return;
      int borrow = 0;
      for (int i = 51; i >= 0; --i) {
        const int d = a[size_t(i)] - (i ? key[size_t(i - 1)] : 0) - borrow;
        a[size_t(i)] = uint8_t(d), borrow = d < 0;
      }
    };
    auto times = [&](const Number& a, const Number& b) {
      Number r{};
      for (int bit = 8; bit < 52 * 8; ++bit) {
        int carry = 0;
        for (int i = 51; i >= 0; --i) { const int d = r[size_t(i)] << 1 | carry; r[size_t(i)] = uint8_t(d), carry = d >> 8; }
        reduce(r);
        if (!(a[size_t(bit / 8)] >> (7 - bit % 8) & 1)) continue;
        carry = 0;
        for (int i = 51; i >= 0; --i) { const int d = r[size_t(i)] + b[size_t(i)] + carry; r[size_t(i)] = uint8_t(d), carry = d >> 8; }
        reduce(r);
      }
      return r;
    };
    out.clear();
    if (at >= size_ || rom_[at] < 0xFB) return false;
    const size_t blocks = 256u - rom_[at];
    uint8_t sum = 0;
    for (size_t n = 0; n < blocks; ++n) {
      if (at + 1 + (n + 1) * 51 > size_) return false;
      Number c{};
      for (size_t i = 0; i < 51; ++i) c[51 - i] = rom_[at + 1 + n * 51 + i];
      const Number r = times(times(c, c), c);
      if (r[1] != 0x15) return false;
      for (size_t i = 51; i > 1; --i) out.push_back(sum = uint8_t(sum + r[i]));
    }
    if (at == 0) firstBytes_ = 1 + blocks * 51;
    return true;
  }

  // --- Mikey ---
  static uint64_t step(uint8_t control) { return uint64_t(32) << (control & 7); }  // (32nds of a microsecond)
  bool runs(const LynxTimer& t) const { return (t.control & 8) && (t.control & 7) != 7 && ((t.control & 0x10) || !(t.status & 8)); }
  uint64_t over(int i) const { const LynxTimer& t = s.timer[i]; return runs(t) ? t.base + (uint64_t(t.count) + 1) * step(t.control) : kNeverAgain; }
  uint8_t counted(const LynxTimer& t) const {
    if (!runs(t)) return t.count;
    const uint64_t past = (s.clock * kPart - std::min(t.base, s.clock * kPart)) / step(t.control);
    return past > t.count ? 0 : uint8_t(t.count - past);
  }
  void borrow(int i, uint64_t at) {
    LynxTimer& t = s.timer[i];
    t.status |= 8, t.base = at;
    if (t.control & 0x10) t.count = t.backup;
    if ((t.control & 0x80) && i != 4) s.waiting |= uint8_t(1 << i);
    const int then = i == 0 ? 2 : i == 2 ? 4 : i == 1 ? 3 : i == 3 ? 5 : i == 5 ? 7 : -1;
    if (then < 0) return;
    LynxTimer& n = s.timer[then];
    if ((n.control & 15) != 15 || (!(n.control & 0x10) && (n.status & 8))) return;
    if (n.count) --n.count;
    else borrow(then, at);
  }
  void set(int i, int what, uint8_t v) {
    LynxTimer& t = s.timer[i];
    t.count = counted(t), t.base = s.clock * kPart;
    if (what == 0) t.backup = v;
    else if (what == 1) { t.control = v; if (v & 0x40) t.status &= uint8_t(~8); }
    else if (what == 2) t.count = v;
    else t.status = v & 15;
    s.event = s.clock;
  }
  uint8_t chance() {
    uint32_t x = ++s.draws * 2654435761u + uint32_t(s.clock);
    x ^= x >> 13, x *= 1540483477u, x ^= x >> 15;
    return uint8_t(x >> 8);
  }
  uint8_t mikeyIn(uint8_t r) {
    if (r < 0x20) {
      const LynxTimer& t = s.timer[r >> 2];
      return (r & 3) == 0 ? t.backup : (r & 3) == 1 ? t.control : (r & 3) == 2 ? counted(t) : t.status;
    }
    if (r < 0x40) return (r & 7) == 3 || (r & 7) == 6 ? chance() : s.voice[r - 0x20];
    if (r < 0x60) return s.voice[r - 0x20];
    switch (r) {
      case 0x80: case 0x81: return s.waiting;
      case 0x86: return 0x80;
      case 0x88: return 1;
      case 0x89: return 4;
      case 0x8A: return s.direction;
      case 0x8B: return uint8_t((s.port & s.direction) | (~s.direction & 0x15));
      case 0x8C: return uint8_t(0xA0 | (s.came ? 0x40 : 0));
      case 0x8D: s.came = false; cable(); return s.sent;
      default: return s.mikey[r];
    }
  }
  void cable() {  // (what is sent comes back to the sender as well)
    if (((s.serial & 0x80)) || ((s.serial & 0x40) && s.came)) s.waiting |= 0x10;
    else s.waiting &= uint8_t(~0x10);
  }
  void mikeyOut(uint8_t r, uint8_t v) {
    if (r < 0x20) { set(r >> 2, r & 3, v); return; }
    if (r < 0x60) {
      if (r <= 0x44 || r == 0x50) writes_.push_back({s.clock, r, v}), sound(r, v);
      return;
    }
    s.mikey[r] = v;
    switch (r) {
      case 0x80: s.waiting &= uint8_t(~v); cable(); break;
      case 0x81: s.waiting |= v; break;
      case 0x87: strobed(v); break;
      case 0x8A: s.direction = v; break;
      case 0x8B: s.port = v; break;
      case 0x8C: s.serial = v; if (v & 8) s.came = false; cable(); break;
      case 0x8D: s.sent = v, s.came = true, cable(); break;
      case 0xFE: s.block = v, s.place = 0, s.strobe = 2, s.port &= uint8_t(~2); break;  // (choose a block)
      case 0xFD: {  // (load a signed piece from where the cartridge stands)
        std::vector<uint8_t> piece;
        const size_t from = size_t(s.block) * size_t(page_) + (page_ ? s.place & (page_ - 1) : 0);
        if (at_ || !unpack(from, piece)) { s.lost = true; break; }
        // (Where to is in two places of memory; the first piece went to 0200.)
        for (size_t i = 0; i < piece.size(); ++i) s.ram[s.ram[6] << 8 | s.ram[5]] = piece[i], ++s.ram[5];
        s.place = uint16_t(s.place + 1 + piece.size() / 50 * 51), s.port |= 2;
        break;
      }
      default: break;
    }
  }

  // --- Suzy: sticks and buttons, the cartridge, arithmetic. Pictures are done at once and are not drawn. ---
  uint8_t suzyIn(uint8_t r) {
    switch (r) {
      case 0x92: return uint8_t(s.carried ? 0x20 : 0);
      case 0x88: return 1;
      case 0xB0: return s.keys;
      case 0xB1: return s.side;
      case 0xB2: return cart(false);
      case 0xB3: return cart(true);
      default: return s.suzy[r];
    }
  }
  void suzyOut(uint8_t r, uint8_t v) {
    uint8_t* m = s.suzy;
    m[r] = v;
    switch (r) {
      case 0x52: m[0x53] = 0; break;
      case 0x54: m[0x55] = 0; break;
      case 0x56: m[0x57] = 0; break;
      case 0x60: m[0x61] = 0; break;
      case 0x62: m[0x63] = 0; break;
      case 0x6C: m[0x6D] = 0, s.carried = false; break;
      case 0x6E: m[0x6F] = 0; break;
      case 0x55: {
        uint32_t a = uint32_t(m[0x55]) << 8 | m[0x54], b = uint32_t(m[0x53]) << 8 | m[0x52];
        const uint32_t p = s.sign ? uint32_t(int32_t(int16_t(a)) * int32_t(int16_t(b))) : a * b;
        for (int i = 0; i < 4; ++i) m[0x60 + i] = uint8_t(p >> (8 * i));
        if (s.gather) {
          uint32_t sum = 0;
          for (int i = 0; i < 4; ++i) sum |= uint32_t(m[0x6C + i]) << (8 * i);
          s.carried = !s.sign && sum + p < sum, sum += p;
          for (int i = 0; i < 4; ++i) m[0x6C + i] = uint8_t(sum >> (8 * i));
        }
        s.clock += 12;
        break;
      }
      case 0x63: {
        uint32_t e = 0;
        for (int i = 0; i < 4; ++i) e |= uint32_t(m[0x60 + i]) << (8 * i);
        const uint32_t n = uint32_t(m[0x57]) << 8 | m[0x56], q = n ? e / n : 0xFFFFFFFFu, rest = n ? e % n : 0;
        s.carried = !n;
        for (int i = 0; i < 4; ++i) m[0x52 + i] = uint8_t(q >> (8 * i)), m[0x6C + i] = uint8_t(rest >> (8 * i));
        s.clock += 100;
        break;
      }
      case 0x91: if (v & 1) s.clock += 6000; break;  // (a picture's worth of drawing, about)
      case 0x92: s.sign = v & 0x80, s.gather = v & 0x40; break;
      default: break;
    }
  }

  // --- What is heard ---
  void sound(int where, uint8_t v) {
    if (where < 0x20 || where > 0x5F) return;
    s.voice[where - 0x20] = v;
    if (where < 0x40 && (where & 7) != 2) s.dirty = s.clock + 1, s.event = std::min(s.event, s.clock + kQuiet);
  }
  // How high a voice plays: how long the row of bits is that its shift register goes through.
  int pitchOf(const uint8_t* r, int& loud) const {
    loud = std::abs(int(int8_t(r[0]))) / 8 + (r[0] ? 1 : 0);
    if (!(r[5] & 8) || (r[5] & 7) == 7) { loud = 0; return 0; }
    const uint32_t taps = uint32_t(r[1] & 0x3F) | uint32_t(r[1] & 0xC0) << 4 | uint32_t(r[5] & 0x80);
    const double hertz = 1e6 / double(1 << (r[5] & 7)) / (r[4] + 1);
    if (hertz < 20 || !taps) { loud = 0; return 0; }
    uint32_t x = uint32_t(r[3]) | uint32_t(r[7] & 0xF0) << 4;
    auto turn = [&](uint32_t v) {
      uint32_t odd = v & taps;
      odd ^= odd >> 8, odd ^= odd >> 4, odd ^= odd >> 2, odd ^= odd >> 1;
      return (v << 1 | (~odd & 1)) & 0xFFF;
    };
    for (int i = 0; i < 12; ++i) x = turn(x);  // (what it began with is gone by then)
    const uint32_t first = x;
    for (int n = 1; n <= 96; ++n) {
      x = turn(x);
      if (x == first) {
        if (n == 1 || hertz / n > 9000) { loud = 0; return 0; }
        return halfTones(hertz / n);
      }
    }
    return 0x8000 | (r[1] & 0x7F) << 8 | r[4];
  }
  void listen() {
    if (!s.dirty || s.clock < s.dirty + kQuiet - 1) return;
    s.dirty = 0;
    for (int c = 0; c < 4; ++c) {
      int loud = 0;
      const int pitch = pitchOf(s.voice + c * 8, loud);
      voice(c, loud, pitch);
    }
  }
  void press() {
    s.keys = 0, s.side = 0;
    if (hands_ == kNobody) return;
    if (hands_) {
      const uint64_t every = hands_ & 1 ? 45 : 90;
      if (s.frame < 240 || s.frame % every >= 8) return;
      const uint32_t l = lot(s.frame / every, hands_);
      s.keys = l < 14 ? 1 : l < 20 ? 2 : l < 22 ? 0x80 : l < 24 ? 0x40 : l < 26 ? 0x10 : l < 28 ? 0x20 : 0;
      if (l == 31) s.keys = 8;
      return;
    }
    if (s.frame <= 700) return;
    const uint32_t t = (s.frame - 700) % 240;
    if (t < 8) s.keys = 1;
    else if (t >= 120 && t < 128) s.keys = 2;
  }
};

}  // namespace

std::unique_ptr<ChipMachine> atariLynx(std::shared_ptr<const std::vector<uint8_t>> rom) {
  if (!rom || rom->size() < 256) return nullptr;
  auto machine = std::make_unique<Lynx>(std::move(rom));
  if (!machine->good()) return nullptr;
  return machine;
}

}  // namespace gamemusic
