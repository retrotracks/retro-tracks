// The sound card side of DOS music (see dos_opl.h).
#include "dos_opl.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "internal.h"

extern "C" {
#include <stdtype.h>
#include <emu/snddef.h>
#include <emu/cores/nukedopl3.h>
void* adlib_OPL3_init(UINT32 clock, UINT32 samplerate);
void adlib_OPL3_stop(void* chip);
void adlib_OPL3_reset(void* chip);
void adlib_OPL3_writeIO(void* chip, UINT8 addr, UINT8 val);
void adlib_OPL3_getsample(void* chip, UINT32 numsamples, DEV_SMPL** sndptr);
void adlib_OPL3_set_volume(void* chip, INT32 volume);
}

namespace gamemusic {

namespace {

constexpr uint32_t kClock = 14318180;
constexpr double kChipRate = kClock / 288.0;
constexpr int kVoices = 18;
constexpr uint8_t kOperator[9] = {0, 1, 2, 8, 9, 10, 16, 17, 18};

// The two models of the chip behind one face.
class Chip {
public:
  explicit Chip(bool quick) : quick_(quick) { reset(); }
  ~Chip() { drop(); }
  Chip(const Chip&) = delete;
  Chip& operator=(const Chip&) = delete;

  void reset() {
    drop();
    chip_ = quick_ ? adlib_OPL3_init(kClock, OplSong::kRate) : nukedopl3_init(kClock, OplSong::kRate);
    if (!chip_) return;
    if (quick_) adlib_OPL3_reset(chip_), adlib_OPL3_set_volume(chip_, 0x10000);
    else nukedopl3_reset_chip(chip_), nukedopl3_set_volume(chip_, 0x10000);  // (silent until it is told)
  }
  void write(int reg, int value) {
    if (!chip_) return;
    const int port = reg & 0x100 ? 2 : 0;
    if (quick_) adlib_OPL3_writeIO(chip_, UINT8(port), UINT8(reg)), adlib_OPL3_writeIO(chip_, UINT8(port + 1), UINT8(value));
    else nukedopl3_write(chip_, UINT8(port), UINT8(reg)), nukedopl3_write(chip_, UINT8(port + 1), UINT8(value));
  }
  void render(int16_t* out, int frames) {
    while (frames > 0) {
      const int n = std::min(frames, 1024);
      DEV_SMPL left[1024] = {}, right[1024] = {};
      DEV_SMPL* both[2] = {left, right};
      if (chip_ && quick_) adlib_OPL3_getsample(chip_, UINT32(n), both);
      else if (chip_) nukedopl3_update(chip_, UINT32(n), both);
      for (int i = 0; i < n; ++i) {
        // (Half of the chip's waveforms lie above the middle; what follows it on the card lets no standing level through.)
        const double in[2] = {double(left[i]), double(right[i])};
        for (int s = 0; s < 2; ++s) {
          level_[s] += (in[s] - level_[s]) * 0.0021;  // about 15 Hz
          out[i * 2 + s] = int16_t(std::clamp((in[s] - level_[s]) * 1.5, -32768.0, 32767.0));
        }
      }
      out += n * 2, frames -= n;
    }
  }

private:
  void drop() {
    if (chip_) quick_ ? adlib_OPL3_stop(chip_) : nukedopl3_shutdown(chip_);
    chip_ = nullptr;
  }
  bool quick_;
  void* chip_ = nullptr;
  double level_[2] = {};
};

} // namespace

const OplPatch* OplBank::find(int bank, int program) const {
  auto found = patches.find(bank * 256 + program);
  if (found == patches.end()) found = patches.find(program);
  return found == patches.end() ? nullptr : &found->second;
}

const OplPatch* OplBank::drum(int key) const {
  const auto found = drums.find(key);
  return found == drums.end() ? nullptr : &found->second;
}

// Miles Design's timbre library: 6 bytes each (instrument, bank, place), ended by a bank of FF. Bank 127 holds the
// drums, by key; there "transpose" is the key it is played at.
std::shared_ptr<OplBank> milesBank(const std::vector<uint8_t>& b) {
  auto bank = std::make_shared<OplBank>();
  bank->levels = OplBank::Levels::Miles;
  int four = 0;
  for (size_t p = 0; p + 6 <= b.size(); p += 6) {
    const int program = b[p], number = b[p + 1];
    if (number == 0xFF || program == 0xFF) {
      return bank->patches.size() + bank->drums.size() >= 8 ? (bank->stereo = four > 0, bank) : nullptr;
    }
    const uint32_t at = le32(&b[p + 2]);
    if (program > 127 || at < p + 6 || at + 14 > b.size()) return nullptr;
    const int size = le16(&b[at]);
    if ((size != 14 && size != 25) || at + size_t(size) > b.size()) return nullptr;
    OplPatch patch;
    const int transpose = int8_t(b[at + 2]);
    const auto pair = [&](const uint8_t* q) {
      OplPair o;
      std::copy(q, q + 5, o.mod.begin());
      o.link = q[5] & 15;
      std::copy(q + 6, q + 11, o.car.begin());
      return o;
    };
    patch.pair[0] = pair(&b[at + 3]);
    if (size == 25) patch.pair[1] = pair(&b[at + 14]), patch.pairs = 2, patch.joined = true, ++four;
    if (number == 127) {
      patch.fixed = uint8_t(b[at + 2]);
      bank->drums[program] = patch;
    } else {
      patch.pair[0].shift = patch.pair[1].shift = transpose;
      bank->patches[number * 256 + program] = patch;
    }
  }
  return nullptr;
}

namespace {

// AdLib's own instrument bank: names with a number each, then 30 bytes for each instrument.
bool adlibBank(const std::vector<uint8_t>& b, std::vector<std::pair<OplPatch, int>>& out) {
  if (b.size() < 60 || std::memcmp(&b[2], "ADLIB-", 6) != 0) return false;
  const int count = le16(&b[10]);
  const size_t names = le32(&b[12]), data = le32(&b[16]);
  if (count <= 0 || count > 1024 || names + size_t(count) * 12 > b.size()) return false;
  for (int i = 0; i < count; ++i) {
    const size_t at = data + size_t(le16(&b[names + size_t(i) * 12])) * 30;
    if (at + 30 > b.size()) return false;
    const uint8_t* q = &b[at];
    // KSL, multiple, feedback, attack, sustain level, sustaining, decay, release, level, AM, vibrato, KSR, connection
    const auto regs = [](const uint8_t* o, int wave) {
      return std::array<uint8_t, 5>{uint8_t((o[9] ? 0x80 : 0) | (o[10] ? 0x40 : 0) | (o[5] ? 0x20 : 0) | (o[11] ? 0x10 : 0) | (o[1] & 15)),
          uint8_t((o[0] & 3) << 6 | (o[8] & 63)), uint8_t((o[3] & 15) << 4 | (o[6] & 15)), uint8_t((o[4] & 15) << 4 | (o[7] & 15)), uint8_t(wave & 7)};
    };
    OplPatch patch;
    patch.pair[0].mod = regs(q + 2, q[28]);
    patch.pair[0].car = regs(q + 15, q[29]);
    patch.pair[0].link = uint8_t((q[4] & 7) << 1 | (q[14] ? 0 : 1));
    out.emplace_back(patch, q[1]);
  }
  return true;
}

} // namespace

std::shared_ptr<OplBank> adlibBanks(const std::vector<uint8_t>& melodic, const std::vector<uint8_t>& drums) {
  std::vector<std::pair<OplPatch, int>> tones, kit;
  if (!adlibBank(melodic, tones) || tones.size() < 100) return nullptr;
  auto bank = std::make_shared<OplBank>();
  bank->levels = OplBank::Levels::Miles;
  for (size_t i = 0; i < tones.size() && i < 128; ++i) bank->patches[int(i)] = tones[i].first;
  if (adlibBank(drums, kit)) {
    for (size_t i = 0; i < kit.size() && i < 128; ++i) {
      kit[i].first.fixed = kit[i].second;
      bank->drums[int(i)] = kit[i].first;
    }
  }
  return bank;
}

// Doom's (and Heretic's, Hexen's, Strife's) instruments: 128 and 47 drums from key 35 on, of one or two voices.
std::shared_ptr<OplBank> genmidiBank(const uint8_t* b, size_t size) {
  if (size < 8 + 175 * 36 || std::memcmp(b, "#OPL_II#", 8) != 0) return nullptr;
  auto bank = std::make_shared<OplBank>();
  bank->levels = OplBank::Levels::Doom;
  for (int i = 0; i < 175; ++i) {
    const uint8_t* q = b + 8 + i * 36;
    const int flags = le16(q);
    OplPatch patch;
    for (int v = 0; v < 2; ++v) {
      const uint8_t* o = q + 4 + v * 16;
      OplPair& p = patch.pair[v];
      p.mod = {o[0], uint8_t((o[4] & 0xC0) | (o[5] & 63)), o[1], o[2], o[3]};
      p.car = {o[7], uint8_t((o[11] & 0xC0) | (o[12] & 63)), o[8], o[9], o[10]};
      p.link = o[6] & 15;
      p.shift = int16_t(le16(o + 14));
      if (v == 1) p.shift += (int(q[2]) / 2 - 64) / 32.0;
    }
    patch.pairs = flags & 4 ? 2 : 1;
    if ((flags & 1) || i >= 128) patch.fixed = q[3], patch.pair[0].shift = 0, patch.pair[1].shift = flags & 4 ? (int(q[2]) / 2 - 64) / 32.0 : 0;
    if (i < 128) bank->patches[i] = patch;
    else bank->drums[i - 128 + 35] = patch;
  }
  return bank;
}

// The app's own instruments, for songs whose game brought none that can be read: a sound for each family of General
// MIDI's list, varied within it.
std::shared_ptr<OplBank> plainBank() {
  static const std::shared_ptr<OplBank> kept = [] {
    auto bank = std::make_shared<OplBank>();
    bank->own = true;
    struct Row { int from, to; uint8_t m[5], c[5], link; int shift; };
    static const Row rows[] = {
        // Pianos: struck, dying away
        {0, 2, {0x01, 0x4F, 0xF1, 0x53, 0}, {0x11, 0x00, 0xF2, 0x74, 0}, 0x06, 0},
        {3, 3, {0x11, 0x4C, 0xF2, 0x53, 0}, {0x01, 0x00, 0xE3, 0x75, 1}, 0x08, 0},
        {4, 5, {0x0E, 0x97, 0xF6, 0x33, 0}, {0x01, 0x03, 0xF2, 0x65, 0}, 0x02, 0},
        {6, 6, {0x33, 0x12, 0xF3, 0x25, 2}, {0x11, 0x02, 0xF3, 0x77, 0}, 0x08, 0},
        {7, 7, {0x12, 0x12, 0xF4, 0x35, 1}, {0x11, 0x02, 0xF4, 0x77, 0}, 0x0A, 0},
        // Bells and mallets
        {8, 10, {0x17, 0x5C, 0xF5, 0x44, 0}, {0x12, 0x04, 0xF4, 0x46, 0}, 0x00, 0},
        {11, 11, {0x94, 0x54, 0xF4, 0x43, 0}, {0x81, 0x02, 0xF3, 0x34, 0}, 0x00, 0},
        {12, 13, {0x06, 0x58, 0xF9, 0x67, 0}, {0x01, 0x00, 0xF6, 0x67, 0}, 0x02, 0},
        {14, 14, {0x17, 0x54, 0xF2, 0x23, 0}, {0x12, 0x00, 0xF2, 0x24, 0}, 0x04, 0},
        {15, 15, {0x13, 0x56, 0xF5, 0x45, 0}, {0x11, 0x02, 0xF4, 0x56, 0}, 0x08, 0},
        // Organs
        {16, 17, {0x21, 0x0A, 0xF0, 0x0F, 0}, {0x22, 0x06, 0xF0, 0x0F, 0}, 0x05, 0},
        {18, 18, {0x61, 0x12, 0xF0, 0x0F, 1}, {0x62, 0x04, 0xF0, 0x0F, 0}, 0x09, 0},
        {19, 20, {0x21, 0x14, 0x90, 0x0A, 0}, {0x22, 0x06, 0x90, 0x08, 0}, 0x07, 0},
        {21, 23, {0x61, 0x1A, 0x90, 0x08, 1}, {0x21, 0x04, 0x80, 0x08, 0}, 0x0C, 0},
        // Guitars
        {24, 25, {0x01, 0x55, 0xF3, 0x35, 0}, {0x01, 0x00, 0xF3, 0x55, 1}, 0x08, 0},
        {26, 27, {0x01, 0x58, 0xF3, 0x45, 0}, {0x01, 0x00, 0xF2, 0x56, 0}, 0x06, 0},
        {28, 28, {0x01, 0x50, 0xF9, 0x77, 0}, {0x01, 0x00, 0xF8, 0x78, 0}, 0x08, 0},
        {29, 30, {0x21, 0x0C, 0xF1, 0x15, 0}, {0x21, 0x05, 0xF1, 0x17, 1}, 0x0C, 0},
        {31, 31, {0x02, 0x59, 0xF2, 0x33, 0}, {0x01, 0x06, 0xF2, 0x35, 0}, 0x04, 0},
        // Basses
        {32, 32, {0x01, 0x15, 0xF4, 0x55, 0}, {0x01, 0x00, 0xF3, 0x67, 0}, 0x08, 0},
        {33, 35, {0x01, 0x12, 0xF4, 0x44, 0}, {0x01, 0x00, 0xF2, 0x57, 0}, 0x0A, 0},
        {36, 37, {0x01, 0x0C, 0xF7, 0x36, 0}, {0x01, 0x00, 0xF4, 0x47, 0}, 0x0A, 0},
        {38, 39, {0x21, 0x10, 0xF5, 0x37, 0}, {0x21, 0x00, 0xF3, 0x47, 1}, 0x0C, 0},
        // Strings
        {40, 43, {0x61, 0x1C, 0x72, 0x15, 1}, {0x61, 0x02, 0x72, 0x17, 0}, 0x0E, 0},
        {44, 44, {0xE1, 0x1C, 0x82, 0x15, 1}, {0xE1, 0x04, 0x72, 0x17, 0}, 0x0C, 0},
        {45, 45, {0x01, 0x18, 0xF6, 0x45, 1}, {0x01, 0x02, 0xF6, 0x57, 0}, 0x08, 0},
        {46, 46, {0x01, 0x56, 0xF3, 0x34, 0}, {0x01, 0x00, 0xF3, 0x45, 0}, 0x02, 0},
        {47, 47, {0x01, 0x0F, 0xF5, 0x35, 0}, {0x00, 0x00, 0xF4, 0x45, 0}, 0x06, 0},
        {48, 51, {0x61, 0x1E, 0x52, 0x13, 1}, {0x61, 0x04, 0x52, 0x15, 0}, 0x0C, 0},
        {52, 54, {0x61, 0x60, 0x52, 0x13, 0}, {0x62, 0x04, 0x52, 0x15, 0}, 0x04, 0},
        {55, 55, {0x21, 0x0E, 0xF6, 0x35, 0}, {0x21, 0x00, 0xF6, 0x46, 0}, 0x0C, 0},
        // Brass
        {56, 57, {0x21, 0x16, 0x82, 0x16, 0}, {0x21, 0x02, 0x92, 0x18, 0}, 0x0C, 0},
        {58, 58, {0x21, 0x19, 0x72, 0x16, 0}, {0x21, 0x02, 0x82, 0x18, 0}, 0x0A, 0},
        {59, 59, {0x21, 0x0E, 0xA2, 0x16, 0}, {0x21, 0x05, 0xA2, 0x18, 1}, 0x0C, 0},
        {60, 60, {0x21, 0x1E, 0x72, 0x16, 0}, {0x21, 0x03, 0x72, 0x17, 0}, 0x08, 0},
        {61, 63, {0x21, 0x14, 0x82, 0x15, 0}, {0x21, 0x02, 0x82, 0x17, 0}, 0x0E, 0},
        // Reeds and pipes
        {64, 67, {0x61, 0x18, 0x92, 0x16, 0}, {0x61, 0x03, 0x82, 0x18, 1}, 0x0A, 0},
        {68, 70, {0x24, 0x1C, 0x92, 0x16, 0}, {0x61, 0x04, 0x82, 0x18, 0}, 0x08, 0},
        {71, 71, {0x62, 0x1A, 0x92, 0x16, 2}, {0x21, 0x02, 0x82, 0x18, 0}, 0x04, 0},
        {72, 75, {0x61, 0x2A, 0x82, 0x15, 0}, {0x61, 0x02, 0x72, 0x18, 0}, 0x02, 0},
        {76, 79, {0x62, 0x2C, 0x72, 0x15, 0}, {0x61, 0x03, 0x72, 0x17, 0}, 0x00, 0},
        // Made sounds: leads, pads, effects
        {80, 80, {0x21, 0x16, 0xF0, 0x08, 2}, {0x21, 0x05, 0xF1, 0x08, 6}, 0x04, 0},
        {81, 87, {0x21, 0x10, 0xF1, 0x17, 0}, {0x21, 0x04, 0xF1, 0x17, 0}, 0x0E, 0},
        {88, 95, {0x61, 0x22, 0x42, 0x13, 0}, {0x61, 0x04, 0x42, 0x14, 0}, 0x08, 0},
        {96, 103, {0x64, 0x28, 0x53, 0x13, 0}, {0x61, 0x04, 0x53, 0x14, 0}, 0x06, 0},
        // Plucked and struck ones of the world
        {104, 107, {0x02, 0x4C, 0xF4, 0x45, 1}, {0x01, 0x00, 0xF4, 0x56, 0}, 0x0A, 0},
        {108, 108, {0x05, 0x57, 0xF7, 0x57, 0}, {0x01, 0x00, 0xF6, 0x67, 0}, 0x04, 0},
        {109, 111, {0x21, 0x12, 0xA2, 0x16, 1}, {0x21, 0x04, 0xA2, 0x18, 0}, 0x0C, 0},
        {112, 112, {0x17, 0x54, 0xF5, 0x45, 0}, {0x12, 0x00, 0xF5, 0x46, 0}, 0x02, 0},
        {113, 118, {0x02, 0x0E, 0xF7, 0x57, 0}, {0x00, 0x00, 0xF6, 0x66, 0}, 0x08, 0},
        {119, 119, {0x0E, 0x00, 0x33, 0x23, 0}, {0x0F, 0x08, 0x43, 0x24, 0}, 0x0E, 0},
        {120, 127, {0x2E, 0x04, 0x64, 0x25, 0}, {0x2F, 0x0C, 0x64, 0x26, 0}, 0x0E, 0},
    };
    for (const Row& r : rows) {
      for (int i = r.from; i <= r.to; ++i) {
        OplPatch p;
        std::copy(r.m, r.m + 5, p.pair[0].mod.begin()), std::copy(r.c, r.c + 5, p.pair[0].car.begin());
        p.pair[0].link = r.link, p.pair[0].shift = r.shift;
        // (Neighbours differ a little in brightness.)
        const int level = (p.pair[0].mod[1] & 63) + ((i - r.from) * 5) % 9 - 1;
        p.pair[0].mod[1] = uint8_t((p.pair[0].mod[1] & 0xC0) | std::clamp(level, 0, 63));
        bank->patches[i] = p;
      }
    }
    struct Drum { int from, to; uint8_t m[5], c[5], link; int key, step; };
    static const Drum kit[] = {
        {35, 36, {0x00, 0x0B, 0xF8, 0x68, 0}, {0x00, 0x00, 0xF7, 0x78, 0}, 0x06, 40, 2},   // bass drums
        {37, 37, {0x06, 0x0A, 0xFC, 0xBB, 0}, {0x04, 0x05, 0xFB, 0xBB, 0}, 0x04, 62, 0},   // side stick
        {38, 40, {0x0E, 0x00, 0xF7, 0x68, 0}, {0x02, 0x00, 0xF7, 0x79, 0}, 0x0E, 48, 3},   // snares, hand clap
        {41, 41, {0x02, 0x10, 0xF6, 0x56, 0}, {0x00, 0x00, 0xF6, 0x66, 0}, 0x08, 46, 0},   // toms
        {43, 43, {0x02, 0x10, 0xF6, 0x56, 0}, {0x00, 0x00, 0xF6, 0x66, 0}, 0x08, 49, 0},
        {45, 45, {0x02, 0x10, 0xF6, 0x56, 0}, {0x00, 0x00, 0xF6, 0x66, 0}, 0x08, 52, 0},
        {47, 48, {0x02, 0x10, 0xF6, 0x56, 0}, {0x00, 0x00, 0xF6, 0x66, 0}, 0x08, 55, 3},
        {50, 50, {0x02, 0x10, 0xF6, 0x56, 0}, {0x00, 0x00, 0xF6, 0x66, 0}, 0x08, 61, 0},
        {42, 42, {0x0F, 0x00, 0xFA, 0x9A, 0}, {0x0C, 0x0A, 0xFB, 0xAA, 0}, 0x0E, 84, 0},   // hats: closed, pedal, open
        {44, 44, {0x0F, 0x00, 0xF9, 0x89, 0}, {0x0C, 0x0C, 0xFA, 0x99, 0}, 0x0E, 82, 0},
        {46, 46, {0x0F, 0x00, 0xF5, 0x65, 0}, {0x0C, 0x0A, 0xF6, 0x55, 0}, 0x0E, 84, 0},
        {49, 49, {0x0E, 0x00, 0xF3, 0x34, 0}, {0x0D, 0x07, 0xF4, 0x34, 0}, 0x0E, 76, 0},   // cymbals
        {51, 53, {0x0E, 0x10, 0xF5, 0x45, 0}, {0x0D, 0x0A, 0xF5, 0x44, 0}, 0x08, 84, 2},
        {54, 54, {0x0F, 0x02, 0xF8, 0x79, 0}, {0x0E, 0x0A, 0xF8, 0x89, 0}, 0x0C, 88, 0},   // tambourine
        {55, 55, {0x0E, 0x00, 0xF4, 0x45, 0}, {0x0D, 0x08, 0xF5, 0x45, 0}, 0x0E, 80, 0},
        {56, 56, {0x05, 0x14, 0xF7, 0x67, 0}, {0x02, 0x04, 0xF7, 0x77, 0}, 0x06, 70, 0},   // cowbell
        {57, 59, {0x0E, 0x00, 0xF3, 0x34, 0}, {0x0D, 0x08, 0xF4, 0x34, 0}, 0x0E, 78, 2},
        {60, 61, {0x02, 0x18, 0xF8, 0x77, 0}, {0x01, 0x02, 0xF8, 0x77, 0}, 0x04, 67, -5},  // bongos, congas, timbales
        {62, 64, {0x02, 0x18, 0xF8, 0x77, 0}, {0x01, 0x02, 0xF7, 0x67, 0}, 0x04, 62, -4},
        {65, 66, {0x04, 0x14, 0xF7, 0x66, 0}, {0x01, 0x02, 0xF6, 0x66, 0}, 0x06, 70, -5},
        {67, 68, {0x05, 0x18, 0xF7, 0x67, 0}, {0x02, 0x05, 0xF7, 0x77, 0}, 0x02, 76, -5},  // agogos
        {69, 70, {0x0F, 0x00, 0x99, 0x99, 0}, {0x0E, 0x0E, 0xA9, 0xA9, 0}, 0x0E, 86, 2},   // shakers
        {71, 72, {0x02, 0x30, 0xA5, 0x55, 0}, {0x02, 0x06, 0xA5, 0x58, 0}, 0x00, 86, 0},   // whistles
        {73, 74, {0x0F, 0x02, 0x97, 0x78, 0}, {0x0A, 0x0C, 0x97, 0x88, 0}, 0x0E, 74, 0},   // guiros
        {75, 77, {0x04, 0x1C, 0xFB, 0x9A, 0}, {0x02, 0x02, 0xFA, 0x9A, 0}, 0x00, 84, -5},  // claves, wood blocks
        {78, 79, {0x01, 0x20, 0xA7, 0x67, 0}, {0x02, 0x05, 0xA7, 0x67, 0}, 0x04, 62, -5},  // cuicas
        {80, 81, {0x07, 0x18, 0xF6, 0x55, 0}, {0x05, 0x08, 0xF5, 0x55, 0}, 0x02, 88, 0},   // triangles
    };
    for (const Drum& d : kit) {
      for (int k = d.from; k <= d.to; ++k) {
        OplPatch p;
        std::copy(d.m, d.m + 5, p.pair[0].mod.begin()), std::copy(d.c, d.c + 5, p.pair[0].car.begin());
        p.pair[0].link = d.link, p.fixed = d.key + (k - d.from) * d.step;
        bank->drums[k] = p;
      }
    }
    return bank;
  }();
  return kept;
}

struct OplSong::State {
  struct Voice {
    bool on = false, held = false;   // held: its key is up, the pedal keeps it
    int channel = -1, key = -1;      // the song's
    int pitch = 0, velocity = 0;     // pitch: the key it sounds at
    int64_t since = 0;
    const OplPatch* patch = nullptr;
    int half = 0;                    // which of the patch's pairs
    bool head = false, tail = false; // of four operators: this voice's number and the one 3 above it
    uint8_t high = 0;                // register B0 as written
  };
  struct Channel {
    int program = 0, bank = 0, volume = 100, expression = 127, pan = 64, wheel = 0, bend = 8192, range = 2, rpn = 0x3FFF;
    bool touch = false;  // Sierra's: how hard a key is struck counts
    bool pedal = false;
  };

  std::shared_ptr<const NoteSong> song;
  std::shared_ptr<const OplBank> bank;
  Chip chip;
  std::array<Voice, kVoices> voices;
  std::array<Channel, 16> channels;
  size_t next = 0;
  int64_t now = 0, clock = 0;
  uint8_t joined = 0, drums = 0;
  int cmfShift = 0;

  State(std::shared_ptr<const NoteSong> s, std::shared_ptr<const OplBank> b, bool quick) : song(std::move(s)), bank(std::move(b)), chip(quick) {}

  void start() {
    chip.reset();
    voices = {}, channels = {};
    next = 0, now = 0, clock = 0, joined = 0, cmfShift = 0;
    chip.write(0x105, 1);  // OPL3
    chip.write(0x104, 0);
    chip.write(0x01, 0x20);
    chip.write(0x08, 0);
    drums = 0;
    if (song->drumMode) drums = 0xC0;  // (its deep vibrato and tremolo, as Creative's driver starts)
    chip.write(0xBD, drums);
    if (!song->events.empty() && song->events.front().kind == 1) chip.write(0x105, 0);  // (songs of register writes are for the first chip)
  }

  static int place(int voice) { return voice % 9 + (voice >= 9 ? 0x100 : 0); }
  static int op(int voice, int which) { return kOperator[voice % 9] + (which ? 3 : 0) + (voice >= 9 ? 0x100 : 0); }

  // How much quieter an operator is made, in the chip's steps of 0.75 dB.
  int level(int raw, const Voice& v) const {
    const Channel& c = channels[size_t(v.channel)];
    const int tl = raw & 63;
    int out;
    if (bank->levels == OplBank::Levels::Miles) {
      static const int graph[16] = {82, 85, 88, 91, 94, 97, 100, 103, 106, 109, 112, 115, 118, 121, 124, 127};
      int vol = c.volume * c.expression * 2 / 256;
      if (vol) ++vol;
      vol = std::min(127, vol) * graph[v.velocity >> 3] * 2 / 256;
      if (vol) ++vol;
      vol = std::min(127, vol);
      out = 63 - (63 - tl) * vol * 2 / 256 - (vol >= 126 ? ((63 - tl) * 2 + 255) / 256 : 0);
    } else if (bank->levels == OplBank::Levels::Micro) {
      out = 63 - (v.velocity * c.volume >> 7) / 2;  // (MicroProse: the loudness alone counts)
    } else if (bank->levels == OplBank::Levels::Sci0) {
      out = 63 - (c.touch ? v.velocity / 2 : 63 - tl);  // (the instrument's own loudness, unless the song says otherwise)
    } else if (bank->levels == OplBank::Levels::Sci1) {
      static const uint8_t touch[64] = {0, 12, 13, 14, 15, 17, 18, 19, 20, 22, 23, 24, 26, 27, 28, 29, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 45, 45, 46,
          47, 48, 49, 50, 51, 52, 52, 53, 54, 54, 55, 56, 56, 57, 58, 59, 59, 59, 60, 60, 60, 61, 61, 61, 62, 62, 62, 62, 63, 63, 63, 63};
      static const uint8_t whole[64] = {0, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 47, 48,
          49, 50, 50, 51, 52, 52, 53, 54, 54, 55, 56, 56, 57, 57, 58, 58, 59, 59, 59, 60, 60, 60, 61, 61, 61, 62, 62, 62, 62, 63, 63, 63};
      const int loud = std::clamp((c.volume / 2 + 1) * (touch[v.velocity / 2] + 1) / 64 - 1, 0, 63);
      out = 63 - whole[loud] * (63 - tl) / 63;
    } else {
      const double x = (v.velocity / 127.0) * (c.volume / 127.0) * (c.expression / 127.0);
      if (x <= 0.0005) return (raw & 0xC0) | 63;
      const double down = (bank->levels == OplBank::Levels::Doom ? 26.0 : 30.0) * -std::log10(x);
      out = tl + int(std::lround(down / 0.75));
    }
    return (raw & 0xC0) | std::clamp(out, 0, 63);
  }

  void setLevel(int i) {
    const Voice& v = voices[size_t(i)];
    if (!v.patch) return;
    if (v.head) {
      const int a = v.patch->pair[0].link & 1, b = v.patch->pair[1].link & 1;
      const OplPair &p = v.patch->pair[0], &q = v.patch->pair[1];
      chip.write(0x40 + op(i, 0), a ? level(p.mod[1], v) : p.mod[1]);
      chip.write(0x40 + op(i, 1), !a && b ? level(p.car[1], v) : p.car[1]);
      chip.write(0x40 + op(i + 3, 0), a && b ? level(q.mod[1], v) : q.mod[1]);
      chip.write(0x40 + op(i + 3, 1), level(q.car[1], v));
      return;
    }
    const OplPair& p = v.patch->pair[v.half];
    chip.write(0x40 + op(i, 0), p.link & 1 ? level(p.mod[1], v) : p.mod[1]);
    chip.write(0x40 + op(i, 1), level(p.car[1], v));
  }

  void setPitch(int i, bool keyOn) {
    Voice& v = voices[size_t(i)];
    if (!v.patch || v.tail) return;
    const Channel& c = channels[size_t(v.channel)];
    const OplPair& p = v.patch->pair[v.half];
    double key = v.pitch + p.shift + (c.bend - 8192) / 8192.0 * c.range;
    if (bank->levels == OplBank::Levels::Doom || !v.patch->joined) while (key < 0) key += 12;
    while (key > 115) key -= 12;
    const double hz = 440.0 * std::pow(2.0, (key - 69) / 12);
    int block = 0;
    double number = hz * (1 << 20) / kChipRate;
    while (number >= 1023.5 && block < 7) number /= 2, ++block;
    const int f = std::clamp(int(std::lround(number)), 0, 1023);
    v.high = uint8_t((keyOn ? 0x20 : 0) | block << 2 | f >> 8);
    chip.write(0xA0 + place(i), f & 255);
    chip.write(0xB0 + place(i), v.high);
  }

  void setSides(int i) {
    const Voice& v = voices[size_t(i)];
    if (!v.patch) return;
    int sides = 0x30;
    if (bank->stereo) {
      const int pan = channels[size_t(v.channel)].pan;
      sides = pan < 36 ? 0x10 : pan > 92 ? 0x20 : 0x30;
    }
    const auto link = [&](int half) { return v.patch->pair[half].link & 15; };
    if (v.head) {
      chip.write(0xC0 + place(i), sides | link(0));
      chip.write(0xC0 + place(i + 3), sides | link(1));
    } else if (!v.tail) {
      chip.write(0xC0 + place(i), sides | link(v.half));
    }
  }

  void setTone(int i, const OplPair& p) {
    const bool shake = channels[size_t(voices[size_t(i)].channel)].wheel >= 64;
    for (int o = 0; o < 2; ++o) {
      const auto& r = o ? p.car : p.mod;
      chip.write(0x20 + op(i, o), r[0] | (shake ? 0x40 : 0));
      chip.write(0x60 + op(i, o), r[2]);
      chip.write(0x80 + op(i, o), r[3]);
      chip.write(0xE0 + op(i, o), r[4] & 7);
    }
  }

  void release(int i) {
    Voice& v = voices[size_t(i)];
    if (v.on && !v.tail) chip.write(0xB0 + place(i), v.high & ~0x20);
    v.on = v.held = false;
    v.since = ++clock;
  }

  void silence(int i) {  // at once, for the next note
    release(i);
    Voice& v = voices[size_t(i)];
    if (v.head) {
      voices[size_t(i + 3)].tail = false;
      joined &= uint8_t(~(1 << (i % 9 + (i >= 9 ? 3 : 0))));
      chip.write(0x104, joined);
    }
    v.head = false, v.patch = nullptr;
  }

  // Which voice a new note takes: one long quiet, else the oldest.
  int choose(bool four) {
    int best = -1;
    int64_t worth = 0;
    for (int i = 0; i < kVoices; ++i) {
      const bool pairs = i % 9 < 6;
      if (four && i % 9 >= 3) continue;
      if (song->drumMode && i >= 6 && i <= 8) continue;
      const auto cost = [&](int j) {
        const Voice& v = voices[size_t(j)];
        if (v.tail && !four) return int64_t(1) << 40;
        return (v.on && !v.held ? int64_t(1) << 32 : v.on ? int64_t(1) << 31 : 0) + v.since;
      };
      int64_t c = cost(i);
      if (four) c = std::max(c, voices[size_t(i)].head ? c : cost(i + 3));
      else if (pairs && !voices[size_t(i)].head) c += 1;
      if (best < 0 || c < worth) best = i, worth = c;
    }
    return best;
  }

  void noteOn(int channel, int key, int velocity) {
    const Channel& c = channels[size_t(channel)];
    const bool drum = channel == 9 && !song->drumMode;
    const OplPatch* patch = drum ? bank->drum(key) : bank->find(c.bank, c.program);
    if (!patch) return;
    if (patch->joined) {
      const int i = choose(true);
      if (i < 0) return;
      silence(i);
      if (!voices[size_t(i)].head) silence(i + 3);
      Voice &v = voices[size_t(i)], &w = voices[size_t(i + 3)];
      v = Voice{true, false, channel, key, patch->fixed >= 0 ? patch->fixed : key, velocity, ++clock, patch, 0, true, false, 0};
      w = v, w.head = false, w.tail = true, w.half = 1;
      joined |= uint8_t(1 << (i % 9 + (i >= 9 ? 3 : 0)));
      chip.write(0x104, joined);
      setTone(i, patch->pair[0]), setTone(i + 3, patch->pair[1]);
      setLevel(i), setSides(i), setPitch(i, true);
      return;
    }
    for (int half = 0; half < patch->pairs; ++half) {
      const int i = choose(false);
      if (i < 0) return;
      silence(i);
      Voice& v = voices[size_t(i)];
      v = Voice{true, false, channel, key, patch->fixed >= 0 ? patch->fixed : key, velocity, ++clock, patch, half, false, false, 0};
      setTone(i, patch->pair[half]);
      setLevel(i), setSides(i), setPitch(i, true);
    }
  }

  void noteOff(int channel, int key) {
    for (int i = 0; i < kVoices; ++i) {
      Voice& v = voices[size_t(i)];
      if (!v.on || v.channel != channel || v.key != key || v.tail) continue;
      if (channels[size_t(channel)].pedal) v.held = true;
      else {
        release(i);
        if (v.head) voices[size_t(i + 3)].on = false, voices[size_t(i + 3)].since = clock;
      }
    }
  }

  // The chip's five drums, as Creative's CMF songs use them (channels 12 to 16).
  void drumMode(int channel, int key, int velocity) {
    static const int bit[5] = {0x10, 0x08, 0x04, 0x02, 0x01}, voice[5] = {6, 7, 8, 8, 7};
    const int d = channel - 11, i = voice[d];
    drums &= uint8_t(~bit[d]);
    chip.write(0xBD, drums);
    if (velocity == 0) return;
    const OplPatch* patch = bank->find(0, channels[size_t(channel)].program);
    if (!patch) return;
    const OplPair& p = patch->pair[0];
    const int down = std::max(0, int(0x25 - std::sqrt(velocity * 16.0)));
    const auto set = [&](int o, const std::array<uint8_t, 5>& r, int level) {
      chip.write(0x20 + o, r[0]), chip.write(0x40 + o, (r[1] & 0xC0) | std::min(63, (r[1] & 63) + level));
      chip.write(0x60 + o, r[2]), chip.write(0x80 + o, r[3]), chip.write(0xE0 + o, r[4] & 7);
    };
    if (d == 0) set(op(i, 0), p.mod, 0), set(op(i, 1), p.car, down);
    else if (d == 1 || d == 3) set(op(i, 1), p.mod, down);  // (their one operator is described by the first half)
    else set(op(i, 0), p.mod, down);
    chip.write(0xC0 + place(i), 0x30 | p.link);
    const double hz = 440.0 * std::pow(2.0, (key - 69) / 12.0);
    int block = 0;
    double number = hz * (1 << 20) / kChipRate;
    while (number >= 1023.5 && block < 7) number /= 2, ++block;
    const int f = std::clamp(int(std::lround(number)), 0, 1023);
    chip.write(0xA0 + place(i), f & 255);
    chip.write(0xB0 + place(i), block << 2 | f >> 8);
    drums |= uint8_t(0x20 | bit[d]);
    chip.write(0xBD, drums);
  }

  void controller(int channel, int number, int value) {
    Channel& c = channels[size_t(channel)];
    const auto each = [&](auto&& run) { for (int i = 0; i < kVoices; ++i) if (voices[size_t(i)].patch && voices[size_t(i)].channel == channel) run(i); };
    if (song->drumMode) {
      if (number == 0x63) drums = uint8_t((drums & 0x3F) | (value & 3) << 6), chip.write(0xBD, drums);
      else if (number == 0x67) drums = uint8_t(value ? drums | 0x20 : drums & 0xC0), chip.write(0xBD, drums);
      return;
    }
    switch (number) {
      case 1:
        c.wheel = value;
        each([&](int i) { const Voice& v = voices[size_t(i)]; setTone(i, v.patch->pair[v.half]); });
        break;
      case 7: c.volume = value; each([&](int i) { if (!voices[size_t(i)].tail) setLevel(i); }); break;
      case 10: c.pan = value; each([&](int i) { setSides(i); }); break;
      case 11: c.expression = value; each([&](int i) { if (!voices[size_t(i)].tail) setLevel(i); }); break;
      case 64:
        c.pedal = value >= 64;
        if (!c.pedal) each([&](int i) { if (voices[size_t(i)].held) { release(i); if (voices[size_t(i)].head) voices[size_t(i + 3)].on = false; } });
        break;
      case 0: if (bank->levels != OplBank::Levels::Miles && value == 0) c.bank = 0; break;
      case 114: if (bank->levels == OplBank::Levels::Miles) c.bank = value; break;
      case 78: c.touch = value != 0; break;
      case 100: c.rpn = (c.rpn & 0x3F80) | value; break;
      case 101: c.rpn = (c.rpn & 0x7F) | value << 7; break;
      case 6: if (c.rpn == 0) c.range = std::clamp(value, 0, 24); break;
      case 120: case 123: each([&](int i) { release(i); }); break;
      case 121: c.expression = 127, c.wheel = 0, c.bend = 8192, c.pedal = false; break;
    }
  }

  void play(const NoteEvent& e) {
    const int ch = e.channel & 15;
    switch (e.kind) {
      case 1: chip.write(e.a, e.b); break;
      case 8: case 9:
        if (song->drumMode && ch >= 11 && (drums & 0x20)) drumMode(ch, e.a, e.kind == 9 ? e.b : 0);
        else if (e.kind == 9 && e.b) noteOn(ch, e.a, e.b);
        else noteOff(ch, e.a);
        break;
      case 11: controller(ch, e.a, e.b); break;
      case 12: channels[size_t(ch)].program = e.a; break;
      case 14:
        channels[size_t(ch)].bend = e.a | e.b << 7;
        for (int i = 0; i < kVoices; ++i) if (const Voice& v = voices[size_t(i)]; v.patch && v.channel == ch && !v.tail) setPitch(i, v.high & 0x20);
        break;
    }
  }

  void quiet() { for (int i = 0; i < kVoices; ++i) if (voices[size_t(i)].on) release(i); }

  // Goes `frames` on; with `out` null only the notes are gone through.
  void run(int16_t* out, int64_t frames) {
    const auto& events = song->events;
    const bool round = song->loopEnd > song->loopStart && song->loopStart >= 0;
    while (frames > 0) {
      while (next < events.size() && events[next].at <= now && !(round && now >= song->loopEnd)) play(events[next++]);
      if (round && now >= song->loopEnd) {
        quiet();
        now = song->loopStart;
        next = size_t(std::lower_bound(events.begin(), events.end(), now, [](const NoteEvent& e, int64_t t) { return e.at < t; }) - events.begin());
        continue;
      }
      int64_t until = next < events.size() ? events[next].at : now + frames;
      if (round) until = std::min(until, song->loopEnd);
      const int64_t n = std::clamp<int64_t>(until - now, 1, frames);
      if (out) chip.render(out, int(n)), out += n * 2;
      now += n, frames -= n;
    }
  }
};

OplSong::OplSong(std::shared_ptr<const NoteSong> song, std::shared_ptr<const OplBank> bank, bool quick)
    : s_(std::make_unique<State>(std::move(song), std::move(bank), quick)) {
  if (s_->song->bank) s_->bank = s_->song->bank;
  if (!s_->bank) s_->bank = plainBank();
  s_->start();
}
OplSong::~OplSong() = default;

void OplSong::restart() { s_->start(); }
void OplSong::render(int16_t* stereo, int frames) { s_->run(stereo, frames); }

void OplSong::skip(int64_t frames) {
  // (The notes alone, then a little that is played unheard, so that what sounds has had its beginning.)
  const int64_t heard = std::min<int64_t>(frames, kRate);
  s_->run(nullptr, frames - heard);
  int16_t rest[2048];
  for (int64_t left = heard; left > 0;) {
    const int n = int(std::min<int64_t>(left, 1024));
    s_->run(rest, n);
    left -= n;
  }
}

} // namespace gamemusic
