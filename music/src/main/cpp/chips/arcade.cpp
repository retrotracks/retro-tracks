// Arcade boards whose sound part is a Z80 with chips from a shelf: one machine, told by a list (boardlist.h) what lies
// where. The lists and what the chips' helpers do are after MAME's descriptions of the boards (BSD-3-Clause).
#include "boardcore.h"
#include "boardlist.h"

#include <map>

namespace gamemusic {
namespace {

// What the program can feel of a chip, and what stands in it.
struct ChipState {
  union {
    Ym2610 opnb;
    uint8_t r[3][256];
  };
  uint16_t wide[256];    // QSound's
  uint8_t address[2];
  uint8_t keys[9];
  uint64_t pending[16];  // a key was pressed; its pitch may still come
  uint8_t half[2];
  Timers timers;
  Squares squares;
  uint64_t until[8];
  Long recording[8];
  uint8_t pin, busy, bank;
  // SN76489
  uint16_t tone[4];
  uint8_t volume[4], reg;
  // uPD7759, fed by the program a byte at a time; samples the program fetches itself
  bool begun;
  uint8_t state, last, header, valid;
  uint16_t nibbles, sum;
  uint32_t at;
  double next;
};
struct ArcadeChips { ChipState at[kSlots]; };

class Arcade final : public Z80Board<Arcade, ArcadeChips> {
public:
  using Opnb = OpnB<Arcade>;

  Arcade(std::shared_ptr<const std::vector<uint8_t>> image, const Layout& layout) : Z80Board(std::move(image), layout.clock), l_(layout), read_(0x10101), write_(0x10101) {
    // Which rule each place follows (ports behind the memory).
    for (size_t i = 0; i < l_.rules.size(); ++i) {
      const Rule& r = l_.rules[i];
      if (r.what == What::NmiOn || r.what == What::NmiMask) masked_ = true;
      if (i && l_.rules[i - 1].more) continue;
      const uint32_t base = r.space & 8 ? 0x10100 : r.space & 4 ? 0x10000 : 0, end = r.space & 8 ? 1 : r.space & 4 ? 0x100 : 0x10000;
      for (uint32_t a = 0; a < end; ++a) {
        const uint32_t p = a & ~uint32_t(r.mirror);
        if (p < r.low || p > r.high) continue;
        if (r.space & 1) read_[base + a] = uint8_t(i + 1);
        if (r.space & 2) write_[base + a] = uint8_t(i + 1);
      }
      if (r.what == What::Latch && r.at == 1) two_ = true;
      if (r.what == What::Latch || r.what == What::LatchTake) latched_ = true;
    }
    int next = 0;
    for (size_t i = 0; i < l_.slots.size(); ++i) {
      if (next == 7) ++next;  // (seven are all the samples)
      voice_[i] = next, next += voicesOf(l_.slots[i].type);
      if (voice_[i] < 7 && next > 7) voice_[i] = 8, next = 8 + voicesOf(l_.slots[i].type);
      if (l_.slots[i].portA == 1 || l_.slots[i].portB == 1) latched_ = true;
      if (l_.slots[i].type == Chip::Rf5c) waves_.resize(0x10000);
    }
  }

  // --- For the search ---
  void begin() {
    s.syt[4] = 0, s.sytOn = !masked_;
    if (order_() == Order::Shared) ram[0x00F] = 0xFF, ram[0xFFD] = 0x88, ram[0xFFE] = 0xFF;
    s.latch = idle();
    for (size_t i = 0; i < l_.slots.size(); ++i) {
      ChipState& c = chips.at[i];
      for (int k = 0; k < 4; ++k) c.volume[k] = 15;
      if (l_.slots[i].type == Chip::Oki) c.pin = l_.slots[i].flags & 1;
      if (l_.slots[i].type == Chip::Ay || l_.slots[i].type == Chip::Opn) c.r[0][7] = 0xFF;
    }
    std::fill(waves_.begin(), waves_.end(), uint8_t(0xFF));
  }
  void keep(std::vector<uint8_t>& state) const override {
    Z80Board::keep(state);
    state.insert(state.end(), waves_.begin(), waves_.end());
  }
  void back(const std::vector<uint8_t>& state) override {
    if (state.size() < waves_.size()) return;
    std::copy(state.end() - long(waves_.size()), state.end(), waves_.begin());
    Z80Board::back(waves_.empty() ? state : std::vector<uint8_t>(state.begin(), state.end() - long(waves_.size())));
  }
  int openings() const override { return l_.order == Order::Syt ? 3 : l_.order == Order::Any ? 4 : 1; }
  bool mailbox(Mailbox& box) const override {
    if (s.clock < uint64_t(clock_)) return false;
    box.place = 0x10000, box.list = 0;
    box.voices.assign(256, 1);
    if (order_() == Order::Poll) box.voices[idle()] = 0;
    return true;
  }
  void order(uint32_t place, int number) override {
    s.page = uint8_t(place >> 8), s.after = false;
    // (Where there is no second byte for the page, it is a number of its own, given just before.)
    if ((s.page || (place & 0x20000)) && !two_ && l_.order != Order::Shared && l_.order != Order::Seibu && !(l_.order == Order::Syt && opening_ == 2)) s.after = true, s.afterAt = s.clock + uint64_t(clock_ / 20), s.afterWhat = uint8_t(number), number = s.page;
    send(uint8_t(number));
  }

  // --- For the processor ---
  uint32_t placeOf(uint16_t a) const {
    const uint8_t n = read_[a];
    if (!n) return ~1u;
    const Rule& r = l_.rules[n - 1];
    const uint32_t off = (a & ~uint32_t(r.mirror)) - r.low;
    if (r.what == What::Rom) return r.at + off;
    if (r.what == What::Bank) return inBank(r.slot, off);
    return r.what == What::Ram ? ~0u : ~1u;
  }
  uint8_t get(uint16_t a) { return read_[a] ? read(l_.rules[read_[a] - 1], a) : 0xFF; }
  void put(uint16_t a, uint8_t v) { if (write_[a]) writeAll(write_[a] - 1, a, v); }
  void writeAll(int i, uint32_t a, uint8_t v) {
    do write(l_.rules[size_t(i)], a, v);
    while (l_.rules[size_t(i++)].more);
  }
  uint8_t in(uint8_t port, uint8_t) { return read_[0x10000 + port] ? read(l_.rules[read_[0x10000 + port] - 1], port) : 0xFF; }
  void out(uint8_t port, uint8_t v) { if (write_[0x10000 + port]) writeAll(write_[0x10000 + port] - 1, port, v); }
  uint8_t instruction(uint16_t a) { return part_[7].size && a < part_[7].size ? part_[7].at[a] : get(a); }

  bool chipsCall() const {
    for (size_t i = 0; i < l_.slots.size(); ++i) {
      const Chip t = l_.slots[i].type;
      if (t == Chip::Opnb ? chips.at[i].opnb.timers.flags : (hasTimers(t) || t == Chip::K54539) && chips.at[i].timers.flags) return true;
    }
    return false;
  }
  bool line() const {
    if (l_.order == Order::Seibu) return (chipsCall() && !(s.state & 4)) || (s.state & 3) == 1;
    if (l_.order == Order::Snk) return s.state & 0x0B;
    return (order_() == Order::Irq && s.waiting) || s.called || (l_.chips == 1 && chipsCall());
  }
  // It was taken: where it goes.
  uint16_t vector() {
    if (l_.order == Order::Seibu) {
      if ((s.state & 3) == 1) { s.state = uint8_t((s.state & ~1) | 2); return s.im == 1 ? 0x38 : 0x18; }
      s.state |= 4;
      return s.im == 1 ? 0x38 : 0x10;
    }
    const bool order = order_() == Order::Irq && s.waiting, chip = l_.chips == 1 && chipsCall();
    s.called = false;
    if (order && (!chip || !l_.vectors[1] || l_.vectors[1] == 0x18)) s.waiting = false;
    if (s.im == 2) return uint16_t(get(uint16_t(s.i << 8 | 0xFF)) | get(uint16_t((s.i << 8 | 0xFF) + 1)) << 8);
    if (s.im == 1 || !l_.vectors[1]) return 0x38;
    return order ? l_.vectors[1] : chip ? l_.vectors[0] : 0x38;
  }
  void pass() {
    const uint64_t now = s.clock;
    for (int i = 0; i < 2; ++i) {
      if (l_.ticks[i].hertz <= 0) continue;
      if (double(now) < s.tick[i]) continue;
      s.tick[i] = std::max(s.tick[i], double(now) - clock_) + clock_ / l_.ticks[i].hertz;
      if (!l_.ticks[i].nmi) s.called = true;
      else if (s.sytOn || order_() == Order::Syt) s.nmi = true;
    }
    if (s.armed && now >= s.armed) s.armed = 0, s.nmi = true;
    for (size_t i = 0; i < l_.slots.size(); ++i) passOf(i);
    if (l_.order == Order::Snk) {
      int n = 0;
      for (size_t i = 0; i < l_.slots.size(); ++i) {
        if (!hasTimers(l_.slots[i].type)) continue;
        const uint8_t bit = uint8_t(1 << std::min(n++, 1)), calls = chips.at[i].timers.flags ? bit : 0;
        s.state |= uint8_t(calls & ~s.said), s.said = uint8_t((s.said & ~bit) | calls);
      }
    }
    if (l_.chips == 2) {
      const bool calls = chipsCall();
      if (calls && !s.nmiOn && s.sytOn) s.nmi = true;
      s.nmiOn = calls;
    }
    // Taito's program plays nothing before it was told 239; Capcom's waits until the game has seen that it runs.
    if (l_.order == Order::Syt && opening_ == 1 && !s.said && now >= uint64_t(clock_ / 2)) s.said = 1, send(0xEF);
    if (l_.order == Order::Shared && ram[0xFFF] == 0x77 && now >= uint64_t(clock_ / 20)) ram[0xFFF] = 0xFF;
    if (s.after && now >= s.afterAt) s.after = false, send(s.afterWhat);
    // (An order lies there for a while, then nothing does.)
    if (order_() == Order::Poll && s.latch != idle() && now >= s.given + uint64_t(clock_ / 30)) s.latch = idle();
  }
  void logged(uint16_t where, uint8_t v) { wrote(where, v); }
  void noted(int voice, uint16_t p) { tell(voice, p); }

  // --- The song's file ---
  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    for (size_t i = 0; i < l_.slots.size(); ++i) standingOf(i, out);
    for (size_t a = 0; a < waves_.size(); ++a) {
      if (!(a & 0xFFF)) out.push_back({0, uint16_t(0x8000 | code(5) | 0xFFF), uint8_t(a >> 12)});
      out.push_back({0, uint16_t(0x8000 | code(5) | (a & 0xFFF)), waves_[a]});
    }
    return out;
  }
  void heard(const ChipWrite&) override {}
  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const override {
    Talk talk;
    bool first = true;
    size_t wave = 0;
    auto each = [&](const ChipWrite& w, std::vector<uint8_t>& out) {
      if (first) first = false, samples(standing, writes, talk, out);
      const int i = int((w.where >> 12) & 7) - 1;
      if (i == 5 && !waves_.empty()) {
        if (!(w.where & 0x8000)) {
          out.insert(out.end(), {0xC1, uint8_t(w.where), uint8_t((w.where >> 8) & 15), w.value});
          return true;
        }
        // (All of its memory at once.)
        if (wave == 0) {
          out.insert(out.end(), {0x67, 0x66, 0xC0});
          put32(out, uint32_t(waves_.size()) + 2), out.push_back(0), out.push_back(0);
        }
        if ((wave++ & 0x1000) == 0 && wave % 0x1001 == 1) return true;
        out.push_back(w.value);
        return true;
      }
      if (i >= 0 && size_t(i) < l_.slots.size()) say(size_t(i), uint16_t(w.where & 0xFFF), w.value, talk, out);
      return true;
    };
    std::vector<ChipWrite> plain;
    if (!waves_.empty()) {
      // (Without the marks between its pages.)
      for (const ChipWrite& w : standing) if ((w.where & 0x7FFF) != (code(5) | 0xFFF)) plain.push_back(w);
    }
    std::vector<uint8_t> out = vgmOf(standing, writes, from, until, loop, clock_, 0x30, 0, 0, each);
    std::vector<uint8_t> extra, volumes;
    auto set = [&](size_t p, uint32_t v) { for (int k = 0; k < 4; ++k) out[p + size_t(k)] = uint8_t(v >> (8 * k)); };
    for (size_t i = 0; i < l_.slots.size(); ++i) {
      const As as = asOf(i);
      const Chip t = as.type;
      const size_t at = headOf(t);
      const uint32_t was = le32(out.data() + at), clock = uint32_t(as.clock) | (t == Chip::Oki && (l_.slots[i].flags & 1) ? 0x80000000u : t == Chip::Upd && (l_.slots[i].flags & 1) ? 0x80000000u : 0);
      if (!as.second) set(at, clock);
      else set(at, was | 0x40000000), extra.push_back(uint8_t(0x80 | numberOf(t))), put32(extra, clock);
      if (t == Chip::SegaPcm) set(0x3C, (l_.slots[i].flags & 8 ? 0x00F80000u : 0x00700000u) | (l_.slots[i].flags & 7) | 8);
      if (l_.slots[i].volume) volumes.insert(volumes.end(), {uint8_t(numberOf(t)), uint8_t(as.second), uint8_t(l_.slots[i].volume), uint8_t(l_.slots[i].volume >> 8)});
      if (t == Chip::Psg) out[0x28] = 9, out[0x2A] = 16;
      if (t == Chip::Ay) out[0x78] = l_.slots[i].flags & 1 ? 0x10 : 0, out[0x79] = 1;
    }
    if (!extra.empty() || !volumes.empty()) {
      // The second chip's own speed and how loud each is, in the file's further head behind the end.
      const uint32_t at = uint32_t(out.size());
      for (int k = 0; k < 4; ++k) out[0xBC + size_t(k)] = uint8_t((at - 0xBC) >> (8 * k));
      put32(out, 12), put32(out, extra.empty() ? 0 : 8), put32(out, volumes.empty() ? 0 : extra.empty() ? 4 : uint32_t(5 + extra.size()));
      if (!extra.empty()) out.push_back(uint8_t(extra.size() / 5));
      out.insert(out.end(), extra.begin(), extra.end());
      if (!volumes.empty()) out.push_back(uint8_t(volumes.size() / 4));
      out.insert(out.end(), volumes.begin(), volumes.end());
      const uint32_t end = uint32_t(out.size() - 4);
      for (int k = 0; k < 4; ++k) out[4 + size_t(k)] = uint8_t(end >> (8 * k));
    }
    return out;
  }

private:
  const Layout& l_;
  std::vector<uint8_t> read_, write_;
  std::vector<uint8_t> waves_;  // RF5C68's memory
  int voice_[kSlots + 1] = {};
  bool two_ = false, latched_ = false, masked_ = false;

  // --- Orders ---
  Order order_() const {
    if (l_.order != Order::Any) return l_.order;
    return opening_ == 0 ? Order::Irq : opening_ == 1 ? Order::Nmi : Order::Poll;
  }
  uint8_t idle() const { return l_.order == Order::Poll || (l_.order == Order::Any && opening_ == 3) ? 0xFF : 0; }  // (Any: IRQ, NMI, nothing with 0 or 255 lying there)
  void send(uint8_t number) {
    s.given = s.clock;
    switch (order_()) {
      case Order::Shared:
        std::memset(ram, 0, 15);
        ram[0] = s.page, ram[1] = number, ram[15] = 0;
        break;
      case Order::Syt:
        // (Or the page in the first pair and the number in the second.)
        if (opening_ == 2) s.syt[0] = s.page & 15, s.syt[1] = s.page >> 4, s.syt[2] = number & 15, s.syt[3] = number >> 4, s.syt[4] |= 3;
        else s.syt[0] = number & 15, s.syt[1] = number >> 4, s.syt[4] |= 1;
        if (s.sytOn) s.nmi = true;
        break;
      case Order::Seibu: s.latch = number, s.state |= 1; break;
      case Order::Snk: s.latch = number, s.state |= 0x0C; break;
      case Order::Nmi: s.latch = number, s.waiting = true, s.nmi = s.nmi || s.sytOn; break;
      default: s.latch = number, s.waiting = true; break;
    }
  }

  // --- The program reads and writes ---
  uint32_t inBank(int bank, uint32_t off) const {
    const BankPlace& b = l_.banks[size_t(bank)];
    const uint32_t count = b.count ? b.count : b.step && part_[0].size > b.at ? uint32_t((part_[0].size - b.at + b.step - 1) / b.step) : 1;
    return b.at + s.bank[bank] % count * b.step + off;
  }
  // Konami's counters, which their programs keep the time by.
  uint8_t counter(int which) const {
    static const uint8_t steps[2][10] = {{0x00, 0x10, 0x20, 0x30, 0x40, 0x90, 0xA0, 0xB0, 0xA0, 0xD0}, {0x00, 0x10, 0x08, 0x18, 0x40, 0x90, 0x88, 0x98, 0x88, 0xD0}};
    return steps[which][s.clock / 512 % 10];
  }
  uint8_t portOf(int what) {
    if (what == 1) { s.waiting = false; return s.latch; }
    return what == 2 ? counter(0) : what == 3 ? counter(1) : 0xFF;
  }
  uint8_t read(const Rule& x, uint32_t a) {
    const uint32_t off = (a & ~uint32_t(x.mirror)) - x.low;
    switch (x.what) {
      case What::Rom: return x.at + off < part_[0].size ? part_[0].at[x.at + off] : 0xFF;
      case What::Bank: return program(inBank(x.slot, off));
      case What::Ram: return ram[(x.at + off) & 0x3FFF];
      case What::Latch:
        s.waiting = false;
        return x.at ? s.page : s.latch;
      case What::LatchTake: {  // (emptied by being read)
        const uint8_t v = s.latch;
        s.waiting = false, s.latch = 0;
        return v;
      }
      case What::LatchState: return s.waiting ? uint8_t(x.at) : uint8_t(x.at >> 8);
      case What::LatchDone: case What::LatchClear: s.waiting = false; return 0;
      case What::SytData: {
        const uint8_t mode = s.syt[5], v = mode < 4 ? s.syt[mode] : mode == 4 ? s.syt[4] : 0;
        if (mode == 1) s.syt[4] &= uint8_t(~1);
        if (mode == 3) s.syt[4] &= uint8_t(~2);
        if (mode < 4) ++s.syt[5];
        return v;
      }
      case What::Chip: case What::ChipReversed: case What::ChipValue: case What::ChipNumber: return status(x.slot, off + x.at, x.what);
      case What::KonamiAy: {
        uint8_t v = 0xFF;
        if (a & 0x20) v &= ay(x.slot + 1u);
        if (a & 0x80) v &= ay(x.slot);
        return v;
      }
      case What::SampleRead: {
        const Part& p = part_[l_.slots[x.slot].part];
        return p.size ? p.at[chips.at[x.slot].at % p.size] : 0;
      }
      case What::WaveMemory: return waves_[(size_t(chips.at[x.slot].bank & 15) << 12 | (off & 0xFFF)) & 0xFFFF];
      case What::Value: return uint8_t(x.at);
      case What::Counter: return uint8_t(s.clock / x.at) & x.mask;
      case What::SnkState: return s.state;
      case What::NmiOn: case What::NmiOff: case What::SeibuDone: case What::SnkDone: case What::SayHeld: write(x, a, 0xFF); return 0xFF;
      case What::Nothing: return 0xFF;
      default: return 0;
    }
  }
  uint8_t ay(size_t slot) {
    const ChipState& c = chips.at[slot];
    const uint8_t reg = c.address[0] & 15;
    if (reg == 14) return portOf(l_.slots[slot].portA);
    if (reg == 15) return portOf(l_.slots[slot].portB);
    return c.r[0][reg];
  }
  void write(const Rule& x, uint32_t a, uint8_t v) {
    const uint32_t off = (a & ~uint32_t(x.mirror)) - x.low;
    ChipState& c = chips.at[x.slot < kSlots ? x.slot : 0];
    switch (x.what) {
      case What::Ram: ram[(x.at + off) & 0x3FFF] = v; break;
      case What::SetBank: s.bank[x.slot & 3] = uint8_t((v & x.mask) >> x.shift); break;
      case What::SytPort: s.syt[5] = v & 15; break;
      case What::SytData:
        if (s.syt[5] == 5) s.sytOn = false;
        else if (s.syt[5] == 6) s.sytOn = true, s.nmi = s.nmi || (s.syt[4] & 3);
        else if (s.syt[5] < 4) ++s.syt[5];
        break;
      case What::LatchDone: s.waiting = false; break;
      case What::NmiArm: {
        const double beat = 64 * clock_ / l_.slots[x.slot].clock;
        // (Not before the program has come to the HALT behind this: it would wait there for ever. The clock is still that of
        // the writing instruction's beginning, 13 long, and HALT takes 4.)
        s.armed = uint64_t(std::ceil(double(s.clock + 20) / beat) * beat) + 1;
        break;
      }
      case What::LatchClear: s.waiting = false, s.latch = 0; break;
      case What::OkiPin: c.pin = (v & x.mask) != 0, logged(uint16_t(code(x.slot) | 0x0C), c.pin); break;
      case What::OkiBank: c.bank = uint8_t((v & x.mask) >> x.shift), logged(uint16_t(code(x.slot) | 0x0F), c.bank); break;
      case What::Chip: case What::ChipReversed: case What::ChipNumber: case What::ChipValue: into(x.slot, off + x.at, v, x.what); break;
      case What::KonamiAy:
        if (a & 0x10) into(x.slot + 1u, 0, v, What::Chip);
        else if (a & 0x20) into(x.slot + 1u, 1, v, What::Chip);
        if (a & 0x40) into(x.slot, 0, v, What::Chip);
        else if (a & 0x80) into(x.slot, 1, v, What::Chip);
        break;
      case What::UpdControl:
        updStart(x.slot, c, (v & 0x80) != 0), updReset(x.slot, c, (v & 0x40) != 0);
        // Which of its sample chips is seen where the program reads.
        if (x.at == 0) s.bank[0] = uint8_t((!(v & 0x20) ? 12 : !(v & 0x10) ? 8 : !(v & 8) ? 4 : 0) + (v & 3));
        else if (x.at == 1) s.bank[0] = v & 15;
        else s.bank[0] = uint8_t((v & 7) | (v & 0x10) >> 1 | (v & 8) << 1);
        break;
      case What::UpdStart: updStart(x.slot, c, ((v & x.mask) != 0) != bool(x.at)); break;
      case What::UpdReset: updReset(x.slot, c, ((v & x.mask) != 0) != bool(x.at)); break;
      case What::SampleFrom: {
        const uint32_t was = c.at >> x.at;
        c.at = (off & 1 ? (was & 0xFF) | uint32_t(v) << 8 : (was & 0xFF00) | v) << x.at;
        break;
      }
      case What::SampleSay: say_(x.slot, c, v), ++c.at; break;
      case What::NmiMask:
        if (((v & x.mask) != 0) == bool(x.at)) { s.sytOn = false; break; }
        [[fallthrough]];
      case What::NmiOn:
        if (!s.sytOn) s.nmi = s.nmi || (order_() == Order::Nmi && s.waiting);
        s.sytOn = true;
        break;
      case What::NmiOff: s.sytOn = false; break;
      case What::Hold: s.held = v; break;
      case What::SayHeld: into(x.slot, 0, s.held, What::Chip); break;
      case What::Put: into(x.slot, x.at, uint8_t((v & x.mask) >> x.shift), What::Chip); break;
      case What::UpdPlay: updByte(x.slot, c, v), updStart(x.slot, c, true), updStart(x.slot, c, false), updStart(x.slot, c, true); break;
      case What::SeibuDone: s.state &= uint8_t(x.at == 0x18 ? ~2 : ~4); break;
      case What::SnkDone:
        if (!(v & 0x10)) s.state &= uint8_t(~1);
        if (!(v & 0x20)) s.state &= uint8_t(~2);
        if (!(v & 0x40)) s.state &= uint8_t(~4);
        if (!(v & 0x80)) s.state &= uint8_t(~8);
        break;
      case What::WaveMemory: waves_[(size_t(c.bank & 15) << 12 | (off & 0xFFF)) & 0xFFFF] = v, logged(uint16_t(code(5) | (off & 0xFFF)), v); break;
      default: break;
    }
  }

  // --- Chips ---
  static bool hasTimers(Chip t) { return t == Chip::Opm || t == Chip::Opn || t == Chip::Opn2 || t == Chip::Opl || t == Chip::Opl2 || t == Chip::Msx; }
  static bool opl(Chip t) { return t == Chip::Opl || t == Chip::Opl2 || t == Chip::Msx; }
  static int voicesOf(Chip t) {
    switch (t) {
      case Chip::Opm: case Chip::K54539: return 8;
      case Chip::Opn: case Chip::Opn2: return 7;
      case Chip::Opl: case Chip::Opl2: case Chip::Msx: case Chip::Opll: return 9;
      case Chip::Opnb: case Chip::QSound: return 16;
      case Chip::Psg: case Chip::Ay: return 3;
      case Chip::K7232: return 2;
      case Chip::K53260: return 4;
      default: return 0;
    }
  }
  uint16_t code(size_t slot) const { return uint16_t((slot + 1) << 12); }
  int voice(size_t slot, int v) const { return std::min(voice_[slot] + v + (voice_[slot] < 7 && voice_[slot] + v >= 7 ? 1 : 0), 30); }
  double sampleOf(size_t slot) const {
    const Chip t = l_.slots[slot].type;
    return (t == Chip::Opm ? 64 : t == Chip::Opn || opl(t) ? 72 : 144) * clock_ / l_.slots[slot].clock;
  }
  uint8_t status(size_t slot, uint32_t a, What how) {
    ChipState& c = chips.at[slot];
    const bool value = how == What::ChipValue || (how == What::Chip && (a & 1));
    switch (l_.slots[slot].type) {
      case Chip::Opm: case Chip::Opn2: return c.timers.flags;
      case Chip::Opn:
        if (!value) return c.timers.flags;
        return c.address[0] == 14 ? portOf(l_.slots[slot].portA) : c.address[0] == 15 ? portOf(l_.slots[slot].portB) : c.address[0] < 16 ? c.r[0][c.address[0]] : 0;
      case Chip::Ay: return ay(slot);
      case Chip::Opl: case Chip::Opl2: case Chip::Msx: {
        const uint8_t f = uint8_t((c.timers.flags & 1 ? 0x40 : 0) | (c.timers.flags & 2 ? 0x20 : 0) | (l_.slots[slot].type == Chip::Msx && s.clock >= c.until[0] ? 0x10 : 0));
        return uint8_t(f | (f & 0x60 ? 0x80 : 0));
      }
      case Chip::Opnb: return (a & 3) == 2 ? c.opnb.ended : (a & 3) == 0 ? c.opnb.timers.flags : 0;
      case Chip::Oki: {
        uint8_t v = 0xF0;
        for (int i = 0; i < 4; ++i) if (c.until[i] > s.clock) v |= uint8_t(1 << i);
        return v;
      }
      case Chip::QSound: return 0x80;
      case Chip::SegaPcm: return c.r[0][a & 0xFF];
      case Chip::Upd: return c.state ? 0 : 0x80;
      case Chip::K7232: if (a == 5 || a == 11) k7232(slot, c, a, 0); return 0;
      case Chip::K53260:
        if (a < 2) { s.waiting = false; return a ? s.page : s.latch; }
        if (a == 0x29) { uint8_t v = 0; for (int i = 0; i < 4; ++i) if (c.until[i] > s.clock) v |= uint8_t(1 << i); return v; }
        // (A program looks through its samples: the first voice's place, one byte on with each look.)
        if (a == 0x2E && (c.r[0][0x2F] & 1)) {
          const Part& p = samplesOf(slot);
          const uint32_t at = (uint32_t(c.r[0][14]) << 16 | uint32_t(c.r[0][13]) << 8 | c.r[0][12]) + (c.at++ & 0xFFFF);
          return at < p.size ? p.at[at] : 0;
        }
        return 0;
      case Chip::K54539:
        if (a == 0x22C) { uint8_t v = 0; for (int i = 0; i < 8; ++i) if (c.until[i] > s.clock) v |= uint8_t(1 << i); return v; }
        return a < 0x230 ? c.r[a >> 8][a & 0xFF] : 0;
      default: return 0;
    }
  }
  void into(size_t slot, uint32_t a, uint8_t v, What how) {
    ChipState& c = chips.at[slot];
    const double clock = l_.slots[slot].clock;
    const bool value = how == What::ChipValue || (how == What::Chip && (a & 1)) || (how == What::ChipReversed && !(a & 1));
    switch (l_.slots[slot].type) {
      case Chip::Opm:
        if (value) opm(slot, c, c.address[0], v);
        else c.address[0] = v;
        break;
      case Chip::Opn: case Chip::Opn2: {
        const int port = l_.slots[slot].type == Chip::Opn2 ? (a >> 1) & 1 : 0;
        if (value) opn(slot, c, port, c.address[port], v);
        else c.address[port] = v;
        break;
      }
      case Chip::Opl: case Chip::Opl2: case Chip::Msx:
        if (value) oplInto(slot, c, c.address[0], v);
        else c.address[0] = v;
        break;
      case Chip::Opll:
        if (value) opll(slot, c, c.address[0] & 0x3F, v);
        else c.address[0] = v;
        break;
      case Chip::Ay:
        if (value) {
          const uint8_t reg = c.address[0] & 15;
          c.r[0][reg] = v;
          if (reg < 14) logged(uint16_t(code(slot) | reg), v), c.squares.dirty = s.clock + 1;
          else if (reg == 14 && l_.slots[slot].bank) s.bank[(l_.slots[slot].bank - 1) & 3] = v & l_.slots[slot].mask;
        } else c.address[0] = v;
        break;
      case Chip::Opnb:
        if (a & 1) Opnb::write(*this, c.opnb, (a >> 1) & 1, c.address[(a >> 1) & 1], v, clock, sampleOf(slot), code(slot));
        else c.address[(a >> 1) & 1] = v;
        break;
      case Chip::Oki: oki(slot, c, v); break;
      case Chip::Upd: updByte(slot, c, v); break;
      case Chip::SegaPcm: pcm(slot, c, uint8_t(a), v); break;
      case Chip::QSound:
        if ((a & 3) == 2) qsound(slot, c, v, uint16_t(c.half[0] << 8 | c.half[1]));
        else if ((a & 3) < 2) c.half[a & 1] = v;
        break;
      case Chip::Psg: psg(slot, c, v); break;
      case Chip::Rf5c: rf5c(slot, c, a & 15, v); break;
      case Chip::Dac: say_(slot, c, v); break;
      case Chip::K7232: k7232(slot, c, a & 31, v); break;
      case Chip::K53260: k53260(slot, c, a & 0x3F, v); break;
      case Chip::K54539: k54539(slot, c, a & 0x3FF, v); break;
      default: break;
    }
  }

  // YM2151: eight voices.
  void opm(size_t slot, ChipState& c, uint8_t reg, uint8_t v) {
    c.r[0][reg] = v;
    logged(uint16_t(code(slot) | reg), v);
    switch (reg) {
      case 0x08: {
        const int ch = v & 7;
        const uint8_t on = (v >> 3) & 15;
        if (on && !c.keys[ch]) c.pending[ch] = s.clock + uint64_t(clock_ * 0.0008);
        c.keys[ch] = on;
        break;
      }
      case 0x10: c.timers.high = v; break;
      case 0x11: c.timers.low = v; break;
      case 0x12: c.timers.b = v; break;
      case 0x14: c.timers.set(s.clock, v, sampleOf(slot)); break;
      case 0x1B: if (write_[0x10100]) writeAll(write_[0x10100] - 1, 0, v >> 6); break;
      default: break;
    }
  }
  double opmPitch(const ChipState& c, int ch, double clock) const {
    static const int notes[16] = {0, 1, 2, 3, 3, 4, 5, 6, 6, 7, 8, 9, 9, 10, 11, 12};
    const uint8_t kc = c.r[0][0x28 + ch];
    return ((kc >> 4) & 7) * 12 + notes[kc & 15] + 13 + (c.r[0][0x30 + ch] >> 2) / 64.0 + 12 * std::log2(clock / 3579545);
  }
  // YM2203, YM2612 / YM3438: three voices and three squares, or six voices and a sample's.
  void opn(size_t slot, ChipState& c, int port, uint8_t reg, uint8_t v) {
    c.r[port][reg] = v;
    const bool six = l_.slots[slot].type == Chip::Opn2;
    if (!six && (reg == 14 || reg == 15)) {
      if (reg == 14 && l_.slots[slot].bank) s.bank[(l_.slots[slot].bank - 1) & 3] = v & l_.slots[slot].mask;
      return;
    }
    logged(uint16_t(code(slot) | port << 8 | reg), v);
    if (port) return;
    if (reg < 0x10 && !six) c.squares.dirty = s.clock + 1;
    else if (reg == 0x24) c.timers.high = v;
    else if (reg == 0x25) c.timers.low = v;
    else if (reg == 0x26) c.timers.b = v;
    else if (reg == 0x27) c.timers.set(s.clock, v, sampleOf(slot));
    else if (reg == 0x28 && (v & 3) != 3 && (six || !(v & 4))) {
      const int ch = (v & 4 ? 3 : 0) + (v & 3);
      const uint8_t on = v >> 4;
      if (on && !c.keys[ch]) c.pending[ch] = s.clock + uint64_t(clock_ * 0.0008);
      c.keys[ch] = on;
    }
  }
  double opnHertz(size_t slot, const ChipState& c, int ch) const {
    const uint8_t* bank = c.r[ch / 3];
    const int high = bank[0xA4 + ch % 3], fnum = (high & 7) << 8 | bank[0xA0 + ch % 3], block = (high >> 3) & 7;
    const double rate = l_.slots[slot].clock / (l_.slots[slot].type == Chip::Opn ? 72 : 144);
    return fnum * std::ldexp(1.0, block - 1) * rate / (1 << 20);
  }
  // YM3526, YM3812, Y8950: nine voices, or six and five drums.
  double oplPeriod(size_t slot, const ChipState& c, int i) const { return (i ? (256 - c.timers.b) * 16 : (256 - c.timers.high) * 4) * sampleOf(slot); }
  void oplInto(size_t slot, ChipState& c, uint8_t reg, uint8_t v) {
    c.r[0][reg] = v;
    logged(uint16_t(code(slot) | reg), v);
    if (reg == 2) c.timers.high = v;
    else if (reg == 3) c.timers.b = v;
    else if (reg == 4) {
      if (v & 0x80) { c.timers.flags = 0; return; }
      c.timers.flags &= uint8_t(~((v & 0x40 ? 1 : 0) | (v & 0x20 ? 2 : 0)));  // (a timer that may not call has not run out either)
      for (int i = 0; i < 2; ++i) if (((v >> i) & 1) && !((c.timers.control >> i) & 1)) c.timers.end[i] = double(s.clock) + oplPeriod(slot, c, i);
      c.timers.control = v;
    } else if (reg >= 0xB0 && reg < 0xB9) {
      const int ch = reg - 0xB0;
      if ((v & 0x20) && !c.keys[ch]) c.pending[ch] = s.clock + uint64_t(clock_ * 0.0008);
      c.keys[ch] = (v & 0x20) != 0;
    } else if (reg == 0xBD && (v & 0x20)) {
      const uint8_t drums = uint8_t(v & 31 & ~c.half[0]);
      if (drums) noted(7, uint16_t(0x8000 | 0x600 | drums));
      c.half[0] = v & 31;
    } else if (reg == 7 && l_.slots[slot].type == Chip::Msx) {
      if ((v & 0x80) && !(v & 1)) {
        const uint32_t from = uint32_t(c.r[0][9] | c.r[0][10] << 8) << 2, to = (uint32_t(c.r[0][11] | c.r[0][12] << 8) + 1) << 2, delta = std::max(1, c.r[0][16] | c.r[0][17] << 8);
        c.until[0] = s.clock + (to > from ? uint64_t(double(to - from) * 8 * 2 / (l_.slots[slot].clock / 72 * delta / 65536) * clock_ / 8) : 0);
        noted(7, uint16_t(0x8000 | ((from * 7 + (delta >> 6)) & 0x7FFF)));
      } else c.until[0] = 0;
    }
  }
  void opll(size_t slot, ChipState& c, uint8_t reg, uint8_t v) {
    c.r[0][reg] = v;
    logged(uint16_t(code(slot) | reg), v);
    if (reg >= 0x20 && reg < 0x29) {
      const int ch = reg - 0x20;
      if ((v & 0x10) && !c.keys[ch]) c.pending[ch] = s.clock + uint64_t(clock_ * 0.0008);
      c.keys[ch] = (v & 0x10) != 0;
    }
  }
  // OKI6295: four samples at once, whose places stand at the beginning of its memory.
  void oki(size_t slot, ChipState& c, uint8_t v) {
    logged(code(slot), v);
    if (c.busy) {  // (the second byte: on which voices, how loud)
      const uint8_t phrase = c.busy & 0x7F;
      c.busy = 0;
      const auto [from, to] = phraseOf(slot, c.bank, phrase);
      if (to <= from) return;
      const double hertz = l_.slots[slot].clock / (c.pin ? 132 : 165);
      for (int i = 0; i < 4; ++i) {
        if (!((v >> (4 + i)) & 1) || c.until[i] > s.clock) continue;
        c.until[i] = s.clock + uint64_t(double(to - from) * 2 / hertz * clock_);
        c.recording[i].begin(s.clock, c.until[i], uint32_t(c.bank) << 7 | phrase, clock_);
        noted(7, uint16_t(0x8000 | (c.bank & 63) << 8 | phrase));
      }
    } else if (v & 0x80) {
      c.busy = v;
    } else {
      for (int i = 0; i < 4; ++i) if ((v >> (3 + i)) & 1) c.until[i] = 0, c.recording[i].next = 0;
    }
  }
  const Part& samplesOf(size_t slot) const { return part_[l_.slots[slot].part]; }
  uint32_t okiPlace(size_t slot, int bank, uint32_t a) const {
    const Slot& o = l_.slots[slot];
    return a < o.fixed ? a : o.base + uint32_t(bank) * o.step + (a - o.fixed);
  }
  std::pair<uint32_t, uint32_t> phraseOf(size_t slot, int bank, int phrase) const {  // as places in its samples' part
    const Part& p = samplesOf(slot);
    uint8_t h[6];
    for (uint32_t i = 0; i < 6; ++i) {
      const uint32_t at = okiPlace(slot, bank, uint32_t(phrase) * 8 + i);
      if (at >= p.size) return {0, 0};
      h[i] = p.at[at];
    }
    const uint32_t from = uint32_t((h[0] & 3) << 16 | h[1] << 8 | h[2]), to = uint32_t((h[3] & 3) << 16 | h[4] << 8 | h[5]);
    if (to <= from) return {0, 0};
    const uint32_t a = okiPlace(slot, bank, from);
    return a + (to - from) < p.size ? std::pair(a, a + (to - from) + 1) : std::pair(0u, 0u);
  }
  // uPD7759, fed by the program: it asks for each byte with an NMI. Its steps are as MAME has them (Juergen Buchmueller, Mike Balfour, Howie Cohen, Olivier Galibert, Aaron Giles).
  void updStart(size_t slot, ChipState& c, bool on) {
    if (c.half[1] == uint8_t(on)) return;
    c.half[1] = on;
    logged(uint16_t(code(slot) | 1), on);
    if (!(l_.slots[slot].flags & 1)) {
      if (!on && c.half[0]) noted(7, uint16_t(0x8000 | c.last));
      return;
    }
    if (!on && !c.state && c.half[0]) c.state = 1, c.sum = 0, c.begun = false, c.next = double(s.clock) + 70 * clock_ / l_.slots[slot].clock;
  }
  void updReset(size_t slot, ChipState& c, bool on) {
    if (c.half[0] == uint8_t(on)) return;
    c.half[0] = on;
    logged(code(slot), on);
    if (!on) c.state = 0;
  }
  void updByte(size_t slot, ChipState& c, uint8_t v) {
    c.last = v;
    logged(uint16_t(code(slot) | 2), v);
  }
  void updPass(size_t slot, ChipState& c) {
    const double unit = clock_ / l_.slots[slot].clock;
    while (c.state && double(s.clock) >= c.next) {
      auto then = [&](int state, int clocks, bool asks) { c.state = uint8_t(state), c.next += clocks * unit, s.nmi = s.nmi || asks; };
      switch (c.state) {
        case 1: then(2, 44, true); break;
        case 2: c.last < 0x10 ? then(0, 28, true) : then(3, 28, true); break;
        case 3: then(4, 32, true); break;
        case 4: then(5, 44, true); break;
        case 5: then(6, 36, true); break;
        case 6: c.valid = 0; then(7, 36, true); break;
        case 7:
          c.header = c.last;
          switch (c.header >> 6) {
            case 0: then(!c.header && c.valid ? 0 : 7, 1024 * ((c.header & 63) + 1), true); break;
            case 1: c.nibbles = 256; then(9, 36, true); break;
            case 2: then(8, 36, true); break;
            default: then(7, 36, true); break;
          }
          if (c.header) c.valid = 1;
          break;
        case 8: c.nibbles = uint16_t(c.last + 1); then(9, 36, true); break;
        case 9:
          if (!c.begun) {
            c.sum = uint16_t(c.sum * 31 + c.last);
            if (++c.busy >= 4) c.begun = true, c.busy = 0, noted(7, uint16_t(0x8000 | c.sum));
          }
          then(--c.nibbles ? 10 : 7, ((c.header & 63) + 1) * 4, true);
          break;
        default: then(--c.nibbles ? 9 : 7, ((c.header & 63) + 1) * 4, false); break;
      }
    }
  }
  // Samples the program itself brings byte by byte.
  void say_(size_t slot, ChipState& c, uint8_t v) {
    logged(code(slot), v);
    if (double(s.clock) > c.next + clock_ * 0.03) noted(7, uint16_t(0x8000 | ((c.at >> 4) & 0x7FFF)));
    c.next = double(s.clock);
  }
  // Sega's PCM: sixteen samples.
  uint32_t pcmBank(size_t slot, uint8_t v) const {
    const uint8_t f = l_.slots[slot].flags;
    return uint32_t(v & (f & 8 ? 0xF8 : 0x70)) << (8 | (f & 7));
  }
  void pcm(size_t slot, ChipState& c, uint8_t a, uint8_t v) {
    const uint8_t was = c.r[0][a];
    c.r[0][a] = v;
    logged(uint16_t(code(slot) | a), v);
    if ((a & 0x87) == 0x86 && !(v & 1) && (was & 1)) {
      const int ch = (a >> 3) & 15;
      const uint8_t* q = &c.r[0][ch * 8];
      const int what = (v & 0x70) << 4 | q[0x85];
      noted(7, uint16_t(0x8000 | ((what * 7 + q[7] / 8) & 0x7FFF)));
    }
  }
  // A note of a chip that plays samples at any speed: its height, not knowing how high the sample itself is.
  void sampled(int v, double speed, uint32_t from) {
    if (speed > 0) noted(v, uint16_t(std::clamp(semitones(261.6 * speed * std::exp2(double(from * 2654435761u >> 28) / 12)), 0, 0x7FFF)));
  }
  // QSound: sixteen samples at any speed, so they play tunes.
  void qsound(size_t slot, ChipState& c, uint8_t reg, uint16_t v) {
    c.wide[reg] = v;
    logged(uint16_t(code(slot) | 0x100 | reg), uint8_t(v >> 8)), logged(uint16_t(code(slot) | reg), uint8_t(v));
    if (reg < 0x80 && (reg & 7) == 3 && v) c.pending[reg >> 3] = s.clock + uint64_t(clock_ * 0.002);
  }
  void qsoundNotes(size_t slot, ChipState& c) {
    for (int ch = 0; ch < 16; ++ch) {
      const uint16_t* q = &c.wide[ch * 8];
      if (!c.pending[ch] || s.clock < c.pending[ch] || (!q[2] && s.clock < c.pending[ch] + uint64_t(clock_ * 0.02))) continue;
      c.pending[ch] = 0;
      sampled(voice(slot, ch), q[2] / 4096.0, uint32_t(c.wide[((ch + 15) & 15) * 8] & 0x7F) << 16 | q[1]);
    }
  }
  void psg(size_t slot, ChipState& c, uint8_t v) {
    logged(code(slot), v);
    if (v & 0x80) c.reg = (v >> 4) & 7;
    const int ch = c.reg >> 1;
    if (c.reg & 1) c.volume[ch] = v & 15;
    else if (ch == 3) c.tone[3] = v & 7;
    else if (v & 0x80) c.tone[ch] = uint16_t((c.tone[ch] & 0x3F0) | (v & 15));
    else c.tone[ch] = uint16_t((c.tone[ch] & 15) | (v & 0x3F) << 4);
    c.squares.dirty = s.clock + 1;
  }
  // RF5C68: eight samples out of its own memory.
  void rf5c(size_t slot, ChipState& c, int reg, uint8_t v) {
    logged(uint16_t(code(slot) | reg), v);
    if (reg == 7) {
      if (v & 0x40) c.reg = v & 7;
      else c.bank = v & 15;
      c.r[1][7] = v;
    } else if (reg == 8) {
      for (int i = 0; i < 8; ++i) if (!((v >> i) & 1) && ((c.half[0] >> i) & 1)) noted(7, uint16_t(0x8000 | ((c.r[0][i * 8 + 6] * 7 + c.r[0][i * 8 + 3]) & 0x7FFF)));
      c.half[0] = v;
    } else if (reg < 7) c.r[0][c.reg * 8 + reg] = v;
  }
  // Konami's sample chips.
  void k7232(size_t slot, ChipState& c, uint32_t a, uint8_t v) {
    c.r[0][a] = v;
    logged(uint16_t(code(slot) | a), v);
    if (a != 5 && a != 11) return;
    const uint8_t* q = &c.r[0][a == 11 ? 6 : 0];
    const int period = (q[1] & 15) << 8 | q[0];
    sampled(voice(slot, a == 11), l_.slots[slot].clock / (4096 - period) / 128 / 32000 * 32, uint32_t(q[4] & 1) << 16 | q[3] << 8 | q[2]);
  }
  void k53260(size_t slot, ChipState& c, uint32_t a, uint8_t v) {
    const uint8_t was = c.r[0][a];
    c.r[0][a] = v;
    if (a < 8) return;
    logged(uint16_t(code(slot) | a), v);
    if (a != 0x28) return;
    for (int i = 0; i < 4; ++i) {
      if (!((v >> i) & 1)) { c.until[i] = 0; continue; }
      if ((was >> i) & 1) continue;
      const uint8_t* q = &c.r[0][8 + i * 8];
      const int period = (q[1] & 15) << 8 | q[0], length = q[3] << 8 | q[2];
      const double hertz = l_.slots[slot].clock / (0x1000 - period) / 4;
      c.until[i] = (c.r[0][0x2A] >> i) & 1 ? ~0ull : s.clock + uint64_t(length * ((c.r[0][0x2A] >> (4 + i)) & 1 ? 2 : 1) / hertz * clock_);
      sampled(voice(slot, i), hertz / 32000 * 4, uint32_t(q[6]) << 16 | q[5] << 8 | q[4]);
    }
  }
  void k54539(size_t slot, ChipState& c, uint32_t a, uint8_t v) {
    if (a >= 0x230) return;
    c.r[a >> 8][a & 0xFF] = v;
    logged(uint16_t(code(slot) | a), v);
    if (a == 0x215) for (int i = 0; i < 8; ++i) if ((v >> i) & 1) c.until[i] = 0;
    if (a != 0x214) return;
    for (int i = 0; i < 8; ++i) {
      if (!((v >> i) & 1)) continue;
      const uint8_t* q = &c.r[0][i * 0x20];
      c.until[i] = ~0ull;
      sampled(voice(slot, i), (q[2] << 16 | q[1] << 8 | q[0]) / 65536.0, uint32_t(q[14]) << 16 | q[13] << 8 | q[12]);
    }
  }

  void passOf(size_t slot) {
    ChipState& c = chips.at[slot];
    const uint64_t now = s.clock;
    const double clock = l_.slots[slot].clock;
    const Chip t = l_.slots[slot].type;
    switch (t) {
      case Chip::QSound: return qsoundNotes(slot, c);
      case Chip::Opnb: return Opnb::pass(*this, c.opnb, clock, sampleOf(slot));
      case Chip::Upd: return updPass(slot, c);
      case Chip::K54539:
        // Its clock calls the program to play on.
        c.timers.flags = 0;
        if ((c.r[2][0x2F] & 0x20) && double(now) >= c.timers.end[0])
          c.timers.flags = 1, c.timers.end[0] = std::max(c.timers.end[0], double(now) - clock_ / 60) + clock_ / ((38 + c.r[2][0x27]) * (clock / 384 / 14400));
        return;
      case Chip::Ay: return c.squares.look(now, uint64_t(clock_ * 0.0006), c.r[0], clock, 0, [&](int v, uint16_t p) { noted(voice(slot, v), p); });
      case Chip::Oki:
        for (int i = 0; i < 4; ++i) c.recording[i].look(now, clock_, [&](uint16_t p) { noted(7, p); });
        return;
      case Chip::Opm: case Chip::Opn: case Chip::Opn2:
        c.timers.pass(now, sampleOf(slot));
        break;
      case Chip::Opl: case Chip::Opl2: case Chip::Msx:
        for (int i = 0; i < 2; ++i) {
          if (!((c.timers.control >> i) & 1) || double(now) < c.timers.end[i]) continue;
          while (c.timers.end[i] <= double(now)) c.timers.end[i] += oplPeriod(slot, c, i);
          if (!((c.timers.control >> (6 - i)) & 1)) c.timers.flags |= uint8_t(1 << i);
        }
        break;
      default: break;
    }
    for (int ch = 0; ch < 9; ++ch) {
      if (!c.pending[ch] || now < c.pending[ch]) continue;
      c.pending[ch] = 0;
      double hertz = 0;
      if (t == Chip::Opm) { noted(voice(slot, ch), uint16_t(std::clamp<long>(std::lround(opmPitch(c, ch, clock) * 128), 0, 0x7FFF))); continue; }
      if (opl(t)) hertz = ((c.r[0][0xB0 + ch] & 3) << 8 | c.r[0][0xA0 + ch]) * std::ldexp(clock / 72, ((c.r[0][0xB0 + ch] >> 2) & 7) - 20);
      else if (t == Chip::Opll) hertz = ((c.r[0][0x20 + ch] & 1) << 8 | c.r[0][0x10 + ch]) * std::ldexp(clock / 72, ((c.r[0][0x20 + ch] >> 1) & 7) - 19);
      else hertz = opnHertz(slot, c, ch);
      noted(voice(slot, ch), uint16_t(semitones(hertz)));
    }
    if (t == Chip::Opn) c.squares.look(now, uint64_t(clock_ * 0.0006), c.r[0], clock / 2, 3, [&](int v, uint16_t p) { noted(voice(slot, v), p); });
    if (t == Chip::Psg && c.squares.dirty && now >= c.squares.dirty + uint64_t(clock_ * 0.0006)) {
      c.squares.dirty = 0;
      for (int ch = 0; ch < 3; ++ch) {
        const int loud = 15 - c.volume[ch], p = semitones(clock / 32 / std::max<int>(1, c.tone[ch]));
        if (loud && c.tone[ch] > 1 && (loud >= c.squares.was[ch] + 3 || !c.squares.was[ch] || std::abs(p - c.squares.pitch[ch]) > 90)) noted(voice(slot, ch), uint16_t(p)), c.squares.pitch[ch] = uint16_t(p);
        c.squares.was[ch] = uint8_t(loud);
      }
    }
  }

  // --- A chip as it stands when a song begins ---
  void standingOf(size_t slot, std::vector<ChipWrite>& out) const {
    const ChipState& c = chips.at[slot];
    const uint16_t base = uint16_t(0x8000 | code(slot));
    const Chip t = l_.slots[slot].type;
    auto put = [&](int reg, uint8_t v) { out.push_back({0, uint16_t(base | reg), v}); };
    switch (t) {
      case Chip::Opnb: Opnb::standing(c.opnb, code(slot), out); break;
      case Chip::Opm:
        for (int ch = 0; ch < 8; ++ch) put(0x08, uint8_t(ch));
        put(0x01, 0), put(0x0F, c.r[0][0x0F]), put(0x18, c.r[0][0x18]), put(0x19, c.r[0][0x19] & 0x7F), put(0x1B, c.r[0][0x1B]);
        for (int reg = 0x20; reg < 0x100; ++reg) put(reg, c.r[0][reg]);
        break;
      case Chip::Opn: case Chip::Opn2: {
        const bool six = t == Chip::Opn2;
        for (int ch = 0; ch < (six ? 7 : 3); ++ch) if (ch != 3) put(0x28, uint8_t(ch));
        if (!six) for (int reg = 0; reg < 0x0E; ++reg) put(reg, c.r[0][reg]);
        else put(0x22, c.r[0][0x22]), put(0x2B, c.r[0][0x2B]);
        put(0x27, c.r[0][0x27] & 0xC0);
        for (int port = 0; port < (six ? 2 : 1); ++port) {
          for (int reg = 0x30; reg < 0xA0; ++reg) if ((reg & 3) != 3) put(port << 8 | reg, c.r[port][reg]);
          for (int ch = 0; ch < 3; ++ch) put(port << 8 | (0xA4 + ch), c.r[port][0xA4 + ch]), put(port << 8 | (0xA0 + ch), c.r[port][0xA0 + ch]);
          if (!port) for (int ch = 0; ch < 3; ++ch) put(0xAC + ch, c.r[0][0xAC + ch]), put(0xA8 + ch, c.r[0][0xA8 + ch]);
          for (int reg = 0xB0; reg < 0xB7; ++reg) if ((reg & 3) != 3) put(port << 8 | reg, c.r[port][reg]);
        }
        break;
      }
      case Chip::Opl: case Chip::Opl2: case Chip::Msx:
        for (int ch = 0; ch < 9; ++ch) put(0xB0 + ch, c.r[0][0xB0 + ch] & 0x1F);
        put(0x01, c.r[0][0x01]), put(0x08, c.r[0][0x08]), put(0xBD, c.r[0][0xBD] & 0xE0);
        if (t == Chip::Msx) for (int reg = 9; reg < 0x13; ++reg) if (reg < 13 || reg > 15) put(reg, c.r[0][reg]);
        for (int reg = 0x20; reg < 0xF6; ++reg) if ((reg < 0xB0 || reg >= 0xC0) && (reg & 31) < 22) put(reg, c.r[0][reg]);
        break;
      case Chip::Opll:
        for (int ch = 0; ch < 9; ++ch) put(0x20 + ch, c.r[0][0x20 + ch] & 0x2F);
        put(0x0E, c.r[0][0x0E] & 0x20);
        for (int reg = 0; reg < 0x39; ++reg) if (reg < 8 || (reg >= 0x10 && reg < 0x19) || reg >= 0x30) put(reg, c.r[0][reg]);
        break;
      case Chip::Ay: for (int reg = 0; reg < 14; ++reg) put(reg, c.r[0][reg]); break;
      case Chip::Oki: put(0x0C, c.pin), put(0x0F, c.bank), put(0, 0x78); break;
      case Chip::SegaPcm:
        for (int a = 0; a < 0x100; ++a) put(a, (a & 0x87) == 0x86 ? uint8_t(c.r[0][a] | 1) : c.r[0][a]);
        break;
      case Chip::QSound:
        for (int reg = 0; reg < 0xE3; ++reg) {
          if ((reg < 0x80 && (reg & 7) == 3) || (reg >= 0xD6 && reg <= 0xD8)) continue;
          put(0x100 | reg, uint8_t(c.wide[reg] >> 8)), put(reg, uint8_t(c.wide[reg]));
        }
        break;
      case Chip::Psg:
        for (int ch = 0; ch < 4; ++ch) {
          put(0, uint8_t(0x80 | ch << 5 | (c.tone[ch] & 15)));
          if (ch < 3) put(0, uint8_t((c.tone[ch] >> 4) & 0x3F));
          put(0, uint8_t(0x90 | ch << 5 | c.volume[ch]));
        }
        break;
      case Chip::Rf5c:
        put(8, 0xFF);
        for (int ch = 0; ch < 8; ++ch) {
          put(7, uint8_t(0xC0 | ch));
          for (int reg = 0; reg < 7; ++reg) put(reg, c.r[0][ch * 8 + reg]);
        }
        put(7, uint8_t(0x80 | (c.bank & 15)));
        break;
      case Chip::Upd: put(0, 0), put(1, 1), put(0, 1); break;
      case Chip::Dac: put(1, 0); break;
      case Chip::K7232: put(0x14, c.r[0][0x14]), put(0x15, c.r[0][0x15]); for (int reg = 0; reg < 13; ++reg) if (reg != 5 && reg != 11) put(reg, c.r[0][reg]); break;
      case Chip::K53260: put(0x28, 0); for (int reg = 8; reg < 0x30; ++reg) if (reg != 0x28) put(reg, c.r[0][reg]); break;
      case Chip::K54539: put(0x215, 0xFF); for (int reg = 0; reg < 0x230; ++reg) if (reg != 0x214 && reg != 0x215) put(reg, c.r[reg >> 8][reg & 0xFF]); break;
      default: break;
    }
  }

  // --- The song's file ---

  // A chip the file has no room for is said as another that sounds the same: the third and fourth AY-3-8910 are the
  // squares of a YM2203, samples the program brings itself go into a YM2612's.
  struct As { Chip type; double clock; bool second; };
  As asOf(size_t slot) const {
    const Chip t = l_.slots[slot].type;
    int before = 0;
    for (size_t i = 0; i < slot; ++i) before += l_.slots[i].type == t;
    if (t == Chip::Ay && before >= 2) return {Chip::Opn, l_.slots[slot].clock * 2, before == 3};
    if (t == Chip::Dac) return {Chip::Opn2, 7670454, false};
    return {t, l_.slots[slot].clock, before > 0};
  }
  static size_t headOf(Chip t) {
    switch (t) {
      case Chip::Opm: return 0x30;
      case Chip::Opn: return 0x44;
      case Chip::Opnb: return 0x4C;
      case Chip::Opn2: return 0x2C;
      case Chip::Opl2: return 0x50;
      case Chip::Opl: return 0x54;
      case Chip::Msx: return 0x58;
      case Chip::Opll: return 0x10;
      case Chip::Ay: return 0x74;
      case Chip::Oki: return 0x98;
      case Chip::Upd: return 0x8C;
      case Chip::SegaPcm: return 0x38;
      case Chip::Rf5c: return 0x40;
      case Chip::QSound: return 0xB4;
      case Chip::K54539: return 0xA0;
      case Chip::K53260: return 0xAC;
      case Chip::K7232: return 0xE8;
      default: return 0x0C;
    }
  }
  static int numberOf(Chip t) {  // as the file numbers its chips
    switch (t) {
      case Chip::Psg: return 0;
      case Chip::Opll: return 1;
      case Chip::Opn2: return 2;
      case Chip::Opm: return 3;
      case Chip::Opn: return 6;
      case Chip::Opl2: return 9;
      case Chip::Opl: return 0x0A;
      case Chip::Msx: return 0x0B;
      case Chip::Ay: return 0x12;
      case Chip::Oki: return 0x18;
      case Chip::K54539: return 0x1A;
      case Chip::K7232: return 0x2A;
      default: return 0x7F;
    }
  }
  struct Talk {
    uint8_t high = 0;
    struct Oki { int bank = 0; bool second = false; std::map<int, uint8_t> id; } oki[kSlots];
  };

  // The samples a song uses, into its file.
  void samples(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, Talk& talk, std::vector<uint8_t>& out) const {
    for (size_t slot = 0; slot < l_.slots.size(); ++slot) {
      const Chip t = l_.slots[slot].type;
      const Part& rom = samplesOf(slot);
      Used a, b;
      uint8_t r[2][256] = {};
      auto each = [&](auto look) {
        for (const ChipWrite& w : standing) if ((w.where & 0x7000) == code(slot)) look(uint32_t(w.where & 0xFFF), w.value);
        for (const ChipWrite& w : writes) if ((w.where & 0xF000) == code(slot)) look(uint32_t(w.where & 0xFFF), w.value);
      };
      if (t == Chip::Opnb) {
        Opnb::uses(standing, code(slot), r, a, b), Opnb::uses(writes, code(slot), r, a, b);
        const Part& other = part_[l_.slots[slot].partB];
        a.blocks(out, 0x82, rom), b.blocks(out, 0x83, l_.slots[slot].partB && other.size ? other : rom);
      } else if (t == Chip::Oki) {
        // Its banks don't fit into a file, so the samples used are put together anew under numbers of their own.
        std::vector<uint8_t> all(128 * 8);
        Talk::Oki& o = talk.oki[slot];
        int bank = 0;
        bool second = false;
        each([&](uint32_t reg, uint8_t v) {
          if (reg == 0x0F) bank = v;
          if (reg) return;
          if (second) { second = false; return; }
          if (!(v & 0x80)) return;
          second = true;
          const int key = bank << 7 | (v & 0x7F);
          if (o.id.count(key) || o.id.size() >= 127) return;
          const auto [from, to] = phraseOf(slot, bank, v & 0x7F);
          const uint8_t id = uint8_t(o.id.size() + 1);
          if (to <= from || all.size() + (to - from) > 0x40000) return;
          o.id[key] = id;
          const uint32_t at = uint32_t(all.size()), end = at + (to - from) - 1;
          const uint8_t head[6] = {uint8_t(at >> 16), uint8_t(at >> 8), uint8_t(at), uint8_t(end >> 16), uint8_t(end >> 8), uint8_t(end)};
          std::memcpy(all.data() + id * 8, head, 6);
          all.insert(all.end(), rom.at + from, rom.at + to);
        });
        if (o.id.empty()) continue;
        out.insert(out.end(), {0x67, 0x66, 0x8B});
        const uint32_t size = uint32_t(all.size());
        put32(out, (size + 8) | (asOf(slot).second ? 0x80000000u : 0)), put32(out, 0x40000), put32(out, 0);
        out.insert(out.end(), all.begin(), all.end());
      } else if (t == Chip::QSound) {
        uint16_t q[256] = {};
        uint8_t high = 0;
        auto add = [&](uint8_t bank, uint16_t start, uint16_t loop, uint16_t end) {
          const uint32_t base = uint32_t(bank & 0x7F) << 16, back = loop < end ? uint32_t(end - loop) : end;
          a.add(base | std::min<uint32_t>(start, back), (base | end) + 16);
        };
        each([&](uint32_t reg, uint8_t v) {
          if (reg & 0x100) { high = v; return; }
          q[reg] = uint16_t(high << 8 | v);
          if (reg < 0x80) {
            const uint32_t ch = (reg & 7) ? reg >> 3 : ((reg >> 3) + 1) & 15;
            if ((reg & 7) != 6 && (reg & 7) != 2) add(uint8_t(q[((ch + 15) & 15) * 8]), q[ch * 8 + 1], q[ch * 8 + 4], q[ch * 8 + 5]);
          } else if (reg >= 0xD6 && reg <= 0xD8 && q[reg]) {
            const uint32_t n = 0xCA + (reg - 0xD6) * 4;
            a.add(uint32_t(q[n + 2] & 0x7F) << 16 | q[n], (uint32_t(q[n + 2] & 0x7F) << 16 | q[n + 1]) + 16);
          }
        });
        a.blocks(out, 0x8F, rom);
      } else if (t == Chip::SegaPcm) {
        each([&](uint32_t at, uint8_t v) {
          r[0][at & 0xFF] = v;
          if ((at & 0x87) != 0x86 || (v & 1)) return;
          const uint8_t* c = r[0] + (at & 0x78);
          const uint32_t bank = pcmBank(slot, v);
          a.add(bank | std::min<uint32_t>(uint32_t(c[0x85] << 8 | c[0x84]), uint32_t(c[5] << 8 | c[4])), (bank | uint32_t(c[6] << 8)) + 0x100);
        });
        a.blocks(out, 0x80, rom);
      } else if (t == Chip::Msx) {
        each([&](uint32_t reg, uint8_t v) {
          r[0][reg & 0xFF] = v;
          if (reg == 7 && (v & 0x80) && !(v & 1)) a.add(uint32_t(r[0][9] | r[0][10] << 8) << 2, (uint32_t(r[0][11] | r[0][12] << 8) + 1) << 2);
        });
        a.blocks(out, 0x88, rom, asOf(slot).second);
      } else if ((t == Chip::K7232 || t == Chip::K53260 || t == Chip::K54539) && rom.size) {
        // (A sample ends where a mark lies, or is as long as is said: all of them that begin somewhere, up to the next beginning.)
        bool any = false;
        each([&](uint32_t reg, uint8_t) { any = any || (t == Chip::K7232 ? reg == 5 || reg == 11 : t == Chip::K53260 ? reg == 0x28 : reg == 0x214); });
        if (any) a.add(0, uint32_t(std::min<size_t>(rom.size, 0x800000)));
        a.blocks(out, t == Chip::K7232 ? 0x94 : t == Chip::K53260 ? 0x8E : 0x8C, rom, asOf(slot).second);
      } else if (t == Chip::Upd && !(l_.slots[slot].flags & 1) && rom.size) {
        a.add(0, uint32_t(std::min<size_t>(rom.size, 0x20000)));
        a.blocks(out, 0x8A, rom, asOf(slot).second);
      }
    }
  }
  void say(size_t slot, uint16_t reg, uint8_t v, Talk& talk, std::vector<uint8_t>& out) const {
    const As as = asOf(slot);
    const bool two = as.second;
    if (l_.slots[slot].type == Chip::Dac) {
      if (reg) out.insert(out.end(), {0x52, 0x2B, 0x80, 0x53, 0xB6, 0xC0, 0x52, 0x2A, 0x80});
      else out.insert(out.end(), {0x52, 0x2A, v});
      return;
    }
    switch (as.type) {
      case Chip::Opm: out.insert(out.end(), {uint8_t(two ? 0xA4 : 0x54), uint8_t(reg), v}); break;
      case Chip::Opn: out.insert(out.end(), {uint8_t(two ? 0xA5 : 0x55), uint8_t(reg), v}); break;
      case Chip::Opnb: out.insert(out.end(), {uint8_t(0x58 + ((reg >> 8) & 1)), uint8_t(reg), v}); break;
      case Chip::Opn2: out.insert(out.end(), {uint8_t((two ? 0xA2 : 0x52) + ((reg >> 8) & 1)), uint8_t(reg), v}); break;
      case Chip::Opl2: out.insert(out.end(), {uint8_t(two ? 0xAA : 0x5A), uint8_t(reg), v}); break;
      case Chip::Opl: out.insert(out.end(), {uint8_t(two ? 0xAB : 0x5B), uint8_t(reg), v}); break;
      case Chip::Msx: out.insert(out.end(), {uint8_t(two ? 0xAC : 0x5C), uint8_t(reg), v}); break;
      case Chip::Opll: out.insert(out.end(), {uint8_t(two ? 0xA1 : 0x51), uint8_t(reg), v}); break;
      case Chip::Ay: out.insert(out.end(), {0xA0, uint8_t((two ? 0x80 : 0) | reg), v}); break;
      case Chip::Oki: {
        Talk::Oki& o = talk.oki[slot];
        if (reg == 0x0F) { o.bank = v; break; }
        if (!reg && !o.second && (v & 0x80)) {
          const auto id = o.id.find(o.bank << 7 | (v & 0x7F));
          v = uint8_t(0x80 | (id == o.id.end() ? 0 : id->second)), o.second = true;
        } else if (!reg) o.second = false;
        out.insert(out.end(), {0xB8, uint8_t((two ? 0x80 : 0) | reg), v});
        break;
      }
      case Chip::Upd: out.insert(out.end(), {0xB6, uint8_t(reg), v}); break;
      case Chip::SegaPcm: out.insert(out.end(), {0xC0, uint8_t(reg), uint8_t(two ? 0x80 : 0), v}); break;
      case Chip::QSound:
        if (reg & 0x100) talk.high = v;
        else out.insert(out.end(), {0xC4, talk.high, v, uint8_t(reg)});
        break;
      case Chip::Psg: out.insert(out.end(), {uint8_t(two ? 0x30 : 0x50), v}); break;
      case Chip::Rf5c: out.insert(out.end(), {0xB0, uint8_t(reg), v}); break;
      case Chip::K7232: out.insert(out.end(), {0x41, uint8_t((two ? 0x80 : 0) | reg), v}); break;
      case Chip::K53260: out.insert(out.end(), {0xBA, uint8_t((two ? 0x80 : 0) | reg), v}); break;
      case Chip::K54539: out.insert(out.end(), {0xD3, uint8_t((two ? 0x80 : 0) | reg >> 8), uint8_t(reg), v}); break;
      default: break;
    }
  }
};

} // namespace

const std::vector<Layout>& boardLayouts() {
  static const std::vector<Layout> all = {
#include "board_layouts.inc"
  };
  return all;
}

std::unique_ptr<ChipMachine> arcadeBoard(std::shared_ptr<const std::vector<uint8_t>> image) {
  const uint32_t id = le32(image->data() + 4);
  for (const Layout& l : boardLayouts()) if (l.id == id && l.slots.size() <= kSlots) return std::make_unique<Arcade>(std::move(image), l);
  return nullptr;
}

} // namespace gamemusic
