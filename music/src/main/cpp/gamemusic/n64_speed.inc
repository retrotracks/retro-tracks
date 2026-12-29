// The speed a game sets on the console's sound output (included by n64_music.cpp).
//
// The standard library's instruments have a speed written beside them, but the library never looks at it: a note is a step
// through its sample for every sample put out, so what counts is what the game handed to osAiSetFrequency. Most games agree
// with their instruments. Some don't: Turok 2 and 3 say 44,100 and run at 22,050 (an octave), Body Harvest and SpaceStation
// Silicon Valley say 44,100 and run at 32,000. Checked with tools/soundtracks/n64_speed.py (each sample's own pitch beside
// the key its bank gives it) and tuning_check.py (how far songs lie from A = 440).
//
// Told by the program: the function that writes the output's two speed registers (0xA4500010 and 14), where that code runs
// in memory (the calls around it have to meet the functions around it), who calls it, and the number they hand over. Or by
// the library's little block for its audio manager: speed, frames a piece, room for commands.

const std::array<int, 14> kSpeeds = {8000, 11025, 16000, 18900, 19200, 22000, 22050, 24000, 26800, 28800, 32000, 36000, 44100, 48000};
bool usualSpeed(uint32_t v) { return std::find(kSpeeds.begin(), kSpeeds.end(), int(v)) != kSpeeds.end(); }

// The number given to the speed function, when all of its callers give the same one; 0 = not told.
int handedSpeed(const std::vector<uint32_t>& w) {
  const size_t n = w.size();
  constexpr uint32_t kReturn = 0x03E00008, kCall = 3;
  auto behind = [&](size_t end) { size_t k = end + 2; while (k < n && !w[k]) ++k; return k; };
  std::set<size_t> functions;
  for (size_t i = 0x400; i + 1 < n; ++i) {
    if ((w[i] >> 16 & 0xFFE0) != 0x3C00 || (w[i] & 0xFFFF) != 0xA450) continue;
    const uint32_t r = w[i] >> 16 & 31;
    for (size_t j = i + 1; j < std::min(n, i + 40); ++j) {
      const uint32_t op = w[j] >> 26;
      if ((op != 9 && op != 13 && op != 0x2B) || (w[j] >> 21 & 31) != r || (w[j] & 0xFFFF) != 0x10) continue;
      size_t k = i;
      while (k > 0x400 && i - k < 200 && w[k] != kReturn) --k;
      if (w[k] == kReturn) functions.insert(behind(k));
      break;
    }
  }
  if (functions.size() > 12) return 0;
  int speed = 0;
  for (const size_t f : functions) {
    if (scanStopped()) return 0;
    const size_t lo = std::max<size_t>(0x400, f > 0x20000 ? f - 0x20000 : 0), hi = std::min(n, f + 0x20000);
    // (Called places are counted in words from the start of the console's 8 MB of memory; the cartridge's from its own.)
    constexpr uint32_t kMemory = 0x200000, kImage = 0x100000;
    std::vector<uint32_t> targets, starts;
    for (size_t i = lo; i < hi; ++i) {
      if (w[i] >> 26 == kCall && (w[i] & 0x3FFFFFF) < kMemory) targets.push_back(w[i] & 0x3FFFFFF);
      if (w[i] == kReturn) starts.push_back(uint32_t(std::min<size_t>(behind(i), kImage)));
    }
    std::sort(targets.begin(), targets.end()), targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
    std::vector<uint16_t> shifts(kMemory + kImage + 1);
    for (const uint32_t t : targets) for (const uint32_t s : starts) ++shifts[t + kImage - s];
    const auto best = std::max_element(shifts.begin(), shifts.end());
    if (*best < 12) continue;
    const int64_t base = (best - shifts.begin()) - int64_t(kImage);
    int told = 0;
    bool clear = true;
    const uint32_t call = kCall << 26 | (uint32_t(int64_t(f) + base) & 0x3FFFFFF);
    for (size_t i = 0x400; i + 1 < n && clear; ++i) {
      if (w[i] != call) continue;
      // (The place behind the call is still done before it.)
      uint32_t given = 0;
      for (int back = -1; back < 12 && !given; ++back) {
        const uint32_t x = w[size_t(int64_t(i) - back)], op = x >> 26;
        if (!back) continue;
        if (back > 0 && (op == kCall || x == kReturn)) break;
        if ((op == 9 || op == 13) && (x >> 16 & 31) == 4) { if (!(x >> 21 & 31)) given = x & 0xFFFF; break; }
        if (((op >= 8 && op <= 15) || (op >= 32 && op <= 38)) && (x >> 16 & 31) == 4) break;
        if (op == 0 && (x >> 11 & 31) == 4 && x) break;
      }
      if (!usualSpeed(given) || (told && told != int(given))) clear = false;
      told = int(given);
    }
    // (Another function can write to those places too, and is called with something else: Battlezone.)
    if (!clear || !told) continue;
    if (speed && speed != told) return 0;
    speed = told;
  }
  return speed;
}

// The audio manager's block {speed, 1 to 4, room for commands}, as the program writes it or as it lies in its data; 0 =
// none, or more than one speed.
int blockSpeed(const std::vector<uint32_t>& w) {
  const size_t n = w.size();
  std::set<int> speeds;
  for (size_t i = 0x400; i + 4 < n; ++i) {
    const uint32_t x = w[i];
    if (usualSpeed(x) && w[i + 1] >= 1 && w[i + 1] <= 4 && w[i + 2] >= 0x400 && w[i + 2] <= 0x8000 && w[i + 2] % 16 == 0) speeds.insert(int(x));
    if (((x >> 21) != 0x120 && (x >> 21) != 0x1A0) || !usualSpeed(x & 0xFFFF)) continue;  // addiu / ori r, zero, speed
    const uint32_t r = x >> 16 & 31;
    for (size_t j = i + 1; j < std::min(n, i + 40); ++j) {
      const uint32_t y = w[j], op = y >> 26;
      if (op == 0x2B && (y >> 16 & 31) == r) {
        const uint32_t on = y >> 21 & 31, at = y & 0xFFFF;
        std::map<uint32_t, uint32_t> holds;
        bool frames = false, room = false;
        for (size_t k = i > 440 ? i - 40 : 0x400; k < std::min(n, j + 40); ++k) {
          const uint32_t z = w[k];
          if ((z >> 21) == 0x120 || (z >> 21) == 0x1A0) holds[z >> 16 & 31] = z & 0xFFFF;
          if (z >> 26 != 0x2B || (z >> 21 & 31) != on) continue;
          const uint32_t from = ((z & 0xFFFF) - at) & 0xFFFF, v = holds.count(z >> 16 & 31) ? holds[z >> 16 & 31] : 0;
          if (from == 4 && v >= 1 && v <= 4) frames = true;
          if (from == 8) room = true;
        }
        if (frames && room) speeds.insert(int(x & 0xFFFF));
        break;
      }
      if ((op == 9 || op == 13 || op == 15 || op == 35) && (y >> 16 & 31) == r) break;
    }
  }
  return speeds.size() == 1 ? *speeds.begin() : 0;
}

// Games that load the speed from somewhere this doesn't follow. Told by their instruments' pitch (every one the same way
// off, and right at this speed): Itoi Shigesato no Bass Tsuri; Mario no Photopie and Knife Edge, whose code also names it.
int heardSpeed(const N64Rom& rom) {
  static const std::pair<const char*, int> kHeard[] = {
      {"NIBJ", 32000}, {"NMPJ", 22050}, {"NKEE", 32000}, {"NKEP", 32000}, {"NKEJ", 32000}};
  for (const auto& [code, speed] : kHeard) if (rom.size() > 0x40 && !std::memcmp(rom.at(0x3B), code, 4)) return speed;
  return 0;
}

int outputSpeed(const N64Rom& rom) {
  if (const int heard = heardSpeed(rom)) return heard;
  auto wordsOf = [&](size_t from, size_t size) {
    std::vector<uint32_t> w(size / 4);
    for (size_t i = 0; i < w.size(); ++i) w[i] = be32(rom.at(from + i * 4));
    return w;
  };
  const std::vector<uint32_t> code = wordsOf(0, std::min<size_t>(rom.size(), 0x400000));
  if (const int speed = handedSpeed(code)) return speed;
  return blockSpeed(code);
}
