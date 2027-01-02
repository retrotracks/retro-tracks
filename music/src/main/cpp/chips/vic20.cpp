// The Commodore VIC-20 for the search (watch.h): a 6502, two interface chips, and the picture chip, which also makes the sound:
// three voices, noise and one loudness for all four. Written from what is known of the machine. A cartridge talks to the console's
// own program, so BASIC and KERNAL are needed: vicRoms(). The writes the search sees: 0x0A-0x0E, the picture chip's registers;
// notes as in mos.h.

#include "mos.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <map>

namespace gamemusic {
namespace {

struct Via {
  uint8_t port[2], direction[2];   // B, A
  uint8_t control, edges, flags, mask;
  uint16_t latch, latch2;
  uint64_t due, due2;              // when the timers have run down
  bool on, on2;                    // and whether they will say so
};

struct VicCore : MosCore {
  Via via[2];                      // 9110: the joystick (its line is the one that can't be refused), 9120: the keyboard
  uint64_t frame0;                 // when this picture began
  uint32_t frame;
  bool line, struck;               // the first chip's interrupt
  uint8_t key, fire, stick;        // key: 0-63, as KERNAL counts them; 0xFF none. stick: up, down, left, right
  uint8_t asked;                   // the columns of keys that the game looks at one by one
  uint8_t vic[16];
  uint8_t colour[0x400];
  uint8_t ram[0x2000];             // 0000-03FF and 1000-1FFF
};

class Vic20 final : public MosMachine<Vic20> {
public:
  int loose() const override { return 1; }
  static constexpr uint16_t kRest = 0x9EF0;  // (nothing lies there)

  Vic20(std::shared_ptr<const std::vector<uint8_t>> file, bool pal) : file_(std::move(file)), pal_(pal), map_(0x10000, 0xFF) {
    const auto& f = *file_;
    const auto& [basic, kernal] = vicRoms();
    if (basic.size() != 0x2000 || kernal.size() != 0x2000 || f.size() < 0x10 || std::memcmp(f.data(), "VIC20CRT", 8)) return;
    size_t at = 9;
    bool again[256] = {};
    for (int i = 0; i < f[8]; ++i) {
      if (at + 2 > f.size()) return;
      const size_t to = size_t(f[at]) << 8, size = size_t(f[at + 1]) << 8;
      at += 2;
      if (!size || at + size > f.size() || to + size > 0xC000) return;
      std::copy_n(f.data() + at, size, map_.data() + to);
      for (size_t p = to >> 8; p < (to + size) >> 8; ++p) has_[p] = true;
      code_.insert(code_.end(), f.data() + at, f.data() + at + size), at += size;
    }
    // (A smaller chip is seen again and again in its 8 KB.)
    for (int block : {0x20, 0x40, 0x60, 0xA0}) for (int p = 4; p < 0x20; ++p) {
      const int from = has_[block | (p & 15)] ? p & 15 : has_[block | (p & 7)] ? p & 7 : p & 3;
      if (!has_[block | p] && from != p && has_[block | from] && !has_[block | 0x10] == (p >= 0x10)) std::copy_n(&map_[size_t(block | from) << 8], 0x100, &map_[size_t(block | p) << 8]), again[block | p] = true;
    }
    for (int p = 0; p < 0x100; ++p) has_[p] = has_[p] || again[p];
    std::copy(basic.begin(), basic.end(), map_.begin() + 0xC000), std::copy(kernal.begin(), kernal.end(), map_.begin() + 0xE000);
    // (KERNAL's own timer strikes sixty times a second; there is a program for each kind of console, and the user has one of them.)
    for (size_t i = 0xE000; i + 10 < 0x10000; ++i) {
      uint8_t* k = &map_[i];
      if (k[0] == 0xA9 && k[2] == 0x8D && k[3] == 0x24 && k[4] == 0x91 && k[5] == 0xA9 && k[7] == 0x8D && k[8] == 0x25 && k[9] == 0x91) k[1] = pal_ ? 0x26 : 0x89, k[6] = pal_ ? 0x48 : 0x42;
    }
    for (int p = 0xC0; p < 0x100; ++p) has_[p] = true;
    good_ = !std::memcmp(&map_[0xA004], "A0\xC3\xC2\xCD", 5);
    power();
  }
  bool good() const { return good_; }

  void power() override {
    std::memset(static_cast<void*>(&s), 0, sizeof s);
    writes_.clear();
    // (A cartridge begins before the console has cleared its memory, and some count on finding something there.)
    std::memset(s.ram, 0xFF, sizeof s.ram);
    s.sp = 0xFF, s.p = 0x24, s.key = 0xFF;
    s.pc = uint16_t(map_[0xFFFC] | map_[0xFFFD] << 8);
    for (Via& v : s.via) v.due = v.due2 = kNeverAgain;
    s.event = frameClocks();
  }
  double clocksASecond() const override { return pal_ ? 1108405.0 : 1022727.0; }
  double clocksAFrame() const override { return double(frameClocks()); }
  void sit(int hands, int) override { hands_ = hands; }
  int hands() const override { return hands_; }
  void poke(uint16_t address, uint8_t value) override { put(address, value); }
  uint8_t peek(uint16_t address) const override { return ramHere(address) ? s.ram[address] : 0; }
  std::pair<const uint8_t*, size_t> program() const { return {code_.data(), code_.size()}; }
  uint8_t cartridge(uint32_t where) const override {
    const uint16_t a = uint16_t(where);
    return ramHere(a) ? s.ram[a] : map_[a];
  }

  void heard(const ChipWrite& w) override { if (w.where < 16) sound(w.where, w.value); }
  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    for (uint16_t r = 10; r < 15; ++r) out.push_back({0, r, uint8_t(r == 14 ? s.vic[r] & 15 : s.vic[r])});
    return out;
  }
  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const override {
    auto memory = [](const ChipWrite& w, std::vector<uint8_t>& out) {
      if (w.where >= 10 && w.where < 15) out.insert(out.end(), {0x4B, uint8_t(w.where), w.value});
      return true;
    };
    return vgmOf(standing, writes, from, until, loop, clocksASecond(), 0x108, uint32_t(clocksASecond()), 0x4B, memory);
  }

  // --- For the processor ---
  bool nmi() {
    const bool on = s.struck;
    s.struck = false;
    return on;
  }
  bool irq() const { return (s.via[1].flags & s.via[1].mask & 0x7F) != 0; }
  bool nowhere(uint16_t a) const {
    const bool out = !ramHere(a) && !has_[a >> 8];
    static const char* say = std::getenv("VICLOST");
    if (out && say && !s.lost) std::fprintf(stderr, "lost at %.3f s: %04x, sp %02x: %02x%02x %02x%02x, a %02x x %02x y %02x\n", double(s.clock) / clocksASecond(), a, s.sp, s.ram[0x100 + uint8_t(s.sp + 2)], s.ram[0x100 + uint8_t(s.sp + 1)], s.ram[0x100 + uint8_t(s.sp + 4)], s.ram[0x100 + uint8_t(s.sp + 3)], s.a, s.x, s.y);
    return out;
  }
  bool ramHere(uint16_t a) const { return a < 0x400 || (a >= 0x1000 && a < 0x2000); }
  uint16_t ramAt(uint16_t a) const { return a; }
  uint32_t functionAt(uint16_t a) const { return a; }
  uint32_t cartridgeAt(uint16_t a) const { return a; }
  bool soundAt(uint16_t a, uint8_t) const { return (a & 0xFF00) == 0x9000 && (a & 15) >= 10 && (a & 15) < 15; }

  uint8_t get(uint16_t a) {
    if (ramHere(a)) return s.ram[a];
    if (a >= 0x9000 && a < 0xA000) {
      if (a < 0x9100) return picture(a & 15);
      if (a < 0x9400) {
        uint8_t v = 0xFF;
        if (a & 0x10) v &= read(0, a & 15);
        if (a & 0x20) v &= read(1, a & 15);
        return v;
      }
      return a < 0x9800 ? uint8_t(0xF0 | s.colour[a & 0x3FF]) : 0xFF;
    }
    return map_[a];
  }
  void put(uint16_t a, uint8_t v) {
    if (ramHere(a)) { s.ram[a] = v; return; }
    if (a < 0x9000 || a >= 0x9800) return;
    if (a < 0x9100) {
      const int r = a & 15;
      if (soundAt(a, v)) {
        const uint8_t value = r == 14 ? uint8_t(v & 15) : v;
        // (The loudness shares its place with a colour.)
        if (r != 14 || value != (s.vic[14] & 15)) writes_.push_back({s.clock, uint16_t(r), value});
        sound(r, v);
      } else s.vic[r] = v;
      return;
    }
    if (a >= 0x9400) { s.colour[a & 0x3FF] = v & 15; return; }
    if (a & 0x10) write(0, a & 15, v);
    if (a & 0x20) write(1, a & 15, v);
  }
  void events() {
    while (s.clock >= s.frame0 + frameClocks()) s.frame0 += frameClocks(), ++s.frame, press(), tell();
    for (int i = 0; i < 2; ++i) {
      Via& v = s.via[i];
      while (s.clock >= v.due) {
        if (v.on) v.flags |= 0x40;
        v.on = (v.control & 0x40) != 0, v.due += v.control & 0x40 ? uint64_t(v.latch) + 2 : 0x10000;
      }
      if (s.clock >= v.due2) {
        if (v.on2) v.flags |= 0x20;
        v.on2 = false, v.due2 += 0x10000;
      }
    }
    lines();
    next();
    listen();
  }

  VicCore s;

private:
  std::shared_ptr<const std::vector<uint8_t>> file_;
  bool pal_ = false, good_ = false;
  std::vector<uint8_t> map_, code_;
  bool has_[256] = {};
  int hands_ = 0;

  // (VICSAY=<from second>: where the program is, for the study on a computer.)
  void tell() {
    static const char* say = std::getenv("VICSAY");
    if (say && s.frame >= 60 * std::atoi(say) && s.frame < 60 * std::atoi(say) + 240 && s.frame % 6 == 0)
      std::fprintf(stderr, "%u pc %04x sp %02x p %02x a %02x x %02x y %02x key %u fire %u zp %02x %02x %02x irq %02x/%02x nmi %02x/%02x vec %02x%02x\n", s.frame, s.pc, s.sp, s.p, s.a, s.x, s.y, s.key, s.fire, s.ram[10], s.ram[0x26], s.ram[0x2C], s.via[1].flags, s.via[1].mask, s.via[0].flags, s.via[0].mask, s.ram[0x315], s.ram[0x314]);
  }
  uint64_t frameClocks() const { return pal_ ? 71 * 312 : 65 * 261; }
  uint8_t picture(int r) const {
    const uint32_t row = uint32_t((s.clock - s.frame0) / (pal_ ? 71 : 65));
    if (r == 3) return uint8_t((s.vic[3] & 0x7F) | (row & 1) << 7);
    if (r == 4) return uint8_t(row >> 1);
    return r == 8 || r == 9 ? 0xFF : s.vic[r];  // (nobody turns the paddles)
  }

  // --- The interface chips ---
  void next() {
    s.event = s.frame0 + frameClocks();
    for (const Via& v : s.via) s.event = std::min({s.event, v.due, v.due2});
  }
  void lines() {
    const bool line = (s.via[0].flags & s.via[0].mask & 0x7F) != 0;
    if (line && !s.line) s.struck = true;
    s.line = line;
  }
  uint8_t pins(int i, int port) const {
    if (!i) return port ? uint8_t(~((s.fire ? 0x20 : 0) | (s.stick & 7) << 2)) : 0xFF;
    // (A key joins a column, which the program pulls down, with a row.)
    const Via& v = s.via[1];
    const uint8_t columns = uint8_t(v.port[0] | ~v.direction[0]), rows = uint8_t(v.port[1] | ~v.direction[1]);
    const uint8_t right = !port && s.stick & 8 ? 0x7F : 0xFF;
    if (s.key > 63) return right;
    const int column = s.key >> 3, row = s.key & 7;
    if (port) return columns >> column & 1 ? 0xFF : uint8_t(~(1 << row));
    return rows >> row & 1 ? right : uint8_t(right & ~(1 << column));
  }
  uint8_t read(int i, int r) {
    Via& v = s.via[i];
    static const char* asks = std::getenv("VICASKS");
    if (asks && s.frame > 720 && (r < 2 || r == 15) && s.pc < 0xC000) {
      static std::map<std::array<int, 5>, int> seen;
      if (!seen[{i, r, v.port[0], v.direction[0], s.pc}]++) std::fprintf(stderr, "asks %s %x at %04x columns %02x/%02x\n", i ? "keys" : "joystick", r, s.pc, v.port[0], v.direction[0]);
    }
    const auto left = [&](uint64_t due) { return due == kNeverAgain ? uint16_t(0xFFFF) : uint16_t(due - std::min(due, s.clock)); };
    uint8_t out = 0;
    switch (r) {
      case 0: v.flags &= 0xE7; lines(); return uint8_t((v.port[0] & v.direction[0]) | (pins(i, 0) & ~v.direction[0]));
      case 1: v.flags &= 0xFC; lines(); [[fallthrough]];
      case 15:
        if (const uint8_t low = uint8_t(~(v.port[0] | ~v.direction[0])); i && s.pc < 0xC000 && low && !(low & (low - 1))) s.asked |= low;
        return uint8_t((v.port[1] & v.direction[1]) | (pins(i, 1) & ~v.direction[1]));
      case 2: case 3: return v.direction[r - 2];
      case 4: v.flags &= 0xBF; lines(); return uint8_t(left(v.due));
      case 5: return uint8_t(left(v.due) >> 8);
      case 6: return uint8_t(v.latch);
      case 7: return uint8_t(v.latch >> 8);
      case 8: v.flags &= 0xDF; lines(); return uint8_t(left(v.due2));
      case 9: return uint8_t(left(v.due2) >> 8);
      case 11: return v.control;
      case 12: return v.edges;
      case 13: out = v.flags & 0x7F; return uint8_t(out | (out & v.mask ? 0x80 : 0));
      case 14: return uint8_t(v.mask | 0x80);
      default: return 0;
    }
  }
  void write(int i, int r, uint8_t value) {
    Via& v = s.via[i];
    switch (r) {
      case 0: v.port[0] = value; break;
      case 1: case 15: v.port[1] = value; break;
      case 2: case 3: v.direction[r - 2] = value; break;
      case 4: case 6: v.latch = uint16_t((v.latch & 0xFF00) | value); break;
      case 7: v.latch = uint16_t((v.latch & 0xFF) | value << 8), v.flags &= 0xBF; break;
      case 5: v.latch = uint16_t((v.latch & 0xFF) | value << 8), v.flags &= 0xBF, v.due = s.clock + v.latch + 2, v.on = true; break;
      case 8: v.latch2 = value; break;
      case 9: v.flags &= 0xDF, v.due2 = s.clock + (value << 8 | v.latch2) + 2, v.on2 = true; break;
      case 11: v.control = value; break;
      case 12: v.edges = value; break;
      case 13: v.flags &= uint8_t(~value); break;
      case 14: if (value & 0x80) v.mask |= value & 0x7F; else v.mask &= uint8_t(~value); break;
      default: break;
    }
    lines(), next();
  }

  // --- The sound ---
  void sound(int r, uint8_t v) {
    s.vic[r & 15] = v;
    if (r >= 10 && r < 15) s.dirty = s.clock + 1, s.event = std::min(s.event, s.clock + 1400);
  }
  void listen() {
    if (!s.dirty) return;
    if (s.clock < s.dirty + 1300) { s.event = std::min(s.event, s.dirty + 1300); return; }
    s.dirty = 0;
    const int loud = s.vic[14] & 15;
    for (int c = 0; c < 4; ++c) {
      const uint8_t v = s.vic[10 + c];
      const int steps = 127 - (v & 127);
      voice(c, v & 0x80 ? loud : 0, c == 3 ? 0x8000 | (v & 127) : halfTones(clocksASecond() / double(256 >> c) / (steps ? steps : 128)));
    }
  }

  // hands: 0 nobody for a while, then in turn a key these games want, a key of a column this one looks at by itself, and the
  // button, with the stick held somewhere meanwhile; else as the lot falls.
  void press() {
    s.key = 0xFF, s.fire = 0, s.stick = 0;
    constexpr uint8_t kFire = 64;
    static const uint8_t row[] = {39, kFire, 39, 32, kFire, 39, 0, 15, kFire, 47, 39, 55, kFire, 63, 11, 13, kFire, 56, 41, kFire};  // F1, F1, space, F1, 1, return, F3, F1, F5, F7, Y, P, 2, S
    uint8_t now = 0xFF;
    if (hands_ == kNobody) return;
    if (hands_) {
      const uint32_t every = hands_ & 1 ? 45 : 90;
      if (s.frame < 420) return;
      const uint32_t l = lot(s.frame / every, hands_);
      if (s.frame % every < 8) now = l < 20 ? row[l] : l < 26 ? kFire : 0xFF;
      else if (hands_ & 2) s.stick = uint8_t(1 << (l & 3));
    } else if (s.frame > 700) {
      const uint32_t t = (s.frame - 700) / 60, at = (s.frame - 700) % 60;
      s.stick = t >= 6 && at >= 12 && at < 50 ? uint8_t(1 << (t / 2 % 4)) : 0;
      if (at < 8) {
        if (t % 3 == 0) now = row[t / 3 % 20];
        else if (t % 3 == 2 || !s.asked) now = kFire;
        else {
          uint32_t n = t / 3 / 8;  // (each of its columns, row after row)
          int c = 0;
          for (n %= uint32_t(__builtin_popcount(s.asked)); !(s.asked >> c & 1) || n--; ++c) {}
          now = uint8_t(c << 3 | (t / 3 & 7));
        }
      }
    } else {
      s.stick = 0;
      return;
    }
    if (now == kFire) s.fire = 1;
    else s.key = now;
  }
};

}  // namespace

std::array<std::vector<uint8_t>, 2>& vicRoms() {
  static std::array<std::vector<uint8_t>, 2> all;
  return all;
}
std::unique_ptr<ChipMachine> vic20(std::shared_ptr<const std::vector<uint8_t>> file, bool pal) {
  if (!file) return nullptr;
  auto machine = std::make_unique<Vic20>(std::move(file), pal);
  if (!machine->good()) return nullptr;
  return machine;
}

}  // namespace gamemusic
