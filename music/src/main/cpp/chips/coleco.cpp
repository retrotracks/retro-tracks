// A ColecoVision without picture and sound, for watching what a game does with its sound chip (watch.h): the Z80, the video
// chip's interrupts and memory, the SN76489. Half of its games have the console's own 8 KB program play their songs, so it
// needs that file (colecoVisionBios), as the Famicom Disk System does.
//
// The writes the search sees: 0 a byte sent to the chip; 0xE00 and 0xF00 a note (its pitch's halves, the voice).
#include "boardcore.h"

namespace gamemusic {

namespace {

constexpr uint16_t kRest = 0x5FF0;  // (nothing lies there)
constexpr uint64_t kLine = 228, kLines = 262;
constexpr double kClock = 3579545.0;

struct ColecoCore {
  uint8_t a, f, b, c, d, e, h, l;
  uint8_t a2, f2, b2, c2, d2, e2, h2, l2;
  uint16_t ix, iy, pc, sp;
  uint8_t i, r, im;
  bool iff1, iff2, halt, lost;
  uint8_t soon;
  uint64_t clock, line0;
  uint16_t line;
  uint8_t vdp[8], status, first, buffer;
  bool latch, struck;       // struck: the picture's interrupt was given for this picture
  uint16_t place;
  bool keypad;              // which half of the controller is read
  uint8_t key, fire;
  uint8_t tone[3][2], volume[4], noise, reg;
  uint8_t was[3];
  uint16_t pitch[3];
  uint64_t dirty;
  uint8_t ram[0x400], vram[0x4000];
};

class Coleco final : public ChipMachine {
public:
  Coleco(std::shared_ptr<const std::vector<uint8_t>> rom, std::vector<uint8_t> bios) : rom_(std::move(rom)), bios_(std::move(bios)) {
    std::memset(cart_, 0xFF, sizeof cart_);
    std::memcpy(cart_, rom_->data(), std::min(rom_->size(), sizeof cart_));
    // (With these two bytes the console begins the game at once, without its title picture.)
    cart_[0] = 0x55, cart_[1] = 0xAA;
    power();
  }

  void power() override {
    std::memset(static_cast<void*>(&s), 0, sizeof s);
    writes_.clear();
    s.sp = 0x73B9, s.a = s.f = 0xFF;
    s.volume[0] = s.volume[1] = s.volume[2] = s.volume[3] = 15;
  }
  void run(uint64_t until, Watch* watch) override {
    if (watch) z80::run(*this, s, until, watch);
    else z80::run(*this, s, until, static_cast<Watch*>(nullptr));
  }
  uint64_t clock() const override { return s.clock; }
  double clocksASecond() const override { return kClock; }
  double clocksAFrame() const override { return double(kLine * kLines); }
  void keep(std::vector<uint8_t>& state) const override {
    state.resize(sizeof s);
    std::memcpy(state.data(), &s, sizeof s);
  }
  void back(const std::vector<uint8_t>& state) override {
    if (state.size() == sizeof s) std::memcpy(static_cast<void*>(&s), state.data(), sizeof s);
    writes_.clear();
  }
  void rest() override { s.pc = kRest, s.halt = true, s.soon = 0, s.vdp[1] |= 0x20; }
  bool resting() const override { return s.pc == kRest; }
  void still(bool on) override { still_ = on; }
  void sit(int hands, int) override { hands_ = hands; }
  int hands() const override { return hands_; }
  bool call(uint32_t function, const uint8_t* r, uint64_t, uint64_t most) override {
    s.a = r[0], s.f = r[1], s.b = r[2], s.c = r[3], s.d = r[4], s.e = r[5], s.h = r[6], s.l = r[7];
    s.halt = false;
    push(kRest);
    const uint16_t sp = s.sp;
    s.pc = uint16_t(function);
    const uint64_t until = s.clock + most;
    while (s.clock < until && !s.lost) {
      run(s.clock + 1, tracing);
      if (s.pc == kRest && s.sp >= uint16_t(sp + 2)) {
        s.halt = true;
        return true;
      }
    }
    return false;
  }
  void poke(uint16_t address, uint8_t value) override { s.ram[address & 0x3FF] = value; }
  uint8_t peek(uint16_t address) const override { return s.ram[address & 0x3FF]; }
  int registers() const override { return 8; }
  std::vector<int> handed(uint32_t where, int in) const override {
    const uint8_t low = uint8_t(where), high = uint8_t(where >> 8);
    static const uint8_t one[] = {0x3E, 0, 0x06, 0x0E, 0x16, 0x1E, 0x26, 0x2E}, two[] = {0, 0x01, 0x11, 0x21};
    std::vector<int> all;
    const size_t size = std::min(rom_->size(), sizeof cart_);
    for (size_t i = 8; i + 3 < size; ++i) {
      const uint8_t op = cart_[i];
      if (in < 0 ? !(op == 0x32 && cart_[i + 1] == low && cart_[i + 2] == high) : !((op == 0xCD || op == 0xC3) && cart_[i + 1] == low && cart_[i + 2] == high)) continue;
      for (size_t back = 1; back <= (in < 0 ? 2u : 8u); ++back) {
        const uint8_t load = cart_[i - back];
        if (back == 1) {
          if (load == 0xAF && in <= 0) { all.push_back(0); break; }
          continue;
        }
        if (in >= 8 ? back >= 3 && in <= 10 && load == two[in - 7] : load == one[std::max(0, in)]) {
          all.push_back(in >= 8 ? cart_[i - back + 1] | cart_[i - back + 2] << 8 : cart_[i - back + 1]);
          break;
        }
      }
    }
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    return all;
  }
  uint32_t twin(uint32_t function) const override { return function; }
  std::vector<uint64_t> twins(uint32_t, uint64_t) override { return {}; }
  uint8_t cartridge(uint32_t where) const override { return where >> 16 ? 0 : get(uint16_t(where)); }
  bool lost() const override { return s.lost; }
  std::vector<ChipWrite>& writes() override { return writes_; }
  bool chip(const ChipWrite& w) const override { return w.where < 0x100 || w.where >= 0xE00; }
  uint32_t note(const ChipWrite& w, uint8_t* r) const override {
    if (w.where == 0xE00) r[0] = w.value;
    if ((w.where & 0xFF00) != 0xF00) return 0;
    return uint32_t((w.where & 0xFF) + 1) << 16 | uint32_t(r[0]) << 8 | w.value;
  }
  bool silent(const uint8_t*) const override { return false; }
  double height(uint32_t note, bool& fine) const override {
    fine = true;
    return double(note & 0x7FFF) / 128;
  }
  void heard(const ChipWrite& w) override { if (w.where == 0) send(w.value); }
  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    for (int c = 0; c < 3; ++c) {
      out.push_back({0, 0, uint8_t(0x80 | c << 5 | s.tone[c][0])}), out.push_back({0, 0, s.tone[c][1]});
      out.push_back({0, 0, uint8_t(0x90 | c << 5 | s.volume[c])});
    }
    out.push_back({0, 0, uint8_t(0xE0 | s.noise)}), out.push_back({0, 0, uint8_t(0xF0 | s.volume[3])});
    return out;
  }
  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const override {
    auto memory = [](const ChipWrite& w, std::vector<uint8_t>& out) {
      if (w.where == 0) out.push_back(0x50), out.push_back(w.value);
      return true;
    };
    auto out = vgmOf(standing, writes, from, until, loop, kClock, 0x0C, uint32_t(kClock), 0x50, memory);
    out[0x28] = 3, out[0x29] = 0, out[0x2A] = 15, out[0x2B] = 0;  // (its noise: the TI chip's)
    return out;
  }

  // --- For the processor ---
  static constexpr uint64_t kZ80Line = kLine;
  static constexpr uint16_t kZ80Rest = kRest;
  bool z80Still() const { return still_; }
  bool interrupt() const { return false; }
  // The picture's interrupt cannot be refused; it comes once for each time its line goes down.
  bool strike() {
    const bool on = (s.status & 0x80) && (s.vdp[1] & 0x20);
    if (on == s.struck) return false;
    s.struck = on;
    return on;
  }
  bool ramHere(uint16_t a) const { return a >= 0x6000 && a < 0x8000; }
  uint16_t ramAt(uint16_t a) const { return uint16_t(0x7000 | (a & 0x3FF)); }
  uint32_t functionAt(uint16_t a) const { return ramHere(a) ? 0xFFFu << 16 | ramAt(a) : a; }
  uint32_t cartridgeAt(uint16_t a) const { return a; }
  bool soundAt(uint16_t, uint8_t) const { return false; }
  bool soundPort(uint8_t port) const { return port >= 0xE0; }
  uint64_t timeOf(uint64_t clock) const { return clock; }
  void registersTo(uint8_t* r) const { r[0] = s.a, r[1] = s.f, r[2] = s.b, r[3] = s.c, r[4] = s.d, r[5] = s.e, r[6] = s.h, r[7] = s.l; }
  uint64_t mapperNow() const { return 0; }
  void push(uint16_t v) {
    s.sp = uint16_t(s.sp - 2);
    put(uint16_t(s.sp + 1), uint8_t(v >> 8)), put(s.sp, uint8_t(v));
  }
  uint8_t get(uint16_t a) const {
    if (a >= 0x8000) return cart_[a & 0x7FFF];
    if (a >= 0x6000) return s.ram[a & 0x3FF];
    return a < 0x2000 ? bios_[a] : 0xFF;
  }
  void put(uint16_t a, uint8_t v) { if (a >= 0x6000 && a < 0x8000) s.ram[a & 0x3FF] = v; }
  void lines() {
    while (s.clock >= s.line0 + kLine) {
      s.line0 += kLine;
      if (++s.line >= kLines) s.line = 0;
      if (s.line == 192) s.status |= 0x80, press();
    }
    listen();
    if (s.pc != kRest && s.pc >= 0x2000 && s.pc < 0x6000) s.lost = true;
  }
  uint8_t in(uint8_t port) {
    if (port >= 0xE0) {
      if (port & 2) return 0x7F;
      if (s.keypad) return uint8_t(0x70 | (s.key ? s.key : 15));
      return uint8_t(s.fire ? 0x3F : 0x7F);
    }
    if (port >= 0xA0 && port < 0xC0) {
      s.latch = false;
      if (port & 1) { const uint8_t v = uint8_t(s.status | 0x1F); s.status = 0; return v; }
      const uint8_t v = s.buffer;
      s.buffer = s.vram[s.place], s.place = uint16_t((s.place + 1) & 0x3FFF);
      return v;
    }
    return 0xFF;
  }
  void out(uint8_t port, uint8_t v) {
    if (port >= 0xE0) {
      writes_.push_back({s.clock, 0, v}), send(v);
    } else if (port >= 0xC0) {
      s.keypad = false;
    } else if (port >= 0xA0) {
      if (!(port & 1)) {
        s.vram[s.place] = v, s.place = uint16_t((s.place + 1) & 0x3FFF), s.buffer = v, s.latch = false;
      } else if (!s.latch) {
        s.first = v, s.latch = true;
      } else {
        s.latch = false;
        if (v & 0x80) {
          s.vdp[v & 7] = s.first;
        } else {
          s.place = uint16_t((v & 0x3F) << 8 | s.first);
          if (!(v & 0x40)) s.buffer = s.vram[s.place], s.place = uint16_t((s.place + 1) & 0x3FFF);
        }
      }
    } else if (port >= 0x80) {
      s.keypad = true;
    }
  }

  ColecoCore s;

private:
  std::shared_ptr<const std::vector<uint8_t>> rom_;
  std::vector<uint8_t> bios_;
  uint8_t cart_[0x8000];
  std::vector<ChipWrite> writes_;
  bool still_ = false;
  int hands_ = 0;

  void send(uint8_t v) {
    if (v & 0x80) s.reg = (v >> 4) & 7;
    const int c = s.reg >> 1;
    if (s.reg & 1) s.volume[c] = v & 15;
    else if (c == 3) s.noise = v & 7;
    else if (v & 0x80) s.tone[c][0] = v & 15;
    else s.tone[c][1] = v & 63;
    s.dirty = s.clock + 1;
  }
  void listen() {
    if (!s.dirty || s.clock < s.dirty + 2100) return;
    s.dirty = 0;
    for (int c = 0; c < 3; ++c) {
      const int period = s.tone[c][1] << 4 | s.tone[c][0], volume = period > 4 ? 15 - s.volume[c] : 0;
      if (volume) {
        const int p = semitones(kClock / 32 / period);
        if (volume >= s.was[c] + 3 || !s.was[c] || std::abs(p - s.pitch[c]) > 90) {
          s.pitch[c] = uint16_t(p);
          writes_.push_back({s.clock, 0xE00, uint8_t(p >> 8)}), writes_.push_back({s.clock, uint16_t(0xF00 | c), uint8_t(p)});
        }
      }
      s.was[c] = uint8_t(volume);
    }
  }
  void press() {
    // First nobody; then the game is chosen with 1, and begun with the button, the star or the cross.
    const uint64_t frame = s.clock / (kLine * kLines);
    s.key = 0, s.fire = 0;
    if (frame < 300 || hands_ == kNobody) return;
    const uint64_t t = (frame - 300) % 480;
    if (t % 120 >= 10) return;
    static const uint8_t keys[] = {0x0D, 0, 0x09, 0x06};
    s.key = keys[t / 120], s.fire = t / 120 == 1;
  }
};

}  // namespace

std::unique_ptr<ChipMachine> colecoVision(std::shared_ptr<const std::vector<uint8_t>> rom, const std::vector<uint8_t>& bios) {
  if (!rom || rom->size() < 0x1000 || rom->size() > 0x8000 || bios.size() != 0x2000) return nullptr;
  return std::make_unique<Coleco>(std::move(rom), bios);
}

}  // namespace gamemusic
