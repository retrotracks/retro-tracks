// The sound processors of arcade boards (board.h). A board is a processor (z80.h), what it sees of its program, its
// memory and its ports, and the chips it plays with. The chips themselves are not played here: what is written to them
// is kept, and becomes a VGM file. Only what the program can feel of them is there: their timers, which call it again and
// again, and when a sample has ended.
#include "boardcore.h"

namespace gamemusic {
namespace {

// --- Neo Geo ---

class NeoGeo final : public Z80Board<NeoGeo, Ym2610> {
public:
  using Chip = OpnB<NeoGeo>;
  static constexpr double kClock = 4000000, kChip = 8000000;
  static constexpr uint32_t kSample = 72;  // of the chip, in the processor's clocks

  explicit NeoGeo(std::shared_ptr<const std::vector<uint8_t>> image) : Z80Board(std::move(image), kClock) {}
  void begin() {
    s.bank[0] = 0x1E, s.bank[1] = 0x0E, s.bank[2] = 6, s.bank[3] = 2;
    chips.timers.control = 0;
  }
  // Where in its program an address is now; ~0: in its memory.
  uint32_t placeOf(uint16_t a) const {
    if (a < 0x8000) return a;
    if (a < 0xC000) return s.bank[3] * 0x4000u + (a & 0x3FFF);
    if (a < 0xE000) return s.bank[2] * 0x2000u + (a & 0x1FFF);
    if (a < 0xF000) return s.bank[1] * 0x1000u + (a & 0x0FFF);
    if (a < 0xF800) return s.bank[0] * 0x0800u + (a & 0x07FF);
    return ~0u;
  }
  uint8_t get(uint16_t a) const { return a >= 0xF800 ? ram[a & 0x7FF] : program(placeOf(a)); }
  void put(uint16_t a, uint8_t v) {
    if (a >= 0xF800) ram[a & 0x7FF] = v;
  }
  uint8_t in(uint8_t port, uint8_t high) {
    switch (port & 15) {
      case 0: s.waiting = false; return s.latch;
      case 4: return chips.timers.flags;
      case 6: return chips.ended;
      case 8: case 9: case 10: case 11: s.bank[port & 3] = high; return 0;
      default: return 0;
    }
  }
  void out(uint8_t port, uint8_t v) {
    switch (port & 15) {
      case 0: s.latch = 0; break;
      case 4: address_ = v; chips.r[0][0x2E] = v; break;
      case 5: Chip::write(*this, chips, 0, chips.r[0][0x2E], v, kChip, kSample, 0x1000); break;
      case 6: chips.r[0][0x2F] = v; break;
      case 7: Chip::write(*this, chips, 1, chips.r[0][0x2F], v, kChip, kSample, 0x1000); break;
      case 8: {
        const bool on = !(port & 16);
        s.nmi = s.nmi || (on && !s.nmiOn && s.waiting);
        s.nmiOn = on;
        break;
      }
      case 12: s.reply = v; break;
      default: break;
    }
  }
  bool line() const { return chips.timers.flags != 0; }
  void pass() {
    Chip::pass(*this, chips, kChip, kSample);
    // SNK's own sound program takes no songs before it was told 7.
    if (opening_ == 1 && !s.said && s.clock >= uint64_t(kClock / 2)) s.said = 1, send(7);
    if (s.after && s.clock >= s.afterAt && !s.waiting) send(s.afterWhat), s.after = false;
  }
  int openings() const override { return 2; }
  void logged(uint16_t where, uint8_t v) { wrote(where, v); }
  void noted(int voice, uint16_t p) { tell(voice, p); }

  bool mailbox(Mailbox& box) const override {
    if (s.clock < uint64_t(kClock)) return false;
    box.place = 0x10000, box.list = 0;
    box.voices.assign(256, 1);
    box.voices[0] = box.voices[1] = box.voices[3] = 0;  // (nothing; the game's slot; everything from the beginning)
    return true;
  }
  void order(uint32_t place, int number) override {
    // (Two numbers in a row, a picture apart: a page first.)
    if (const uint8_t page = uint8_t(place >> 8)) s.after = true, s.afterAt = s.clock + uint64_t(kClock / 60), s.afterWhat = uint8_t(number), number = page;
    send(uint8_t(number));
  }
  void send(uint8_t number) {
    s.latch = number, s.waiting = true;
    if (s.nmiOn) s.nmi = true;
  }
  std::vector<ChipWrite> standing() const override {
    std::vector<ChipWrite> out;
    Chip::standing(chips, 0x1000, out);
    return out;
  }
  void heard(const ChipWrite&) override {}
  std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const override {
    Used a, b;
    uint8_t r[2][256] = {};
    Chip::uses(standing, 0x1000, r, a, b), Chip::uses(writes, 0x1000, r, a, b);
    bool first = true;
    auto memory = [&](const ChipWrite& w, std::vector<uint8_t>& out) {
      if (first) first = false, a.blocks(out, 0x82, part_[kBoardSamples]), b.blocks(out, 0x83, part_[kBoardSamplesB].size ? part_[kBoardSamplesB] : part_[kBoardSamples]);
      if ((w.where & 0x7000) == 0x1000) out.push_back(uint8_t(0x58 + ((w.where >> 8) & 1))), out.push_back(uint8_t(w.where)), out.push_back(w.value);
      return true;
    };
    return vgmOf(standing, writes, from, until, loop, clock_, 0x4C, uint32_t(kChip), 0x58, memory);
  }

private:
  uint8_t address_ = 0;
};

} // namespace

std::vector<uint8_t> boardImage(BoardKind kind, const std::vector<std::vector<uint8_t>>& parts) {
  std::vector<uint8_t> out;
  size_t all = kBoardHead;
  for (const auto& p : parts) all += p.size();
  out.reserve(all);
  out.insert(out.end(), {'B', 'R', 'D', '1'});
  put32(out, uint32_t(kind));
  size_t at = kBoardHead;
  for (size_t i = 0; i < 8; ++i) {
    const size_t size = i < parts.size() ? parts[i].size() : 0;
    put32(out, uint32_t(at)), put32(out, uint32_t(size));
    at += size;
  }
  for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
  return out;
}

std::unique_ptr<ChipMachine> soundBoard(std::shared_ptr<const std::vector<uint8_t>> image) {
  if (!image || image->size() < kBoardHead + 0x1000 || std::memcmp(image->data(), "BRD1", 4) != 0) return nullptr;
  for (size_t i = 0; i < 8; ++i) {
    const uint32_t at = le32(image->data() + 8 + 8 * i), size = le32(image->data() + 12 + 8 * i);
    if (size && (at > image->size() || size > image->size() - at)) return nullptr;
  }
  switch (BoardKind(le32(image->data() + 4))) {
    case BoardKind::Neo: return std::make_unique<NeoGeo>(std::move(image));
    default: return arcadeBoard(std::move(image));
  }
}

} // namespace gamemusic
