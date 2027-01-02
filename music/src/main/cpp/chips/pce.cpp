// A PC Engine / TurboGrafx-16 (and SuperGrafx) without picture and sound, for watching what a game does with its sound
// chip (watch.h). Its processor is a 6502 with much added (HuC6280), its sound chip has six voices that play little waves.
#include "watch.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace gamemusic {

namespace {

constexpr uint16_t kRest = 0x1C00;  // among the console's own registers, where no program lies: here the machine waits
constexpr uint64_t kNever = ~uint64_t(0);
constexpr double kClock = 7159090.9;
constexpr int kLine = 455;

struct Screen {  // the picture chip, as far as a program can tell
  uint16_t r[32];
  uint8_t select, status, low;
  uint16_t buffer;
  bool sprites;  // their list is to be fetched when the picture is done
};
struct Voice {
  uint8_t r[6];  // pitch (low, high), switches and loudness, left and right, (its wave), noise
  uint8_t at, wave[32];
};
struct Core {
  uint8_t a, x, y, p, sp, speed;
  uint16_t pc;
  uint8_t bank[8];
  bool lost, soon, timer;
  uint16_t blanks;
  uint64_t clock, event, lineAt, timerAt;
  uint32_t frame;
  int line;
  uint8_t mask, pending;      // interrupts: 1 = the second line, 2 = the picture chips, 4 = the timer
  uint8_t reload, latch;      // latch: which part of a very big cartridge (Street Fighter II)
  uint8_t pad, port;
  uint16_t colour, colours[512];
  uint8_t voice, both, shake[2];
  Voice v[6];
  Screen s[2];
  uint8_t choice;             // (SuperGrafx: which picture chip the short instructions talk to)
};

constexpr uint8_t kCycles[256] = {
    8, 7, 3, 5, 6, 4, 6, 7, 3, 2, 2, 2, 7, 5, 7, 6, 2, 7, 7, 5, 6, 4, 6, 7, 2, 5, 2, 2, 7, 5, 7, 6, 7, 7, 3, 5, 4, 4, 6, 7, 4, 2, 2, 2, 5, 5, 7, 6, 2, 7, 7, 2, 4, 4, 6, 7, 2, 5, 2, 2, 5, 5, 7, 6,
    7, 7, 3, 4, 8, 4, 6, 7, 3, 2, 2, 2, 4, 5, 7, 6, 2, 7, 7, 5, 3, 4, 6, 7, 2, 5, 3, 2, 2, 5, 7, 6, 7, 7, 2, 2, 4, 4, 6, 7, 4, 2, 2, 2, 7, 5, 7, 6, 2, 7, 7, 17, 4, 4, 6, 7, 2, 5, 4, 2, 7, 5, 7, 6,
    4, 7, 2, 7, 4, 4, 4, 7, 2, 2, 2, 2, 5, 5, 5, 6, 2, 7, 7, 8, 4, 4, 4, 7, 2, 5, 2, 2, 5, 5, 5, 6, 2, 7, 2, 7, 4, 4, 4, 7, 2, 2, 2, 2, 5, 5, 5, 6, 2, 7, 7, 8, 4, 4, 4, 7, 2, 5, 2, 2, 5, 5, 5, 6,
    2, 7, 2, 17, 4, 4, 6, 7, 2, 2, 2, 2, 5, 5, 7, 6, 2, 7, 7, 17, 3, 4, 6, 7, 2, 5, 3, 2, 2, 5, 7, 6, 2, 7, 2, 17, 4, 4, 6, 7, 2, 2, 2, 2, 5, 5, 7, 6, 2, 7, 7, 17, 2, 4, 6, 7, 2, 5, 4, 2, 2, 5, 7, 6};

class PcEngine final : public ChipMachine {
public:
  PcEngine(std::shared_ptr<const std::vector<uint8_t>> file, bool super) : super_(super) {
    // (Some files begin with 512 bytes a copier put there; American cartridges may be dumped with their bits the other way round.)
    const size_t head = file->size() % 0x2000 == 512 ? 512 : 0;
    good_ = file->size() >= head + 0x2000;
    if (!good_) return;
    rom_.assign(file->begin() + long(head), file->end());
    rom_.resize((rom_.size() + 0x1FFF) & ~size_t(0x1FFF), 0xFF);
    if (rom_[0x1FFF] < 0xE0) {
      for (uint8_t& b : rom_) b = uint8_t(((b * 0x0802u & 0x22110u) | (b * 0x8020u & 0x88440u)) * 0x10101u >> 16);
      if (rom_[0x1FFF] < 0xE0) good_ = false;
    }
    pages_ = rom_.size() >> 13;
    // Which 8 KB of the file every bank shows.
    for (size_t b = 0; b < 128; ++b) {
      if (pages_ == 48) page_[b] = uint16_t(b < 64 ? b & 31 : 32 + (b & 15));
      else if (pages_ == 64) page_[b] = uint16_t(b < 64 ? b : 32 + (b & 31));
      else if (pages_ == 96) page_[b] = uint16_t(b < 96 ? b : b - 32);
      else page_[b] = uint16_t(b % pages_);
    }
    big_ = pages_ > 128;
    kept_ = rom_.size() > 0x1F40 && std::search(rom_.begin(), rom_.begin() + 0x2000, reinterpret_cast<const uint8_t*>("POPULOUS"), reinterpret_cast<const uint8_t*>("POPULOUS") + 8) != rom_.begin() + 0x2000;
    ram_.resize(super_ || kept_ ? 0x10000 : 0x2000);
    video_.resize(super_ ? 0x10000 : 0x8000);
    if (good_) power();
  }
  bool good() const { return good_; }

  void power() override {
    std::memset(&s, 0, sizeof s);
    std::fill(ram_.begin(), ram_.end(), 0), std::fill(video_.begin(), video_.end(), 0);
    s.bank[0] = 0xFF, s.bank[1] = 0xF8;
    s.sp = 0xFF, s.p = 4, s.speed = 4;
    s.timerAt = kNever, s.lineAt = kLine;
    s.pc = uint16_t(get(0xFFFE) | get(0xFFFF) << 8);
    plan();
    writes_.clear();
  }
  uint64_t clock() const override { return s.clock; }
  double clocksASecond() const override { return kClock; }
  double clocksAFrame() const override { return 263.0 * kLine; }
  void keep(std::vector<uint8_t>& state) const override {
    state.resize(sizeof s + ram_.size() + video_.size() * 2);
    std::memcpy(state.data(), &s, sizeof s);
    std::memcpy(state.data() + sizeof s, ram_.data(), ram_.size());
    std::memcpy(state.data() + sizeof s + ram_.size(), video_.data(), video_.size() * 2);
  }
  void back(const std::vector<uint8_t>& state) override {
    std::memcpy(&s, state.data(), sizeof s);
    std::memcpy(ram_.data(), state.data() + sizeof s, ram_.size());
    std::memcpy(video_.data(), state.data() + sizeof s + ram_.size(), video_.size() * 2);
    writes_.clear();
  }
  void rest() override {
    s.pc = kRest, s.bank[0] = 0xFF;
    s.p &= uint8_t(~0x2C);
    s.s[0].r[5] |= 8, s.mask &= uint8_t(~2);
    if (s.sp < 0x40) s.sp = 0xE0;
  }
  bool resting() const override { return s.pc == kRest; }
  void still(bool on) override { still_ = on; }
  void sit(int hands, int) override { hands_ = hands; }
  int hands() const override { return hands_; }
  double pace() const override { return timerPace(); }
  bool flags(int value) override {
    if (value >= 0) s.p = uint8_t((s.p & ~0x82) | (value & 0x80) | (value & 0xFF ? 0 : 2));
    return true;
  }
  bool call(uint32_t function, const uint8_t* r, uint64_t mapper, uint64_t most) override {
    const uint64_t was = mapperNow();
    s.a = r[0], s.x = r[1], s.y = r[2];
    mapperTo(mapper);
    s.p &= uint8_t(~0x28);
    push(uint8_t((kRest - 1) >> 8)), push(uint8_t(kRest - 1));
    const uint8_t sp = s.sp;
    s.pc = uint16_t(function);
    const uint64_t until = s.clock + most;
    while (s.clock < until && !s.lost) {
      tracing ? go(s.clock + 1, tracing) : go(s.clock + 1, static_cast<Watch*>(nullptr));
      if (s.pc == kRest && s.sp >= uint8_t(sp + 2)) {
        mapperTo(was);
        return true;
      }
    }
    return false;
  }
  void poke(uint16_t address, uint8_t value) override { if (size_t(address) - 0x2000 < ram_.size()) ram_[address - 0x2000u] = value; }
  uint8_t peek(uint16_t address) const override { return size_t(address) - 0x2000 < ram_.size() ? ram_[address - 0x2000u] : 0; }
  int registers() const override { return 3; }
  std::vector<int> handed(uint32_t where, int in) const override {
    // "Load A with, jump to"; "load A with, store it at".
    const uint8_t low = uint8_t(where), high = uint8_t(where >> 8);
    const size_t bank = where >> 16;
    const bool everywhere = in < 0 || bank >= pages_ || (where & 0xE000) == 0xE000 || pages_ <= 4;
    static const uint8_t load[] = {0xA9, 0xA2, 0xA0}, zero[] = {0x62, 0x82, 0xC2}, far[] = {0x8D, 0x8E, 0x8C}, near[] = {0x85, 0x86, 0x84};
    std::vector<int> all;
    if (in > 2) return all;
    for (size_t i = 8; i + 3 < rom_.size(); ++i) {
      const uint8_t op = rom_[i];
      if (in < 0) {
        for (int k = 0; k < 3; ++k) {
          if (!(op == far[k] && rom_[i + 1] == low && rom_[i + 2] == high) && !(op == near[k] && high == 0x20 && rom_[i + 1] == low)) continue;
          if (rom_[i - 2] == load[k]) all.push_back(rom_[i - 1]);
          else if (rom_[i - 1] == zero[k]) all.push_back(0);
        }
        continue;
      }
      if (!((op == 0x20 || op == 0x4C) && rom_[i + 1] == low && rom_[i + 2] == high)) continue;
      if (!everywhere && (i >> 13) != bank && (i >> 14) != bank >> 1 && (i >> 13) != 0) continue;
      for (size_t back = 1; back <= 8; ++back) {
        if (back >= 2 && rom_[i - back] == load[in]) all.push_back(rom_[i - back + 1]);
        else if (back == 1 && rom_[i - back] == zero[in]) all.push_back(0);
        else continue;
        break;
      }
    }
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    return all;
  }
  uint32_t twin(uint32_t function) const override {
    const size_t at = function & 0x1FFF, bank = function >> 16, size = std::min<size_t>(32, 0x2000 - at);
    if (bank >= pages_) return function;
    for (size_t b = 0; b < bank; ++b) if (!std::memcmp(&rom_[b << 13 | at], &rom_[bank << 13 | at], size)) return uint32_t(b << 16) | (function & 0xFFFF);
    return function;
  }
  std::vector<uint64_t> twins(uint32_t function, uint64_t mapper) override {
    std::vector<uint64_t> all;
    const size_t slot = (function & 0xFFFF) >> 13, own = function >> 16;
    if (own >= pages_ || slot < 2) return all;
    const uint32_t first = twin(function);
    for (uint32_t b = 0; b < std::min<size_t>(pages_, 128); ++b) {
      const uint32_t page = page_[b];
      if (page == own || twin(page << 16 | (function & 0xFFFF)) != first) continue;
      const int shift = int(slot - 2) * 8;
      all.push_back((mapper & ~(uint64_t(0xFF) << shift)) | uint64_t(b) << shift);
    }
    return all;
  }
  uint8_t cartridge(uint32_t where) const override { return rom_[((where >> 16) % pages_) << 13 | (where & 0x1FFF)]; }
  bool anywhere() const override { return true; }
  bool lost() const override { return s.lost; }
  std::vector<ChipWrite>& writes() override { return writes_; }
  void run(uint64_t until, Watch* watch) override {
    if (watch) go(until, watch);
    else go(until, static_cast<Watch*>(nullptr));
  }

  // A write is told as its voice * 8 + which of its registers; the ones for all voices from 30 on; 100 and up: a voice is
  // handed a sample by hand (speech, drums), thousands a second.
  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    auto say = [&](int where, int value) { out.push_back({0, uint16_t(where), uint8_t(value)}); };
    say(0x30, s.both), say(0x31, s.shake[0]), say(0x32, s.shake[1]);
    for (int c = 0; c < 6; ++c) {
      const Voice& v = s.v[c];
      say(c * 8 + 2, 0x40), say(c * 8 + 2, 0);
      for (int i = 0; i < 32; ++i) say(c * 8 + 4, v.wave[(v.at + i) & 31]);
      for (const int k : {0, 1, 3, 5}) say(c * 8 + k, v.r[k]);
      say(c * 8 + 2, v.r[2] & 0x80);
    }
    return out;
  }
  bool chip(const ChipWrite& w) const override { return w.where < 0x40; }
  // r: every voice's registers as told, 6 what it plays, 7 how loud; from 38 on: which of its registers were written since
  // it was looked at (a pitch comes in two halves: it is looked at once the writes go on to another voice, or begin anew).
  uint32_t note(const ChipWrite& w, uint8_t* r) const override {
    if (w.where >= 0x40) return 0;
    if (w.where >= 0x30) return r[w.where] = w.value, 0;
    const int here = w.where >> 3, which = w.where & 7;
    uint32_t told = 0;
    if (which != 4) {
      if (r[0x38 + here] >> which & 1) told = look(here, r);
      r[w.where] = w.value, r[0x38 + here] |= uint8_t(1 << which);
    }
    for (int c = 0; c < 6 && !told; ++c) if (c != here && r[0x38 + c]) told = look(c, r);
    return told;
  }
  double height(uint32_t note, bool& fine) const override {
    fine = false;
    return (note & 0xFF) >= 200 ? -1 : double(note & 0xFF);
  }
  bool silent(const uint8_t* r) const override {
    for (int c = 0; c < 6; ++c) if ((r[c * 8 + 2] & 0x80) && (r[c * 8 + 2] & 0x1F)) return false;
    return true;
  }
  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const override {
    int chosen = -1;
    return vgmOf(standing, writes, from, until, loop, kClock, 0xA4, 3579545, 0xB9, [=](const ChipWrite& w, std::vector<uint8_t>& out) mutable {
      const int where = w.where & 0xFF;
      if (where >= 0x30) {
        out.insert(out.end(), {0xB9, uint8_t(where == 0x30 ? 1 : where == 0x31 ? 8 : 9), w.value});
        return true;
      }
      if (chosen != where >> 3) chosen = where >> 3, out.insert(out.end(), {0xB9, 0, uint8_t(chosen)});
      out.insert(out.end(), {0xB9, uint8_t(2 + (where & 7)), w.value});
      return true;
    });
  }

private:
  const bool super_;
  std::vector<uint8_t> rom_, ram_;
  std::vector<uint16_t> video_;
  size_t pages_ = 1;
  uint16_t page_[128] = {};
  bool good_ = false, big_ = false, kept_ = false, still_ = false;
  int hands_ = 0;
  std::vector<ChipWrite> writes_;
  Core s;

  static uint32_t look(int c, uint8_t* r) {
    const uint8_t* v = r + c * 8;
    r[0x38 + c] = 0;
    const int loud = (v[2] & 0xC0) == 0x80 && v[3] ? v[2] & 0x1F : 0;
    int pitch = 0;
    if (loud) {
      const int period = (v[1] & 15) << 8 | v[0];
      if (c >= 4 && (v[5] & 0x80)) pitch = 200 + (v[5] & 31);
      else if (period >= 4) pitch = int(std::clamp<long>(std::lround(69 + 12 * std::log2(3579545.0 / 32 / period / 440)), 1, 199));
    }
    const bool anew = loud > r[c * 8 + 7] + 4, same = pitch == r[c * 8 + 6];
    r[c * 8 + 6] = uint8_t(pitch), r[c * 8 + 7] = uint8_t(loud);
    return pitch && (!same || anew) ? uint32_t(c + 1) << 16 | uint32_t(pitch) : 0;
  }

  // (Where the first two lie never changes in a game that runs: registers and memory. The other six, and the latch.)
  uint64_t mapperNow() const {
    uint64_t v = s.latch;
    for (int i = 8; i-- > 2;) v = v << 8 | s.bank[i];
    return v;
  }
  void mapperTo(uint64_t v) {
    for (int i = 2; i < 8; ++i) s.bank[i] = uint8_t(v >> ((i - 2) * 8));
    s.latch = uint8_t(v >> 48 & 3);
  }
  size_t pageOf(uint8_t bank) const { return big_ && bank >= 64 ? 64 * (1 + size_t(s.latch)) % pages_ + (bank & 63) : page_[bank]; }
  bool romAt(uint16_t a) const { return s.bank[a >> 13] < 0x80; }
  uint32_t functionAt(uint16_t pc) const { return (romAt(pc) ? uint32_t(pageOf(s.bank[pc >> 13])) : 0xFFFu) << 16 | pc; }
  // The place in our memory; -1: there is none.
  int ramAt(uint16_t a) const {
    const uint8_t b = s.bank[a >> 13];
    if (b >= 0xF8 && b < 0xFC) return super_ ? (b & 3) << 13 | (a & 0x1FFF) : a & 0x1FFF;
    if (kept_ && b >= 0x40 && b < 0x44) return 0x8000 | (b & 3) << 13 | (a & 0x1FFF);
    return -1;
  }

  // --- Time ---
  void plan() { s.event = std::min(s.lineAt, s.timerAt); }
  double timerPace() const { return s.timerAt == kNever ? 0 : double(uint64_t(s.reload + 1) << 10); }
  void events() {
    if (s.timerAt <= s.clock) s.pending |= 4, s.timerAt += uint64_t(s.reload + 1) << 10;
    while (s.lineAt <= s.clock) {
      s.lineAt += kLine;
      if (++s.line >= 263) s.line = 0, ++s.frame;
      for (int k = 0; k <= int(super_); ++k) {
        Screen& v = s.s[k];
        const int top = (v.r[0x0C] & 31) + (v.r[0x0C] >> 8) + 3, high = v.r[0x0D] & 511 ? (v.r[0x0D] & 511) + 1 : 240, end = std::min(top + high, 261);
        if ((v.r[5] & 4) && s.line == top + int(v.r[6] & 1023) - 64) v.status |= 4;
        if (s.line == end) {
          if (v.r[5] & 8) v.status |= 0x20;
          if (v.sprites || (v.r[0x0F] & 0x10)) {
            v.sprites = false;
            if (v.r[0x0F] & 1) v.status |= 8;
          }
          if (!k) press();
        }
      }
    }
    lines();
    plan();
  }
  void lines() {
    if (s.s[0].status || (super_ && s.s[1].status)) s.pending |= 2;
    else s.pending &= uint8_t(~2);
  }
  void press() {
    // Nobody is there at first; then somebody presses Run and I, and waits a moment in between.
    s.pad = 0;
    if (s.frame > 700 && hands_ != kNobody) {
      const uint32_t t = (s.frame - 700) % 240;
      if (t < 8) s.pad = 0x08;
      else if (t >= 120 && t < 128) s.pad = 0x01;
    }
  }

  // --- Memory ---
  uint8_t get(uint16_t a) {
    const uint8_t b = s.bank[a >> 13];
    if (b < 0x80 && !(kept_ && b >= 0x40)) return rom_[pageOf(b) << 13 | (a & 0x1FFF)];
    if (const int at = ramAt(a); at >= 0) return ram_[size_t(at)];
    return b == 0xFF ? in(a & 0x1FFF) : 0xFF;
  }
  void put(uint16_t a, uint8_t v) {
    const uint8_t b = s.bank[a >> 13];
    if (const int at = ramAt(a); at >= 0) ram_[size_t(at)] = v;
    else if (b == 0xFF) out(a & 0x1FFF, v);
    else if (big_ && !b && (a & 0x1FFC) == 0x1FF0) s.latch = a & 3;
  }
  // Which picture chip an address belongs to; -1: the one between them (SuperGrafx).
  int screenAt(uint16_t a) const { return !super_ || !(a & 0x18) ? 0 : (a & 0x18) == 0x10 ? 1 : -1; }
  static int stepOf(const Screen& v) { static const int by[] = {1, 32, 64, 128}; return by[v.r[5] >> 11 & 3]; }
  uint16_t* videoOf(int k, uint16_t at) { return at < 0x8000 ? &video_[size_t(k) << 15 | at] : nullptr; }

  uint8_t in(uint16_t a) {
    if (a < 0x400) {
      const int k = screenAt(a);
      if (k < 0) return 0;
      Screen& v = s.s[k];
      switch (a & 3) {
        case 0: {
          const uint8_t was = v.status;
          v.status = 0, lines();
          return was;
        }
        case 2: return uint8_t(v.buffer);
        case 3: {
          const uint8_t was = uint8_t(v.buffer >> 8);
          if (v.select == 2) {
            v.r[1] = uint16_t(v.r[1] + stepOf(v));
            const uint16_t* at = videoOf(k, v.r[1]);
            v.buffer = at ? *at : 0;
          }
          return was;
        }
        default: return 0;
      }
    }
    if (a < 0x800) {
      if ((a & 7) == 4) return uint8_t(s.colours[s.colour & 511]);
      if ((a & 7) == 5) {
        const uint8_t was = uint8_t(s.colours[s.colour & 511] >> 8 | 0xFE);
        ++s.colour;
        return was;
      }
      return 0xFF;
    }
    if (a < 0xC00) return 0;
    if (a < 0x1000) return uint8_t(s.timerAt == kNever ? s.reload : ((s.timerAt - std::min(s.clock, s.timerAt)) >> 10) & 0x7F);
    if (a < 0x1400) {
      // (Nothing pressed = ones. Bit 6 tells an American console by being clear: Japanese games do not mind, American ones do.)
      if (s.port & 2) return 0xB0;
      return uint8_t(0xB0 | (s.port & 1 ? 0x0F : ~s.pad & 0x0F));
    }
    if (a < 0x1800) return (a & 3) == 2 ? s.mask : (a & 3) == 3 ? s.pending : 0;
    return 0xFF;
  }

  void screenOut(int k, int r, uint8_t value) {
    Screen& v = s.s[k];
    if (r == 0) { v.select = value & 31; return; }
    if (r < 2) return;
    uint16_t& reg = v.r[v.select];
    if (v.select == 2) {
      if (r == 2) { v.low = value; return; }
      if (uint16_t* at = videoOf(k, v.r[0])) *at = uint16_t(value << 8 | v.low);
      v.r[0] = uint16_t(v.r[0] + stepOf(v));
      return;
    }
    reg = r == 2 ? uint16_t((reg & 0xFF00) | value) : uint16_t((reg & 0xFF) | value << 8);
    if (v.select == 1 && r == 3) {
      const uint16_t* at = videoOf(k, reg);
      v.buffer = at ? *at : 0;
    } else if (v.select == 0x12 && r == 3) {
      // From one place of its memory to another.
      const int from = v.r[0x0F] & 4 ? -1 : 1, to = v.r[0x0F] & 8 ? -1 : 1;
      for (int n = 0; n <= int(reg); ++n) {
        const uint16_t* a = videoOf(k, v.r[0x10]);
        if (uint16_t* b = videoOf(k, v.r[0x11])) *b = a ? *a : 0;
        v.r[0x10] = uint16_t(v.r[0x10] + from), v.r[0x11] = uint16_t(v.r[0x11] + to);
      }
      if (v.r[0x0F] & 2) v.status |= 0x10, lines();
    } else if (v.select == 0x13) {
      v.sprites = true;
    }
  }

  void out(uint16_t a, uint8_t v) {
    if (a < 0x400) {
      if (const int k = screenAt(a); k >= 0) screenOut(k, a & 3, v);
      else if ((a & 7) == 6) s.choice = v & 1;
    } else if (a < 0x800) {
      switch (a & 7) {
        case 2: s.colour = uint16_t((s.colour & 0x100) | v); break;
        case 3: s.colour = uint16_t((s.colour & 0xFF) | (v & 1) << 8); break;
        case 4: { uint16_t& c = s.colours[s.colour & 511]; c = uint16_t((c & 0x100) | v); break; }
        case 5: { uint16_t& c = s.colours[s.colour & 511]; c = uint16_t((c & 0xFF) | (v & 1) << 8); ++s.colour; break; }
        default: break;
      }
    } else if (a < 0xC00) {
      sound(a & 15, v);
    } else if (a < 0x1000) {
      if (!(a & 1)) {
        s.reload = v & 0x7F;
      } else {
        if (v & 1) { if (s.timerAt == kNever) s.timerAt = s.clock + (uint64_t(s.reload + 1) << 10); }
        else s.timerAt = kNever;
        plan();
      }
    } else if (a < 0x1400) {
      s.port = v & 3;
    } else if (a < 0x1800) {
      // (What is let through now waits for one more instruction: many handlers let the timer in again and only then say
      // that its call was heard. After Burner II.)
      if ((a & 3) == 2) s.soon = s.soon || (s.pending & s.mask & ~v), s.mask = v & 7;
      else if ((a & 3) == 3) s.pending &= uint8_t(~4);
    }
  }

  void sound(int r, uint8_t v) {
    if (r == 0) { s.voice = v & 7; return; }
    if (r > 9) return;
    if (r == 1 || r > 7) {
      (r == 1 ? s.both : s.shake[r - 8]) = v;
      writes_.push_back({s.clock, uint16_t(r == 1 ? 0x30 : 0x29 + r), v});
      return;
    }
    if (s.voice > 5) return;
    Voice& c = s.v[s.voice];
    const int k = r - 2;
    const bool byHand = k == 4 && (c.r[2] & 0x40);
    if (k == 2 && (c.r[2] & 0x40) && !(v & 0x40)) c.at = 0;
    if (k == 4 && !byHand) c.wave[c.at] = v & 31, c.at = uint8_t((c.at + 1) & 31);
    if (k != 4) c.r[k] = v;
    writes_.push_back({s.clock, uint16_t((byHand ? 0x100 : 0) | s.voice << 3 | k), v});
  }

  void push(uint8_t v) {
    const uint16_t a = uint16_t(0x2100 | s.sp--);
    if (const int at = ramAt(a); at >= 0) ram_[size_t(at)] = v;
  }
  uint8_t pop() { return get(uint16_t(0x2100 | ++s.sp)); }

  template <class W> void go(uint64_t until, W* watch);
};

template <class W>
void PcEngine::go(uint64_t until, W* watch) {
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
      if (romAt(a)) watch->cartridge(functionAt(a));
      else if (const int at = ramAt(a); at >= 0) watch->read(uint16_t(0x2000 + at));
    }
    const uint8_t b = s.bank[a >> 13];
    wild += (b >= 0x80 && b < 0xF8) || (b == 0xFF && (a & 0x1FFF) >= 0x1800);
    return get(a);
  };
  auto wr = [&](uint16_t a, uint8_t v) {
    if (watch) {
      watch->now = s.clock;
      if (const int at = ramAt(a); at >= 0) watch->write(uint16_t(0x2000 + at), v);
      // (Speech and drums, sample by sample: thousands of writes that are no music; nor is choosing the voice.)
      else if (s.bank[a >> 13] == 0xFF && (a & 0x1C00) == 0x800 && (a & 15) && !((a & 15) == 6 && s.voice < 6 && (s.v[s.voice].r[2] & 0x40))) watch->sound();
    }
    put(a, v);
  };
  auto fetch = [&]() -> uint8_t { return get(s.pc++); };
  auto word = [&]() -> uint16_t {
    const uint16_t v = uint16_t(get(s.pc) | get(uint16_t(s.pc + 1)) << 8);
    s.pc = uint16_t(s.pc + 2);
    return v;
  };
  auto zp = [](uint8_t z) { return uint16_t(0x2000 | z); };
  auto pair = [&](uint8_t z) { const uint8_t low = rd(zp(z)); return uint16_t(low | rd(zp(uint8_t(z + 1))) << 8); };
  auto nz = [&](uint8_t v) { s.p = uint8_t((s.p & ~0x82) | (v & 0x80) | (v ? 0 : 2)); return v; };
  auto carry = [&](bool c) { s.p = uint8_t((s.p & ~1) | (c ? 1 : 0)); };
  auto add = [&](uint8_t a, uint8_t v) -> uint8_t {
    int r = a + v + (s.p & 1);
    if (s.p & 8) {
      int low = (a & 15) + (v & 15) + (s.p & 1), high = (a >> 4) + (v >> 4);
      if (low > 9) low += 6, ++high;
      if (high > 9) high += 6;
      carry(high > 15);
      return nz(uint8_t(high << 4 | (low & 15)));
    }
    s.p = uint8_t((s.p & ~0x41) | (r > 255 ? 1 : 0) | ((~(a ^ v) & (a ^ r) & 0x80) >> 1));
    return nz(uint8_t(r));
  };
  auto take = [&](uint8_t v) {
    if (s.p & 8) {
      int low = (s.a & 15) - (v & 15) - (~s.p & 1), high = (s.a >> 4) - (v >> 4);
      if (low < 0) low += 10, --high;
      const bool over = high < 0;
      if (over) high += 10;
      carry(!over);
      s.a = nz(uint8_t(high << 4 | (low & 15)));
      return;
    }
    s.a = add(s.a, uint8_t(~v));
  };
  auto compare = [&](uint8_t r, uint8_t v) { carry(r >= v), nz(uint8_t(r - v)); };
  auto bits = [&](uint8_t m, uint8_t with) { s.p = uint8_t((s.p & ~0xC2) | (m & 0xC0) | (m & with ? 0 : 2)); };
  auto interrupt = [&](uint16_t vector) {
    push(uint8_t(s.pc >> 8)), push(uint8_t(s.pc)), push(uint8_t(s.p & ~0x10));
    s.p = uint8_t((s.p | 4) & ~0x28);
    s.pc = uint16_t(get(vector) | get(uint16_t(vector + 1)) << 8);
    s.clock += 8u * s.speed;
    tell(1);
  };
  // Where an instruction's value lies.
  auto where = [&](int mode) -> uint16_t {
    switch (mode) {
      case 0: return pair(uint8_t(fetch() + s.x));    // (zp,x)
      case 1: return zp(fetch());                      // zp
      case 3: return word();                           // abs
      case 4: return uint16_t(pair(fetch()) + s.y);    // (zp),y
      case 5: return zp(uint8_t(fetch() + s.x));       // zp,x
      case 6: return uint16_t(word() + s.y);           // abs,y
      case 7: return uint16_t(word() + s.x);           // abs,x
      default: return s.pc++;                          // the next byte
    }
  };
  // What the eight sums and comparisons do; with T set, a place in memory takes A's part.
  auto work = [&](int what, uint8_t v, bool t) {
    const uint16_t at = zp(s.x);
    const uint8_t a = t ? rd(at) : s.a;
    uint8_t r;
    switch (what) {
      case 0: r = nz(a | v); break;
      case 1: r = nz(a & v); break;
      case 2: r = nz(a ^ v); break;
      case 3: r = add(a, v); break;
      case 5: s.a = nz(v); return;
      case 6: compare(s.a, v); return;
      default: take(v); return;
    }
    if (t) wr(at, r), s.clock += 3u * s.speed;
    else s.a = r;
  };

  while (s.clock < until && !s.lost) {
    if (s.clock >= s.event) events();
    if (const int asks = s.pending & ~s.mask; asks && !(s.p & 4) && !still_ && !s.soon) interrupt(asks & 4 ? 0xFFFA : asks & 2 ? 0xFFF8 : 0xFFF6);
    s.soon = false;
    if (s.pc == kRest) {
      s.clock = std::max(s.clock + 1, std::min(until, s.event));
      continue;
    }
    if (s.bank[s.pc >> 13] == 0xFF || (s.bank[s.pc >> 13] >= 0x80 && s.bank[s.pc >> 13] < 0xF8)) { s.lost = true; break; }
    const uint8_t op = fetch();
    int cycles = kCycles[op];
    const bool t = s.p & 0x20;
    s.p &= uint8_t(~0x20);
    const auto branch = [&](bool yes) {
      const int8_t d = int8_t(fetch());
      if (yes) s.pc = uint16_t(s.pc + d), cycles += 2;
    };
    const auto enter = [&](uint16_t a) {
      const uint16_t back = uint16_t(s.pc - 1);
      push(uint8_t(back >> 8)), push(uint8_t(back)), s.pc = a;
      tell(0);
    };
    if ((op & 15) == 7) {  // one bit of a place off, or on
      const uint16_t a = zp(fetch());
      const uint8_t v = rd(a), bit = uint8_t(1 << (op >> 4 & 7));
      wr(a, op & 0x80 ? v | bit : v & uint8_t(~bit));
    } else if ((op & 15) == 15) {  // away from here if one is off, or on
      const uint8_t v = rd(zp(fetch()));
      branch((v >> (op >> 4 & 7) & 1) == op >> 7);
    } else switch (op) {
      case 0x00:
        if (!get(s.pc) && !get(uint16_t(s.pc + 1)) && ++s.blanks > 200) { s.lost = true; break; }
        ++s.pc;
        push(uint8_t(s.pc >> 8)), push(uint8_t(s.pc)), push(s.p | 0x10);
        s.p = uint8_t((s.p | 4) & ~8), s.pc = uint16_t(get(0xFFF6) | get(0xFFF7) << 8);
        tell(0);
        break;
      case 0x20: { const uint16_t a = word(); enter(a); break; }
      case 0x44: { const int8_t d = int8_t(fetch()); enter(uint16_t(s.pc + d)); break; }
      case 0x60: {
        const uint8_t low = pop();
        s.pc = uint16_t((low | pop() << 8) + 1);
        if (watch) {
          watch->left(stack());
          // (A jump through a table: the address was put there by hand.)
          if (s.pc >= 0x4003 && get(uint16_t(s.pc - 3)) != 0x20 && get(uint16_t(s.pc - 2)) != 0x44) tell(2);
        }
        break;
      }
      case 0x40: {
        s.p = uint8_t(pop() & ~0x10);
        const uint8_t low = pop();
        s.pc = uint16_t(low | pop() << 8);
        if (watch) watch->left(stack());
        break;
      }
      case 0x4C: s.pc = word(), tell(2); break;
      case 0x6C: { const uint16_t a = word(); const uint8_t low = rd(a); s.pc = uint16_t(low | rd(uint16_t(a + 1)) << 8), tell(2); break; }
      case 0x7C: { const uint16_t a = uint16_t(word() + s.x); const uint8_t low = rd(a); s.pc = uint16_t(low | rd(uint16_t(a + 1)) << 8), tell(2); break; }
      case 0x80: { const int8_t d = int8_t(fetch()); s.pc = uint16_t(s.pc + d); break; }
      case 0x10: case 0x30: case 0x50: case 0x70: case 0x90: case 0xB0: case 0xD0: case 0xF0: {
        static const uint8_t flag[] = {0x80, 0x40, 1, 2};
        branch(((s.p & flag[op >> 6]) != 0) == (((op >> 5) & 1) != 0));
        break;
      }
      case 0x02: std::swap(s.x, s.y); break;
      case 0x22: std::swap(s.a, s.x); break;
      case 0x42: std::swap(s.a, s.y); break;
      case 0x62: s.a = 0; break;
      case 0x82: s.x = 0; break;
      case 0xC2: s.y = 0; break;
      case 0x03: screenOut(super_ ? s.choice : 0, 0, fetch()); break;
      case 0x13: screenOut(super_ ? s.choice : 0, 2, fetch()); break;
      case 0x23: screenOut(super_ ? s.choice : 0, 3, fetch()); break;
      case 0x43: { const uint8_t m = fetch(); for (int i = 0; i < 8; ++i) if (m >> i & 1) s.a = s.bank[i]; break; }
      case 0x53: { const uint8_t m = fetch(); for (int i = 0; i < 8; ++i) if (m >> i & 1) s.bank[i] = s.a; break; }
      case 0x54: s.speed = 4; break;
      case 0xD4: s.speed = 1; break;
      case 0xF4: s.p |= 0x20; break;
      case 0x73: case 0xC3: case 0xD3: case 0xE3: case 0xF3: {
        uint16_t from = word(), to = word();
        const uint32_t n = uint32_t(uint16_t(word() - 1)) + 1;
        for (uint32_t i = 0; i < n; ++i) {
          const uint16_t a = op == 0xF3 ? uint16_t(from + (i & 1)) : op == 0xC3 ? uint16_t(from - i) : uint16_t(from + i);
          const uint16_t b = op == 0xD3 ? to : op == 0xE3 ? uint16_t(to + (i & 1)) : op == 0xC3 ? uint16_t(to - i) : uint16_t(to + i);
          wr(b, rd(a));
        }
        s.clock += uint64_t(6) * n * s.speed;
        break;
      }
      case 0x83: case 0x93: case 0xA3: case 0xB3: {
        const uint8_t with = fetch();
        const uint16_t a = op == 0x83 ? zp(fetch()) : op == 0x93 ? word() : op == 0xA3 ? zp(uint8_t(fetch() + s.x)) : uint16_t(word() + s.x);
        bits(rd(a), with);
        break;
      }
      case 0x04: case 0x0C: case 0x14: case 0x1C: {
        const uint16_t a = op & 8 ? word() : zp(fetch());
        const uint8_t v = rd(a);
        bits(v, s.a);
        wr(a, op & 0x10 ? v & uint8_t(~s.a) : v | s.a);
        break;
      }
      case 0x08: push(s.p | 0x10); break;
      case 0x28: s.soon = s.p & 4, s.p = uint8_t(pop() & ~0x10); break;
      case 0x48: push(s.a); break;
      case 0x68: s.a = nz(pop()); break;
      case 0x5A: push(s.y); break;
      case 0x7A: s.y = nz(pop()); break;
      case 0xDA: push(s.x); break;
      case 0xFA: s.x = nz(pop()); break;
      case 0x18: s.p &= uint8_t(~1); break;
      case 0x38: s.p |= 1; break;
      case 0x58: s.soon = s.p & 4, s.p &= uint8_t(~4); break;
      case 0x78: s.p |= 4; break;
      case 0xB8: s.p &= uint8_t(~0x40); break;
      case 0xD8: s.p &= uint8_t(~8); break;
      case 0xF8: s.p |= 8; break;
      case 0x1A: s.a = nz(uint8_t(s.a + 1)); break;
      case 0x3A: s.a = nz(uint8_t(s.a - 1)); break;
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
      case 0x24: case 0x2C: case 0x34: case 0x3C: bits(rd(where(op >> 2 & 7)), s.a); break;
      case 0x89: bits(fetch(), s.a); break;
      case 0x64: case 0x74: wr(where(op >> 2 & 7), 0); break;
      case 0x9C: wr(word(), 0); break;
      case 0x9E: wr(uint16_t(word() + s.x), 0); break;
      case 0x84: case 0x8C: case 0x94: wr(where((op >> 2) & 7), s.y); break;
      case 0x86: case 0x8E: wr(where((op >> 2) & 7), s.x); break;
      case 0x96: wr(zp(uint8_t(fetch() + s.y)), s.x); break;
      case 0xA0: s.y = nz(fetch()); break;
      case 0xA2: s.x = nz(fetch()); break;
      case 0xA4: case 0xAC: case 0xB4: case 0xBC: s.y = nz(rd(where((op >> 2) & 7))); break;
      case 0xA6: case 0xAE: s.x = nz(rd(where((op >> 2) & 7))); break;
      case 0xB6: s.x = nz(rd(zp(uint8_t(fetch() + s.y)))); break;
      case 0xBE: s.x = nz(rd(uint16_t(word() + s.y))); break;
      case 0xC0: compare(s.y, fetch()); break;
      case 0xC4: case 0xCC: compare(s.y, rd(where((op >> 2) & 7))); break;
      case 0xE0: compare(s.x, fetch()); break;
      case 0xE4: case 0xEC: compare(s.x, rd(where((op >> 2) & 7))); break;
      case 0x0A: carry(s.a & 0x80), s.a = nz(uint8_t(s.a << 1)); break;
      case 0x4A: carry(s.a & 1), s.a = nz(uint8_t(s.a >> 1)); break;
      case 0x2A: { const uint8_t v = uint8_t(s.a << 1 | (s.p & 1)); carry(s.a & 0x80), s.a = nz(v); break; }
      case 0x6A: { const uint8_t v = uint8_t(s.a >> 1 | (s.p & 1) << 7); carry(s.a & 1), s.a = nz(v); break; }
      default: {
        const int mode = (op >> 2) & 7, what = op >> 5;
        if ((op & 3) == 1 || (op & 0x1F) == 0x12) {  // (the last kind: through a pair of places, nothing added)
          const auto at = [&] { return (op & 3) == 1 ? where(mode) : pair(fetch()); };
          if (what == 4) wr(at(), s.a);
          else work(what, rd(at()), t);
          break;
        }
        if ((op & 3) != 2 || mode == 2 || mode == 6 || mode == 0 || mode == 4 || what == 4 || what == 5) break;  // nothing
        const uint16_t a = where(mode);
        uint8_t v = rd(a);
        switch (what) {
          case 0: carry(v & 0x80), v = uint8_t(v << 1); break;
          case 1: { const uint8_t r = uint8_t(v << 1 | (s.p & 1)); carry(v & 0x80), v = r; break; }
          case 2: carry(v & 1), v = uint8_t(v >> 1); break;
          case 3: { const uint8_t r = uint8_t(v >> 1 | (s.p & 1) << 7); carry(v & 1), v = r; break; }
          case 6: --v; break;
          default: ++v;
        }
        wr(a, nz(v));
      }
    }
    s.clock += uint64_t(cycles) * s.speed;
  }
}

} // namespace

std::unique_ptr<ChipMachine> pcEngine(std::shared_ptr<const std::vector<uint8_t>> rom, bool super) {
  if (!rom || rom->size() < 0x2000 || rom->size() > (4 << 20)) return nullptr;
  auto machine = std::make_unique<PcEngine>(std::move(rom), super);
  if (!machine->good()) return nullptr;
  return machine;
}

} // namespace gamemusic
