// Commodore's 64 without a picture and without sound, for watching what a game does with its sound chip (watch.h): the 6510 with
// its 64 KB of memory and the port that says which of the chips lie over it, two CIAs with their timers, the raster's interrupt,
// a cassette, and cartridges. A cassette is played into the machine once, the way the console does it, with the game's own loader;
// time begins when it is loaded (power()).
//
// The writes the search sees: 0x00-0x18 the sound chip's registers; 0xE00 and 0xF00 a note (mos.h).
#include "drive.h"
#include "mos.h"

#include <array>
#include <cstddef>
#include <cstdio>
#include <map>
#include <mutex>

namespace gamemusic {

namespace {

constexpr double kC64Clock = 985248;     // the European machine; games on cassette were made for it
constexpr double kC64ClockUsa = 1022727;

struct CiaTimer {
  uint16_t latch, count;
  uint64_t base;   // when `count` was so many
  uint8_t control;
  bool on;
};

struct Cia {
  CiaTimer t[2];
  uint8_t port[2], direction[2];
  uint8_t mask, flags;
  bool raised;              // it asks for an interrupt, until somebody reads why (a mask set later changes nothing)
  uint8_t shift, sending;   // sending: so many turns of the first timer until a byte is out
  uint8_t alarm[4];
  uint64_t day;    // when its clock stood at zero
  bool stopped;
};

struct C64Core : MosCore {
  Cia cia[2];
  uint8_t direction, port;  // 0000, 0001
  uint8_t vic[0x40];
  uint8_t asked;            // the picture chip's interrupts
  uint64_t raster;          // when the line comes that it waits for
  uint64_t halt;            // when the picture next stops the processor (with a disk only)
  uint8_t sid[0x20];
  uint8_t wires;            // what went over to the sound chip last; it gives that back for a while where it has nothing to say
  uint64_t wired;
  uint64_t third, thirdAt;  // the third voice's counter, all its bits, and when it stood there
  uint32_t noise;           // and its noise
  uint64_t noised;
  uint8_t fresh;            // voices whose note was struck anew since the last look
  bool nmi;
  // The cassette: which pulse is next and when it ends; how long it has not been listened to.
  uint32_t pulse;
  uint64_t pulseEnd, motorOff, listened;
  bool play, motor;
  // The cartridge.
  uint8_t bank;
  bool exrom, game;         // (as the lines are: true = high, nothing there)
  uint32_t frame;
  uint64_t next;
  uint8_t keys[8];          // pressed ones, a bit for each row, column by column
  uint8_t stick[2];
  uint32_t gates;           // notes begun so far
  uint32_t asking;          // since which picture keys are pressed in the middle of a cassette
  uint8_t color[0x400];
  uint64_t since;           // so long it ran before its time began: the disk drive's clock goes on
  uint64_t talked;          // when something last moved on the cable to the drive
  uint64_t answered;        // when the drive itself last did something there
  uint8_t held;             // what it did
  uint8_t cable;            // how it stood then
  DriveCore drive;
  uint8_t ram[0x10000];
};

struct Cassette {
  std::vector<uint32_t> pulses;  // each one's length in clocks
};
struct CartridgeChip {
  uint16_t at;
  std::vector<uint8_t> bytes;
};
struct Cartridge {
  int type = 0;
  bool exrom = true, game = true;
  std::map<int, std::pair<std::vector<uint8_t>, std::vector<uint8_t>>> banks;  // the lower and the upper 8 KB of each
};

// Games that were loaded lately: a cassette is played in once, not for every song again.
struct Loaded {
  uint64_t file;
  std::vector<uint8_t> state;
  bool busy, stops;  // (the drive goes on with it; the picture stops the processor)
};
std::mutex loadedLock;
std::vector<Loaded> loadedLately;
uint64_t numberOf(const std::vector<uint8_t>& bytes, bool usa) {
  uint64_t h = 0xCBF29CE484222325ull ^ bytes.size() * 2 ^ usa;
  for (const uint8_t b : bytes) h = (h ^ b) * 0x100000001B3ull;
  return h;
}

class C64 final : public MosMachine<C64> {
public:
  static constexpr bool kProgramInRam = true;
  static constexpr bool kExact = true;
  static constexpr uint16_t kRest = 0xDEF0;  // (nothing lies there; the port may put memory there, so it is asked for by its number)

  int loose() const override { return 2; }

  C64(std::shared_ptr<const std::vector<uint8_t>> file, bool usa, bool onward) : file_(std::move(file)), usa_(usa), onward_(onward) {
    const auto& f = *file_;
    basic_ = commodoreRoms()[0], kernal_ = commodoreRoms()[1], letters_ = commodoreRoms()[2];
    if (kernal_.size() != 0x2000 || basic_.size() != 0x2000) return;
    // (The letters' shapes: no song needs them, and the app does not ask for their file.)
    if (letters_.size() != 0x1000) letters_.assign(0x1000, 0);
    if (f.size() > 0x14 && !std::memcmp(f.data(), "C64-TAPE-RAW", 12)) good_ = cassette();
    else if (f.size() > 0x40 && !std::memcmp(f.data(), "C64 CARTRIDGE", 13)) good_ = cartridge();
    else if (commodoreRoms()[3].size() == 0x4000 && diskFrom(f, disk_)) turning_ = commodoreRoms()[3], drive_ = std::make_unique<Drive>(s.drive, disk_, turning_), good_ = true;
    if (good_) power();
  }
  bool good() const { return good_; }

  void power() override {
    if (!loaded_.empty()) { back(loaded_); return; }
    std::memset(static_cast<void*>(&s), 0, sizeof s);
    writes_.clear();
    for (int i = 0; i < 0x10000; ++i) s.ram[i] = i & 0x40 ? 0xFF : 0;
    s.sp = 0xFF, s.p = 0x24, s.direction = 0x2F, s.port = 0x37;
    s.exrom = cart_.exrom, s.game = cart_.game;
    for (Cia& c : s.cia) for (CiaTimer& t : c.t) t.latch = t.count = 0xFFFF;
    s.raster = kNeverAgain, s.halt = kNeverAgain, s.pulseEnd = kNeverAgain, s.noise = 0x7FFFF8;
    s.next = frameClocks();
    s.pc = uint16_t(get(0xFFFC) | get(0xFFFD) << 8);
    s.event = 1;
    if (drive_) drive_->power();
    if (!tape_.pulses.empty() || drive_) {
      const uint64_t file = numberOf(*file_, usa_) ^ (onward_ ? 0x9E3779B97F4A7C15ull : 0);
      {
        std::lock_guard<std::mutex> hold(loadedLock);
        for (const Loaded& l : loadedLately) if (l.file == file) loaded_ = l.state, busy_ = l.busy, stops_ = l.stops;
      }
      if (!loaded_.empty()) { back(loaded_); return; }
      drive_ ? boot() : load();
      if (onward_ && !drive_) handsOff();
      keep(loaded_);
      std::lock_guard<std::mutex> hold(loadedLock);
      if (loadedLately.size() >= 6) loadedLately.erase(loadedLately.begin());
      loadedLately.push_back({file, loaded_, busy_, stops_});
      return;
    }
    if (onward_) handsOff();
    keep(loaded_);
  }

  double clocksASecond() const override { return usa_ ? kC64ClockUsa : kC64Clock; }
  double clocksAFrame() const override { return double(frameClocks()); }
  void sit(int hands, int) override { hands_ = hands; }
  int hands() const override { return hands_; }
  void poke(uint16_t address, uint8_t value) override { s.ram[address] = value; }
  uint8_t peek(uint16_t address) const override { return s.ram[address]; }
  std::pair<const uint8_t*, size_t> program() const { return {s.ram, 0x10000}; }
  uint8_t cartridge(uint32_t where) const override { return s.ram[where & 0xFFFF]; }

  void heard(const ChipWrite& w) override { if (w.where < 0x19) sound(uint8_t(w.where), w.value); }
  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    for (int r = 0; r < 0x19; ++r) out.push_back({0, uint16_t(r), s.sid[r]});
    return out;
  }
  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const override {
    auto memory = [](const ChipWrite& w, std::vector<uint8_t>& out) {
      if (w.where < 0x19) out.insert(out.end(), {0x49, uint8_t(w.where), w.value});
      return true;
    };
    return vgmOf(standing, writes, from, until, loop, clocksASecond(), 0x104, uint32_t(clocksASecond()), 0x49, memory);
  }

  // --- For the processor ---
  bool nmi() {
#ifdef DRIVE_TRACE
    static const char* list = std::getenv("CTRACE");
    static const double from = std::getenv("CFROM") ? std::atof(std::getenv("CFROM")) : 0;
    static const int most = std::getenv("CMANY") ? std::atoi(std::getenv("CMANY")) : 300;
    static int many = 0;
    struct Last { double at; uint16_t pc; uint8_t a, x, y, p, sp, bank; };
    static Last last[65536];
    static unsigned lately = 0;
    static const bool asked = std::getenv("CLAST");
    // (Said when it stands where nothing is, or at an instruction that stops the processor.)
    static bool said = false;
    const uint8_t op = asked && !said ? get(s.pc) : 0xEA;
    static const long there = std::getenv("CLASTAT") ? std::strtol(std::getenv("CLASTAT"), nullptr, 16) : -1;  // (or when it comes here)
    if (asked && !said && there >= 0 ? s.pc == there : asked && !said && ((op & 0x1F) == 0x12 || (op & 0x9F) == 0x02 || nowhere(s.pc) || (!op && !get(uint16_t(s.pc + 1)) && double(s.clock) > from * clocksASecond()))) {
      said = true;
      for (unsigned i = lately > 65000 ? lately - 65000 : 0; i < lately; ++i) {
        const Last& l = last[i & 65535];
        std::fprintf(stderr, "last %.5f %04X a %02X x %02X y %02X p %02X sp %02X 01 %02X\n", l.at, l.pc, l.a, l.x, l.y, l.p, l.sp, l.bank);
      }
      std::fprintf(stderr, "last then %04X\n", s.pc);
    }
    if (asked && !s.lost) last[lately++ & 65535] = {double(s.clock) / clocksASecond(), s.pc, s.a, s.x, s.y, s.p, s.sp, s.ram[1]};
    if (list && many < most && double(s.clock) > from * clocksASecond() && (!std::getenv("CPLAY") || !loading_)) {
      char now[8];
      std::snprintf(now, sizeof now, "%04X", s.pc);
      if (*list == '*' || std::strstr(list, now)) ++many, std::fprintf(stderr, "console %.5f line %llu pc %04X a %02X x %02X y %02X p %02X sp %02X\n", double(s.clock) / clocksASecond(), (unsigned long long)(s.clock % frameClocks() / (frameClocks() == 19656 ? 63 : 65)), s.pc, s.a, s.x, s.y, s.p, s.sp);
      static const long shown = std::getenv("CRAM") ? std::strtol(std::getenv("CRAM"), nullptr, 16) : -1;
      if (shown >= 0 && (*list == '*' || std::strstr(list, now))) for (int i = 0; i < 16; ++i) std::fprintf(stderr, "%02X%s", s.ram[(shown + i) & 0xFFFF], i == 15 ? "\n" : " ");
    }
#endif
    const bool now = s.nmi;
    s.nmi = false;
    return now;
  }
  bool irq() const { return s.cia[0].raised || (s.asked & s.vic[0x1A] & 15); }
  bool nowhere(uint16_t a) const { return a >= 0xD000 && a < 0xDC00 && io(); }
  bool ramHere(uint16_t a) const { return a < 0xD000 || a >= 0xE000 || !io(); }  // (a write goes through to it everywhere else)
  uint16_t ramAt(uint16_t a) const { return a; }
  uint32_t functionAt(uint16_t a) const { return a; }
  uint32_t cartridgeAt(uint16_t a) const { return a; }
  bool soundAt(uint16_t a, uint8_t) const { return a >= 0xD400 && a < 0xD800 && io() && (a & 31) < 0x18; }

  int lines() const { return (s.port | ~s.direction) & 7; }
  bool io() const { const int l = lines(); return (l & 4) && (l & 3); }
  uint8_t get(uint16_t a) {
    if (a < 0x8000) return a > 1 ? s.ram[a] : a ? portIn() : s.direction;
    const int l = lines();
    if (!s.game && s.exrom) {  // (a cartridge that takes the whole machine)
      if (a < 0xA000) return cartAt(false, a);
      if (a >= 0xE000) return cartAt(true, a);
      if (a >= 0xD000 && a < 0xE000) return chipIn(a);
      return s.ram[a];
    }
    if (a < 0xA000) return !s.exrom && (l & 3) == 3 ? cartAt(false, a) : s.ram[a];
    if (a < 0xC000) return !s.exrom && !s.game && (l & 2) ? cartAt(true, a) : (l & 3) == 3 ? basic_[a & 0x1FFF] : s.ram[a];
    if (a < 0xD000) return s.ram[a];
    if (a < 0xE000) return !(l & 3) ? s.ram[a] : l & 4 ? chipIn(a) : letters_[a & 0xFFF];
    return l & 2 ? kernal_[a & 0x1FFF] : s.ram[a];
  }
  void put(uint16_t a, uint8_t v) {
    if (a > 1 && (a < 0xD000 || a >= 0xE000)) { s.ram[a] = v; return; }
    if (a <= 1) {
      (a ? s.port : s.direction) = v;
      const bool motor = !((s.port | ~s.direction) & 0x20);
      if (motor != s.motor) turns(motor);
      return;
    }
    if ((!s.game && s.exrom) || io()) chipOut(a, v);
    else s.ram[a] = v;
  }
  void events() {
    if (s.halt <= s.clock) s.clock += 43, s.halt = nextHalt();
    const uint64_t now = s.clock;
    uint64_t next = std::min(now + 20000, s.halt);
    for (int c = 0; c < 2; ++c) {
      for (int t = 0; t < 2; ++t) {
        for (uint64_t at = over(c, t); at <= now; at = over(c, t)) under(c, t, at);
        next = std::min(next, over(c, t));
      }
    }
    while (s.raster <= now) s.asked |= 1, s.raster += frameClocks();
    next = std::min(next, s.raster);
    if (s.motor && s.play) {
      while (s.pulseEnd <= now) {
        if (s.cia[0].flags & 0x10) { if (now - s.listened > uint64_t(3 * clocksASecond())) s.motorOff = std::min(s.motorOff, now); }
        flag(0, 0x10);
        s.pulseEnd += ++s.pulse < tape_.pulses.size() ? tape_.pulses[s.pulse] : kNeverAgain / 2;
      }
      next = std::min(next, s.pulseEnd);
    }
    while (now >= s.next) s.next += frameClocks(), ++s.frame, press();
    next = std::min(next, s.next);
    listen();
    s.event = std::max(now + 1, next);
    if (s.dirty) s.event = std::min(s.event, std::max(now + 1, s.dirty + kQuiet));
  }

  C64Core s;

private:
  static constexpr uint64_t kQuiet = 1500;
  std::shared_ptr<const std::vector<uint8_t>> file_;
  bool usa_ = false, good_ = false, loading_ = false;
  bool busy_ = false;  // the drive goes on while the music plays
  int hands_ = 0;
  Cassette tape_;
  Cartridge cart_;
  Disk disk_;
  std::unique_ptr<Drive> drive_;
  bool stops_ = true;  // the picture stops the processor (disks only)
  // The second way with a disk ("rom.on.d64"): nobody touches anything while there is music (California Games, whose title goes away
  // at the first press), and where it ends a key is pressed to make the disk go on. The first way stays as it is, for the songs known by it.
  const bool onward_;
  bool hangs_ = false;  // the drive is still busy, and nothing has come of it
  uint64_t reached_ = 0;  // how long it loaded
  std::vector<uint8_t> basic_, kernal_, letters_, turning_, loaded_;

  uint64_t lineClocks() const { return usa_ ? 65 : 63; }
  uint64_t frameLines() const { return usa_ ? 263 : 312; }
  uint64_t frameClocks() const { return lineClocks() * frameLines(); }

  // --- What stands in the file ---
  bool cassette() {
    const auto& f = *file_;
    const int version = f[12];
    for (size_t i = 0x14; i < f.size(); ++i) {
      uint32_t n = f[i] * 8u;
      if (!f[i]) {
        n = 20000;
        if (version >= 1 && i + 3 < f.size()) n = f[i + 1] | f[i + 2] << 8 | uint32_t(f[i + 3]) << 16, i += 3;
      }
      tape_.pulses.push_back(std::max(n, 40u));
    }
    return tape_.pulses.size() > 5000;
  }
  bool cartridge() {
    const auto& f = *file_;
    auto word = [&](size_t i) { return f[i] << 8 | f[i + 1]; };
    auto wide = [&](size_t i) { return uint32_t(word(i)) << 16 | uint32_t(word(i + 2)); };
    cart_.type = word(0x16), cart_.exrom = f[0x18], cart_.game = f[0x19];
    for (size_t i = std::max<size_t>(0x40, wide(0x10)); i + 16 < f.size() && !std::memcmp(f.data() + i, "CHIP", 4);) {
      const size_t all = wide(i + 4), size = size_t(word(i + 14));
      const int bank = word(i + 10), at = word(i + 12);
      if (i + 16 + size > f.size() || size > 0x4000) return false;
      auto& [low, high] = cart_.banks[bank];
      const uint8_t* p = f.data() + i + 16;
      if (at < 0xA000) low.assign(p, p + std::min<size_t>(size, 0x2000));
      if (at >= 0xA000 || size > 0x2000) { const size_t skip = at < 0xA000 ? 0x2000 : 0; high.assign(p + skip, p + size); }
      i += std::max<size_t>(all, 16);
    }
    return !cart_.banks.empty();
  }
  uint8_t cartAt(bool high, uint16_t a) const {
    const auto b = cart_.banks.find(s.bank);
    if (b == cart_.banks.end()) return 0xFF;
    const std::vector<uint8_t>& v = high ? b->second.second : b->second.first;
    return v.empty() ? 0xFF : v[(a & 0x1FFF) % v.size()];
  }

  // --- The cassette ---
  void turns(bool on) {
    s.motor = on;
    if (on) s.motorOff = kNeverAgain, s.pulseEnd = s.clock + 20000 + (s.pulse < tape_.pulses.size() ? tape_.pulses[s.pulse] : 0), s.listened = s.clock;
    else s.motorOff = s.clock, s.pulseEnd = kNeverAgain;
    s.event = s.clock;
  }
  // The second way with a cassette or a cartridge ("rom.on.tap", "rom.on.crt"): the game is there, and nobody touches anything while
  // there is music; where there is none, a key. It begins right before the longest stretch of music.
  void handsOff() {
    loading_ = true;
    const double second = clocksASecond();
    std::vector<uint8_t> silent, before, fullest;
    keep(silent), before = silent;
    uint32_t most = 0, first = s.gates, last = s.gates;
    uint64_t sounded = 0, silentAt = s.clock, began = 0, quiet = s.clock;
    const uint64_t patience = s.clock + uint64_t(240 * second);
    for (int presses = 0; s.clock < patience && !s.lost;) {
      run(s.clock + 5000, nullptr);
      const bool playing = sounded && double(s.clock - sounded) < 4 * second;
      if (s.gates != last) {
        if (!playing) before = silent, first = last, began = s.clock;
        last = s.gates, sounded = quiet = s.clock, s.asking = last - first >= 4 ? 0 : s.asking;
        if (last - first > std::max<uint32_t>(most, 11)) most = last - first, fullest = before;
        if (last - first >= 90 && double(s.clock - began) > 40 * second) break;
        continue;
      }
      if (playing) continue;
      if (double(s.clock - silentAt) > 0.5 * second) silentAt = s.clock, keep(silent);
      if (double(s.clock - quiet) < (s.asking ? 25 : most ? 6 : 20) * second) continue;
      quiet = s.clock;
      if (s.asking) { s.asking = 0; continue; }
      if (++presses > 4) break;
      s.asking = s.frame + 1;
    }
    s.asking = 0;
    if (!fullest.empty()) back(fullest);
    s.asking = 0;
    beginTime();
    loading_ = false;
  }
  // As the user does it: SHIFT and RUN/STOP, then PLAY. Until nobody has listened to the tape for a while.
  void load() {
    loading_ = true;
    run(uint64_t(2.8 * clocksASecond()), nullptr);
    static const char type[] = "LOAD\rRUN\r";
    std::memcpy(s.ram + 0x277, type, 9), s.ram[0xC6] = 9;
    s.play = true, s.motorOff = kNeverAgain;
    const uint64_t most = uint64_t(1500 * clocksASecond());
    // (Between the name of a program and the program itself the console waits for up to thirteen seconds; whatever a game does
    // meanwhile it does again afterwards.)
    std::vector<uint8_t> stood;
    uint64_t when = 0;
    uint32_t gates = 0;
    int asked = 0;
    while (s.clock < most && !s.lost) {
      run(s.clock + 50000, nullptr);
      if (!s.motor && s.motorOff != when) when = s.motorOff, gates = s.gates, keep(stood);
      const bool off = !s.motor && s.motorOff != kNeverAgain && s.clock - s.motorOff > uint64_t(16 * clocksASecond());
      const bool deaf = s.motor && s.motorOff != kNeverAgain && s.clock > s.motorOff;
      if (std::getenv("C64SAY") && std::atoi(std::getenv("C64SAY")) > 1 && !s.motor && s.motorOff != kNeverAgain && s.pulse)
        std::fprintf(stderr, "%.2f pc %04X sp %02X p %02X port %02X cia1 mask %02X flags %02X ta %d %04X %04X jiffy %02X%02X%02X C0 %02X irq %02X%02X\n", double(s.clock) / clocksASecond(), s.pc, s.sp, s.p, s.port, s.cia[0].mask, s.cia[0].flags, s.cia[0].t[0].on, s.cia[0].t[0].latch, counted(0, 0), s.ram[0xA0], s.ram[0xA1], s.ram[0xA2], s.ram[0xC0], s.ram[0x315], s.ram[0x314]);
      // What stops in the middle of a cassette and makes no music waits for a key, or for the choice of a level.
      if (off && !s.lost && s.pulse < tape_.pulses.size() * 9 / 10 && s.gates - gates < 6 && ++asked < 16) {
        back(stood);
        const uint32_t had = s.pulse;
        s.asking = s.frame + 1;
        const uint64_t patience = s.clock + uint64_t(40 * clocksASecond());
        while (s.clock < patience && !s.lost && s.pulse < had + 400) run(s.clock + 20000, nullptr);
        s.asking = 0;
        if (!s.lost && s.pulse >= had + 400) { when = kNeverAgain; continue; }
      }
      if (off) back(stood);
      if (std::getenv("C64SAY") && (s.clock / 100000) % 100 == 0) std::fprintf(stderr, "%.1f s, pulse %u of %zu, motor %d, pc %04X\n", double(s.clock) / clocksASecond(), s.pulse, tape_.pulses.size(), s.motor, s.pc);
      if (off || deaf || s.pulse >= tape_.pulses.size()) break;
    }
    if (std::getenv("C64SAY")) std::fprintf(stderr, "places: ram %zu color %zu vic %zu cia %zu %zu port %zu\n", offsetof(C64Core, ram), offsetof(C64Core, color), offsetof(C64Core, vic), offsetof(C64Core, cia), sizeof(Cia), offsetof(Cia, port));
    if (std::getenv("C64SAY")) std::fprintf(stderr, "loaded at %.1f s, pulse %u of %zu, motor %d, pc %04X lost %d\n", double(s.clock) / clocksASecond(), s.pulse, tape_.pulses.size(), s.motor, s.pc, s.lost);
    beginTime();
    loading_ = false;
  }
  // Time begins now.
  void beginTime() {
    const uint64_t zero = s.clock / frameClocks() * frameClocks();
    auto less = [&](uint64_t& t) { if (t != kNeverAgain) t -= std::min(t, zero); };
    for (Cia& c : s.cia) {
      for (CiaTimer& t : c.t) if (t.on) {
        const uint64_t gone = s.clock - std::min(s.clock, t.base);
        t.count = uint16_t(t.count - std::min<uint64_t>(gone, t.count)), t.base = s.clock - zero;
      }
      c.day = 0;
    }
    less(s.raster), less(s.halt), less(s.pulseEnd), less(s.motorOff), less(s.listened), less(s.next), less(s.dirty), less(s.wired), less(s.thirdAt);
    less(s.talked), less(s.answered), s.since += zero;
    s.clock -= zero, s.event = s.clock, s.frame = 0;
    writes_.clear();
  }

  // --- The disk drive, at the other end of the cable ---
  // What the console pulls down: 1 data, 2 clock, 4 attention.
  uint8_t pulls() const {
    const uint8_t out = s.cia[1].port[0] & s.cia[1].direction[0];
    return uint8_t((out & 0x20 ? 1 : 0) | (out & 0x10 ? 2 : 0) | (out & 8 ? 4 : 0));
  }
  // (What one side changes, the other sees half a millionth of a second later.)
  uint8_t cable(bool out = false) {
    const double time = double(s.clock + s.since) * 1e6 / clocksASecond();
    // (Once the game is there the drive stands still: many games change the picture's memory at the same port with every frame, and
    // the drive would read the turning disk along with every try of the search.)
    if (loading_ || busy_) drive_->to(uint64_t(out ? std::ceil(time + 0.5) - 1 : std::max(0.0, time - 0.5)));
    const uint8_t now = uint8_t(pulls() | drive_->pulls());
    if (now != s.cable) s.cable = now, s.talked = s.clock;
    if (const uint8_t held = drive_->holds(); held != s.held) s.held = held, s.answered = s.clock;
    return now;
  }
  // As the user does it: LOAD"*",8,1, then RUN when the console says it is ready. Until nothing has moved on the cable for a while.
  // Where it says no more than that afterwards, the first file is not the one to begin with, or wants to lie where BASIC puts it.
  void boot() {
    std::vector<uint8_t> cold, first, farthest;
    keep(cold);
    // (Some protected disks have one mark in a whole turn. Where the head comes down in a bad place the loader reads nonsense and
    // waits for ever, on a real drive too: off and on again, with the disk in another place.)
    // (The last time without the picture's stops, where it got lost with them: Metro-Cross.)
    uint64_t farther = 0;
    int astray = 0;
    stops_ = true;
    for (int again = 0; again < (std::getenv("C64STOP") ? 1 : 3); ++again) {
      if (again) back(cold), drive_->turnBy(uint32_t(again) * 1723);
      if (astray == 2) stops_ = false;
      hangs_ = false;
      const bool there = started("*", true);
      if (there && !hangs_) return;
      if (!again) keep(first);
      if (there && reached_ > farther) farther = reached_, keep(farthest);
      if (!there && !s.lost) break;
      astray += s.lost;
    }
    stops_ = true;
    if (farther) { back(farthest); return; }
    back(cold);
    if (started("*", false)) return;
    back(cold);
    const std::vector<std::string> names = listed();
    for (size_t i = 0; i < std::min<size_t>(names.size(), 5); ++i) {
      back(cold);
      if (started(names[i], true)) return;
    }
    back(first);
  }
  // The files of the disk that may be the beginning, the likeliest first.
  std::vector<std::string> listed() {
    loading_ = true;
    run(uint64_t(2.8 * clocksASecond()), nullptr);
    type("L\xCF\"$\",8\r");
    const uint64_t patience = s.clock + uint64_t(20 * clocksASecond());
    int ready = 0;
    while (s.clock < patience && !s.lost && ready < 12) {
      run(s.clock + 20000, nullptr);
      ready = double(s.clock - s.talked) > 0.1 * clocksASecond() && s.ram[0xC6] == 0 && s.pc >= 0xE5CA && s.pc <= 0xE5D6 ? ready + 1 : 0;
    }
    std::vector<std::pair<int, std::string>> found;
    uint16_t at = 0x801;
    for (int line = 0; line < 150 && at < 0x3000; ++line) {
      const uint16_t next = uint16_t(s.ram[at] | s.ram[at + 1] << 8);
      if (next <= at || next > at + 80) break;
      const std::string text(reinterpret_cast<const char*>(s.ram + at + 4), size_t(next - at - 5));
      const int blocks = s.ram[at + 2] | s.ram[at + 3] << 8;
      at = next;
      const size_t from = text.find('"'), to = from == std::string::npos ? from : text.find('"', from + 1);
      if (!line || to == std::string::npos || text.find("PRG", to) == std::string::npos || !blocks) continue;
      const std::string name = text.substr(from + 1, to - from - 1);
      int worth = 0;
      for (const char* word : {"LOAD", "BOOT", "START", "MENU", "INTRO", "RUN", "AUTO", "GAME", "TITLE", "MAIN"}) worth += name.find(word) != std::string::npos ? 4 : 0;
      if (!found.empty() && !name.empty()) found.push_back({worth + (blocks < 12 ? 1 : 0), name});
      else found.push_back({worth, name});  // (the first one has been tried)
    }
    if (!found.empty()) found.erase(found.begin());
    std::stable_sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<std::string> out;
    for (auto& f : found) if (!f.second.empty()) out.push_back(f.second);
    return out;
  }
  // Ten keys at a time: more it does not remember.
  void type(const std::string& text) {
    for (size_t i = 0; i < text.size(); i += 10) {
      const size_t n = std::min<size_t>(10, text.size() - i);
      std::memcpy(s.ram + 0x277, text.data() + i, n), s.ram[0xC6] = uint8_t(n);
      const uint64_t patience = s.clock + uint64_t(clocksASecond());
      while (s.ram[0xC6] && i + n < text.size() && s.clock < patience) run(s.clock + 2000, nullptr);
    }
  }
  bool started(const std::string& name, bool where) {
    loading_ = true;
    run(uint64_t(2.8 * clocksASecond()), nullptr);
    type("L\xCF\"" + name + (where ? "\",8,1\r" : "\",8\r"));
    s.talked = s.answered = s.clock;
    bool going = true;
    const bool say = std::getenv("C64SAY") != nullptr;
    if (say) std::fprintf(stderr, "LOAD \"%s\"%s\n", name.c_str(), where ? ",8,1" : ",8");
    const double second = clocksASecond();
    const uint64_t most = uint64_t(900 * second);
    std::vector<uint8_t> stood;
    uint64_t when = 0;
    uint32_t gates = 0;
    int asked = 0, runs = 0, ready = 0;
    bool waited = false, busy = false;
    // (The second way: the longest stretch of music since the start, and how the console stood right before it.)
    std::vector<uint8_t> silent, before, fullest;
    uint32_t most_ = 0, first = 0, last = 0;
    uint64_t sounded = 0, silentAt = 0, began = 0;
    int onwards = 0;
    busy_ = false;
    uint64_t look = uint64_t(180 * second);
    uint32_t heard = 0;
    while (s.clock < most && !s.lost) {
      run(s.clock + 2000, nullptr);
      if (onward_) {
        const bool playing = sounded && double(s.clock - sounded) < 4 * second;
        if (s.gates != last) {
          if (!playing) before = silent, first = last, began = s.clock;
          last = s.gates, sounded = s.clock;
          if (last - first > std::max<uint32_t>(most_, 11)) most_ = last - first, fullest = before;
          if (last - first >= 90 && double(s.clock - began) > 40 * second) break;
          continue;
        }
        if (playing) continue;
        if (!silentAt || double(s.clock - silentAt) > 0.5 * second) silentAt = s.clock, keep(silent);
      }
      // (Autoduel plays its music and never leaves the drive alone. Then the drive goes on with it.)
      if (s.clock > look) {
        if (look > uint64_t(200 * second) && s.gates - heard >= 120) { hangs_ = false, busy = true; break; }
        heard = s.gates, look += uint64_t(60 * second);
      }
      if (const char* stop = std::getenv("C64STOP"); stop && double(s.clock) > std::atof(stop) * second) break;
      if (say && (s.clock / 20000 % 100 == 0 || (std::atoi(std::getenv("C64SAY")) > 1 && (!std::getenv("C64FROM") || double(s.clock) > std::atof(std::getenv("C64FROM")) * second)))) std::fprintf(stderr, "%.2f s, pc %04X, drive pc %04X head %d motor %d, talked %.1f, gates %u, asked %d\n", double(s.clock) / second, s.pc, s.drive.pc, s.drive.head / 2, s.drive.via[1].port[1] >> 2 & 1, double(s.talked) / second, s.gates, asked);
      // (The console waits for a line to be typed.)
      ready = s.pc >= 0xE5CA && s.pc <= 0xE5D6 && !s.ram[0xC6] && (s.port & 7) == 7 ? ready + 1 : 0;
      if (ready > 120 && double(s.clock - s.talked) > 0.1 * second) {
        if (++runs > 2) { going = false; break; }
        if (say) std::fprintf(stderr, "%.1f s: ready, RUN\n", double(s.clock) / second);
        static const char go[] = "RUN\r";
        std::memcpy(s.ram + 0x277, go, 4), s.ram[0xC6] = 4, ready = -400, s.talked = s.answered = s.clock;
        continue;
      }
      // (As it stood when the drive had given its last word: a game moves the cable itself once more when it begins, and its
      // first tune may have been asked for by then: Arkanoid, Beach Volley.)
      if (s.answered != when && double(s.clock - s.answered) > 0.002 * second) {
        when = s.answered, gates = s.gates, keep(stood);
      }
      // (A sector that can't be read keeps the drive busy for nine seconds and a half, and some disks have such ones on purpose.)
      if (s.answered != when || double(s.clock - s.talked) < (drive_->turning() ? 14 : 9) * second) continue;
      // (Quiet by now, and nothing is being loaded: a key.)
      if (onward_ && most_) {
        if (++onwards > 6) break;
        s.asking = s.frame + 1;
        const uint64_t enough = s.clock + uint64_t(25 * second), word = s.answered;
        while (s.clock < enough && !s.lost && s.answered == word && s.gates - last < 4) run(s.clock + 20000, nullptr);
        s.asking = 0;
        if (s.lost || (s.answered == word && s.gates - last < 4)) break;
        when = 0, waited = false, asked = 0;
        continue;
      }
      hangs_ = drive_->turning() && s.gates < 6;
      // (A picture or a text may stand for half a minute before it goes on, and a key would begin it anew.)
      if (s.gates - gates < 6 && !waited) {
        waited = true;
        const uint64_t patience = s.clock + uint64_t(30 * second), before = s.talked;
        while (s.clock < patience && !s.lost && s.gates - gates < 6 && s.talked < before + uint64_t(second)) run(s.clock + 20000, nullptr);
        if (!s.lost && s.talked != before) { when = 0, waited = false; continue; }
        if (!s.lost && s.gates - gates >= 6) { hangs_ = false; break; }
      }
      // What makes no music now may wait for a key, or for the choice of a level.
      if (s.gates - gates < 6 && ++asked < 8) {
        back(stood);
        s.asking = s.frame + 1;
        const uint64_t patience = s.clock + uint64_t(25 * second), before = s.talked;
        while (s.clock < patience && !s.lost && s.gates - gates < 6 && s.talked < before + uint64_t(4 * second)) run(s.clock + 20000, nullptr);
        s.asking = 0;
        if (!s.lost && s.talked != before) { when = 0, waited = false; continue; }
        if (!s.lost && s.gates - gates >= 6) { hangs_ = false; break; }
      }
      back(stood);
      break;
    }
    if (!fullest.empty()) back(fullest), hangs_ = false;
    if (onward_) busy = true;  // (some wait for the drive's answer before they sing)
    static int dumped = 0;
    if (const char* to = std::getenv("C64DUMP"); to && !dumped++) {
      if (std::FILE* f = std::fopen(to, "wb")) std::fwrite(s.drive.ram, 1, sizeof s.drive.ram, f), std::fwrite(s.ram, 1, sizeof s.ram, f), std::fclose(f);
      std::fprintf(stderr, "drive a %02X x %02X y %02X p %02X sp %02X, via1 %02X %02X flags %02X, via2 %02X %02X edges %02X, cable %02X, console a %02X x %02X y %02X p %02X\n", s.drive.a, s.drive.x, s.drive.y, s.drive.p, s.drive.sp, s.drive.via[0].port[1], s.drive.via[0].direction[1],
                   s.drive.via[0].flags, s.drive.via[1].port[1], s.drive.via[1].direction[1], s.drive.via[1].edges, s.cable, s.a, s.x, s.y, s.p);
    }
    if (say) std::fprintf(stderr, "loaded at %.1f s, pc %04X, gates %u, lost %d\n", double(s.clock) / second, s.pc, s.gates, s.lost);
    reached_ = s.clock;
    beginTime();
    loading_ = false, busy_ = busy;
    return going && !s.lost;
  }

  // --- The two CIAs ---
  uint64_t over(int c, int t) const {
    const CiaTimer& k = s.cia[c].t[t];
    if (!k.on || (t ? (k.control & 0x60) != 0 : (k.control & 0x20) != 0)) return kNeverAgain;
    return k.base + k.count + 1;
  }
  uint16_t counted(int c, int t) const {
    const CiaTimer& k = s.cia[c].t[t];
    if (over(c, t) == kNeverAgain) return k.count;
    const uint64_t gone = s.clock - std::min(s.clock, k.base);
    if (gone < k.count || (gone == k.count && !k.latch)) return uint16_t(k.count - gone);
    // (Nobody ever sees it at nothing: it is filled again in that very clock.)
    const uint64_t more = (gone - k.count) % (uint64_t(k.latch) + 1);
    return more ? uint16_t(k.latch - more + 1) : k.latch;
  }
  void under(int c, int t, uint64_t at) {
    Cia& k = s.cia[c];
    k.t[t].count = k.t[t].latch, k.t[t].base = at;
    if (k.t[t].control & 8) k.t[t].on = false, k.t[t].control &= uint8_t(~1);
    flag(c, uint8_t(1 << t));
    if (t == 0 && k.sending && !--k.sending) flag(c, 8);
    if (t == 0 && k.t[1].on && (k.t[1].control & 0x40)) {
      if (k.t[1].count) --k.t[1].count;
      else under(c, 1, at);
    }
  }
  void flag(int c, uint8_t bit) {
    s.cia[c].flags |= bit;
    raise(c);
  }
  void raise(int c) {
    if (!(s.cia[c].flags & s.cia[c].mask & 31)) return;
    if (c && !s.cia[c].raised) s.nmi = true;
    s.cia[c].raised = true;
  }
  uint8_t portIn() const {
    const uint8_t in = uint8_t(0x07 | (s.play ? 0 : 0x10));
    return uint8_t((s.port & s.direction) | (in & ~s.direction));
  }
  uint8_t ciaIn(int c, uint8_t r) {
    Cia& k = s.cia[c];
    switch (r) {
      case 0: {
        const uint8_t out = uint8_t((k.port[0] & k.direction[0]) | ~k.direction[0]);
        if (c && drive_) { const uint8_t low = cable(); return uint8_t((out & 0x3F) | (low & 1 ? 0 : 0x80) | (low & 2 ? 0 : 0x40)); }
        if (c) return uint8_t((out & 0x3F) | 0xC0);
        return uint8_t(out & ~s.stick[1]);
      }
      case 1: {
        uint8_t v = uint8_t((k.port[1] & k.direction[1]) | ~k.direction[1]);
        if (c) return v;
        const uint8_t columns = uint8_t((k.port[0] | ~k.direction[0]) & ~s.stick[1]);
        for (int i = 0; i < 8; ++i) if (!(columns >> i & 1)) v &= uint8_t(~s.keys[i]);
        return uint8_t(v & ~s.stick[0]);
      }
      case 2: case 3: return k.direction[r - 2];
      case 4: return uint8_t(counted(c, 0));
      case 5: return uint8_t(counted(c, 0) >> 8);
      case 6: return uint8_t(counted(c, 1));
      case 7: return uint8_t(counted(c, 1) >> 8);
      case 8: case 9: case 10: case 11: {
        const uint64_t tenths = uint64_t(double(s.clock - std::min(s.clock, k.day)) / clocksASecond() * 10);
        auto two = [](uint64_t v) { return uint8_t(v / 10 << 4 | v % 10); };
        return r == 8 ? uint8_t(tenths % 10) : r == 9 ? two(tenths / 10 % 60) : r == 10 ? two(tenths / 600 % 60) : two(tenths / 36000 % 12);
      }
      case 12: return k.shift;
      case 13: {
        if (!c && (k.flags & 0x10)) s.listened = s.clock;
        const uint8_t v = uint8_t(k.flags | (k.raised ? 0x80 : 0));
        k.flags = 0, k.raised = false;
        return v;
      }
      default: return uint8_t((k.t[r - 14].control & ~1) | (k.t[r - 14].on ? 1 : 0));
    }
  }
  void ciaOut(int c, uint8_t r, uint8_t v) {
    Cia& k = s.cia[c];
    switch (r) {
      case 0: case 1: case 2: case 3:
        if (c && drive_ && !(r & 1)) cable(true);
        (r < 2 ? k.port[r] : k.direction[r - 2]) = v;
        if (c && drive_ && !(r & 1)) drive_->pulled(pulls()), cable();
        break;
      case 4: case 6: k.t[(r - 4) / 2].latch = uint16_t((k.t[(r - 4) / 2].latch & 0xFF00) | v); break;
      case 5: case 7: {
        CiaTimer& t = k.t[(r - 5) / 2];
        t.latch = uint16_t((t.latch & 0xFF) | v << 8);
        if (!t.on) t.count = t.latch;
        break;
      }
      case 8: k.day = s.clock; break;
      case 12: k.shift = v; if (k.t[0].control & 0x40) k.sending = 16; break;
      case 13:
        if (v & 0x80) k.mask |= v & 31;
        else k.mask &= uint8_t(~v);
        raise(c);
        break;
      case 14: case 15: {
        CiaTimer& t = k.t[r - 14];
        const bool ran = over(c, r - 14) != kNeverAgain;
        t.count = counted(c, r - 14), t.base = s.clock;
        if (v & 0x10) t.count = t.latch;
        t.control = v & uint8_t(~0x10), t.on = v & 1;
        // (It takes a moment to begin, a clock more when it is filled as well: proven by loaders that decode themselves with it.)
        if (!ran || (v & 0x10)) t.base += v & 0x10 ? 3 : 2;
        break;
      }
      default: break;
    }
    s.event = s.clock;
  }

  // --- The chips between D000 and DFFF ---
  int line() const { return int(s.clock / lineClocks() % frameLines()); }
  // In every eighth line of the picture the chip fetches its characters, and the processor stands for that long. Games time their work by it
  // (Batman - The Movie starts its music where the interrupt can't come). Only with a disk: what is known of cassettes was found without it.
  uint64_t nextHalt() const {
    static const bool never = std::getenv("C64FREE") != nullptr;  // (to try a loader without)
    if (!drive_ || never || !stops_ || !(s.vic[0x11] & 0x10)) return kNeverAgain;
    const uint64_t frame = s.clock / frameClocks() * frameClocks(), first = 0x30 + (s.vic[0x11] & 7);
    for (uint64_t line = first; line <= 0xF7; line += 8)
      if (frame + line * lineClocks() + 11 > s.clock) return frame + line * lineClocks() + 11;
    return frame + frameClocks() + first * lineClocks() + 11;
  }
  void waitLine() {
    const uint64_t line = (uint64_t(s.vic[0x11] & 0x80) << 1 | s.vic[0x12]) * lineClocks();
    if (line >= frameClocks()) { s.raster = kNeverAgain; return; }
    s.raster = s.clock / frameClocks() * frameClocks() + line;
    if (s.raster <= s.clock) s.raster += frameClocks();
    s.event = s.clock;
  }
  uint8_t chipIn(uint16_t a) {
    if (s.clock >= s.event) events();
    if (a < 0xD400) {
      const uint8_t r = a & 0x3F;
      if (r == 0x11) return uint8_t((s.vic[0x11] & 0x7F) | (line() & 0x100 ? 0x80 : 0));
      if (r == 0x12) return uint8_t(line());
      if (r == 0x19) return uint8_t(s.asked | 0x70 | (s.asked & s.vic[0x1A] & 15 ? 0x80 : 0));
      if (r == 0x1A) return uint8_t(s.vic[r] | 0xF0);
      if (r == 0x1E || r == 0x1F) return 0;
      if (r == 0x16) return uint8_t(s.vic[r] | 0xC0);
      return r >= 0x2F ? 0xFF : r >= 0x20 ? uint8_t(s.vic[r] | 0xF0) : s.vic[r];
    }
    if (a < 0xD800) {
      const uint8_t r = a & 31;
      if (r == 0x1B) return third();
      if (r == 0x1C) return s.sid[0x12] & 1 ? 0xC0 : 0;
      return r == 0x19 || r == 0x1A ? 0xFF : s.clock - s.wired < 7400 ? s.wires : 0;
    }
    if (a < 0xDC00) return uint8_t(s.color[a & 0x3FF] | 0xF0);
    if (a < 0xDD00) return ciaIn(0, a & 15);
    if (a < 0xDE00) return ciaIn(1, a & 15);
    return cartIn(a);
  }
  void chipOut(uint16_t a, uint8_t v) {
    // (It stood before it could get as far as writing.)
    if (s.clock > s.halt) events();
    if (a < 0xD400) {
      const uint8_t r = a & 0x3F;
      if (r == 0x19) { s.asked &= uint8_t(~v); return; }
      s.vic[r] = v;
      if (r == 0x11) s.halt = nextHalt();
      if (r == 0x11 || r == 0x12) waitLine();
      return;
    }
    if (a < 0xD800) { s.wires = v, s.wired = s.clock, sound(a & 31, v); return; }
    if (a < 0xDC00) { s.color[a & 0x3FF] = v & 15; return; }
    if (a < 0xDE00) { ciaOut(a >= 0xDD00, a & 15, v); return; }
    cartOut(a, v);
  }
  // Where nothing is connected the last byte the picture chip has read is found: FF while there is no picture. Many
  // cassettes send the console there on purpose, to wait for their interrupt. Who only looks there wants to see it change,
  // or takes it for a cartridge.
  uint8_t cartIn(uint16_t a) { return uint16_t(s.pc - a + 3) < 7 ? 0xFF : uint8_t((s.clock * 40503u) >> 9); }
  void cartOut(uint16_t a, uint8_t v) {
    switch (cart_.type) {
      case 5: if (a == 0xDE00) s.bank = v & 0x3F; break;                                   // Ocean
      case 15: if ((a & 0xFF00) == 0xDE00) s.bank = a & 0x3F; break;                       // the games console, System 3
      case 19: if (a == 0xDE00) s.bank = v & 0x7F, s.exrom = v & 0x80; break;              // Magic Desk
      case 32: if (a == 0xDE00) s.bank = v & 0x3F; else if (a == 0xDE02) s.game = !(v & 1), s.exrom = !(v & 2); break;  // EasyFlash
      case 21: case 60: if (a == 0xDE00) s.bank = v & 0x3F; break;
      default: break;
    }
  }

  // --- What is heard ---
  // (Its third voice is read by many games as a source of chance.)
  void turnThird() {
    const uint8_t w = s.sid[0x12];
    if (w & 8) s.third = 0, s.noise = 0x7FFFF8, s.noised = 0;
    else s.third += (s.clock - std::min(s.clock, s.thirdAt)) * uint32_t(s.sid[0x0E] | s.sid[0x0F] << 8);
    s.thirdAt = s.clock;
    // (Its noise moves on when bit 19 goes up.)
    const uint64_t turns = (s.third + 0x80000) >> 20;
    for (uint64_t n = std::min<uint64_t>(turns - std::min(turns, s.noised), 200000); n; --n) s.noise = (s.noise << 1 | ((s.noise >> 22 ^ s.noise >> 17) & 1)) & 0x7FFFFF;
    s.noised = turns;
  }
  uint8_t third() {
    turnThird();
    const uint32_t at = uint32_t(s.third) & 0xFFFFFF;
    const uint8_t w = s.sid[0x12];
    if (w & 0x80) {
      const uint32_t n = s.noise;
      return uint8_t((n >> 13 & 0x80) | (n >> 12 & 0x40) | (n >> 9 & 0x20) | (n >> 7 & 0x10) | (n >> 6 & 8) | (n >> 3 & 4) | (n >> 1 & 2) | (n << 0 & 1));
    }
    const uint8_t high = uint8_t(at >> 16);
    if (w & 0x20) return high;
    if (w & 0x10) return uint8_t(high & 0x80 ? ~(high << 1) : high << 1);
    return w & 0x40 ? ((at >> 12 & 0xFFF) >= uint32_t(s.sid[0x10] | (s.sid[0x11] & 15) << 8) ? 0xFF : 0) : 0;
  }
  void sound(uint8_t r, uint8_t v) {
    if (r > 0x18) return;
    if (!loading_) writes_.push_back({s.clock, r, v});
    static const bool each = std::getenv("SIDEACH") != nullptr;
    if (each && !loading_) std::fprintf(stderr, "W %.4f %02X=%02X pc %04X\n", double(s.clock) / clocksASecond(), r, v, s.pc);
    if ((r == 4 || r == 11 || r == 18) && (v & 1) && !(s.sid[r] & 1)) s.fresh |= uint8_t(1 << r / 7), ++s.gates;
    if (r == 0x0E || r == 0x0F || r == 0x12) turnThird();
    s.sid[r] = v;
    if (r < 0x15) s.dirty = s.clock + 1, s.event = std::min(s.event, s.clock + kQuiet);
  }
  void listen() {
    if (!s.dirty || s.clock < s.dirty + kQuiet - 1) return;
    s.dirty = 0;
    if (loading_) return;
    static const bool say = std::getenv("SIDSAY") != nullptr;
    if (say) {
      std::fprintf(stderr, "SID %.3f", double(s.clock) / clocksASecond());
      for (int i = 0; i < 25; ++i) std::fprintf(stderr, i % 7 ? " %02X" : " | %02X", s.sid[i]);
      std::fprintf(stderr, " fresh %d\n", s.fresh);
    }
    for (int c = 0; c < 3; ++c) {
      const uint8_t* r = s.sid + c * 7;
      const uint8_t w = r[4];
      const double hertz = (r[0] | r[1] << 8) * clocksASecond() / 16777216.0;
      const bool heard = (w & 1) && (w & 0xF0) && !(w & 8) && hertz > 8 && (r[5] || r[6]);
      if (s.fresh >> c & 1) s.was[c] = 0;
      voice(c, heard ? 15 : 0, w & 0x80 ? 0x8000 | (halfTones(hertz) & 0x7F80) : halfTones(hertz));
    }
    s.fresh = 0;
  }

  // Somebody sits there who wants to play: the fire button, the space bar, the function keys, now and then a number.
  void key(int column, int row) { s.keys[column] |= uint8_t(1 << row); }
  void press() {
    std::memset(s.keys, 0, sizeof s.keys), s.stick[0] = s.stick[1] = 0;
    if (s.asking) {
      const uint32_t t = s.frame - s.asking + 1;
      if (t % 40 < 8) switch (t / 40 % 9) {
        case 0: s.stick[1] = 0x10; break;
        case 1: key(7, 4); break;
        case 2: key(0, 1); break;
        case 3: key(7, 0); break;
        case 4: key(0, 4); break;
        case 5: s.stick[0] = 0x10; break;
        case 6: key(0, 3); break;
        case 7: key(3, 1); break;                 // Y
        default: key(4, 7); break;                // N
      }
      return;
    }
    if (loading_ || onward_ || s.frame < 400) return;
    const uint32_t turn = (s.frame - 400) / 150, at = (s.frame - 400) % 150;
    if (at >= 8) return;
    const uint32_t l = hands_ ? lot(turn, hands_) % 10 : turn % 10;
    switch (l) {
      case 0: case 3: case 6: s.stick[1] = 0x10; break;
      case 1: case 7: key(7, 4); break;           // space
      case 2: key(0, 4); break;                   // F1
      case 4: s.stick[0] = 0x10; break;
      case 5: key(7, 0); break;                   // 1
      case 8: key(0, 1); break;                   // return
      default: key(0, 3); break;                  // F7
    }
  }
};

}  // namespace

std::array<std::vector<uint8_t>, 4>& commodoreRoms() {
  static std::array<std::vector<uint8_t>, 4> roms;
  return roms;
}

std::unique_ptr<ChipMachine> commodore64(std::shared_ptr<const std::vector<uint8_t>> file, bool usa, bool onward) {
  if (!file) return nullptr;
  if (const char* kind = std::getenv("C64KIND")) usa = *kind == 'u';
  auto m = std::make_unique<C64>(std::move(file), usa, onward);
  return m->good() ? std::move(m) : nullptr;
}

}  // namespace gamemusic
