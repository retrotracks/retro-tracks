#include "answers.h"

#include "Lzma2Dec.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>

// The file as it is, in the part of the program that is only read: the system brings in the pages that are asked for.
#ifdef ANSWERS_FILE
__asm__(
#ifdef _WIN32
    ".section .rdata,\"dr\"\n"
#else
    ".section .rodata\n"
#endif
    ".global kAnswers\n.balign 16\nkAnswers:\n.incbin \"" ANSWERS_FILE "\"\n.global kAnswersEnd\nkAnswersEnd:\n.byte 0\n"
#ifdef _WIN32
    ".text\n"
#else
    ".previous\n"
#endif
);
extern "C" const uint8_t kAnswers[];
extern "C" const uint8_t kAnswersEnd[];
#endif

namespace gamemusic {
namespace {

// Signs that would break a line or that are no plain text are written as %xx.
std::string safeText(const std::string& raw) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  for (const unsigned char c : raw) {
    if (c >= 0x20 && c < 0x7F && c != '%') out += char(c);
    else out += '%', out += digits[c >> 4], out += digits[c & 15];
  }
  return out;
}

std::string plainText(const std::string& safe) {
  auto digit = [](char c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; };
  std::string out;
  for (size_t i = 0; i < safe.size(); ++i) {
    if (safe[i] == '%' && i + 2 < safe.size()) out += char(digit(safe[i + 1]) << 4 | digit(safe[i + 2])), i += 2;
    else out += safe[i];
  }
  return out;
}

uint32_t u32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

// "GMA4", how many games, how many blocks; then of each game, in order: its print (8 bytes, the first figure first), the
// block it is in, where in it, and its sign (4 bytes each); of each block: where it lies, packed, and how long it is unpacked; then
// the blocks (LZMA2). In a block, once rebuilt() has put its lines together again, of each game: its lines, and an empty one.
constexpr size_t kGame = 20;
struct Shelf {
  const uint8_t* at = nullptr;
  size_t size = 0;
  uint32_t games = 0, blocks = 0;
  const uint8_t* game(uint32_t i) const { return at + 12 + size_t(i) * kGame; }
  const uint8_t* block(uint32_t i) const { return at + 12 + size_t(games) * kGame + size_t(i) * 8; }
};

Shelf shelfAt(const uint8_t* at, size_t size) {
  Shelf s;
  s.at = at, s.size = size;
  if (!at || size < 12 || std::memcmp(at, "GMA4", 4)) return {};
  s.games = u32(at + 4), s.blocks = u32(at + 8);
  if (12 + size_t(s.games) * kGame + size_t(s.blocks) * 8 > size) return {};
  return s;
}

std::atomic<const Shelf*> gShelf{nullptr};  // (a newer one than the built-in; an older one is left where it is: someone may read it)
const Shelf& shelf() {
  if (const Shelf* newer = gShelf.load()) return *newer;
#ifdef ANSWERS_FILE
  static const Shelf one = shelfAt(kAnswers, size_t(kAnswersEnd - kAnswers));
#else
  static const Shelf one;
#endif
  return one;
}

// The lines of a block. Packed, each field of all lines stands together (tools/soundtracks/list_text.py says why and how), and
// what follows from another field is left out: the length of a song that loops (twice through and eight seconds), and in the
// path, as signs 1 to 8, the loop, the length, the title and its number. Empty if it is no such block.
constexpr size_t kFields = 15, kMostText = size_t(64) << 20;
std::string rebuilt(const std::string& packed) {
  size_t at[kFields], end[kFields];
  for (size_t i = 0, from = 0; i < kFields; ++i) {
    const size_t to = i + 1 < kFields ? packed.find('\0', from) : packed.size();
    if (to == std::string::npos) return {};
    at[i] = from, end[i] = to, from = to + 1;
  }
  const auto next = [&](size_t i, std::string& out) {
    if (at[i] >= end[i]) return false;
    const size_t to = std::min(packed.find('\n', at[i]), end[i]);
    out.assign(packed, at[i], to - at[i]);
    at[i] = to + 1;
    return true;
  };
  std::string text, f[kFields], word[8];
  text.reserve(packed.size() * 2);
  while (next(0, f[0])) {
    if (f[0].empty()) { text += '\n'; continue; }
    for (size_t i = 1; i < kFields; ++i) if (!next(i, f[i])) return {};
    // (No song has more than some hours at some hundred thousand samples a second: nothing here overflows.)
    const auto number = [](const std::string& s) { const long long v = std::atoll(s.c_str()); return v > 0 && v < (1ll << 40) ? v : 0; };
    const long long rate = std::min(number(f[4]), 1000000ll), start = number(f[7]), stop = number(f[8]);
    const auto ms = [&](long long v) { return rate > 0 && v > 0 ? std::to_string((v * 1000 + rate / 2) / rate) : std::string(); };
    if (f[2].empty()) {
      if (rate <= 0 || stop <= start) return {};
      f[2] = std::to_string(((2 * stop - start) * 1000 + rate / 2) / rate + 8000);
      f[2].insert(f[2].size() - 3, 1, '.');
    }
    if (const size_t mark = f[11].find('\1'); mark != std::string::npos) f[11].replace(mark, 1, f[0]);
    word[0] = start ? f[7] : "", word[1] = stop ? f[8] : "", word[2] = ms(start), word[3] = ms(stop);
    word[4] = f[2];
    word[4].erase(std::remove(word[4].begin(), word[4].end(), '.'), word[4].end());
    word[4].erase(0, std::min(word[4].find_first_not_of('0'), word[4].size() - 1));
    word[5] = word[7] = f[11];
    word[6] = f[11].substr(f[11].find_last_not_of("0123456789") + 1);
    std::replace(word[7].begin(), word[7].end(), ' ', '_');
    for (size_t i = 0; i < kFields; ++i) {
      if (i) text += '\t';
      if (i != 10) { text += f[i]; continue; }
      for (const char c : f[i]) if (c > 0 && c < 9) text += word[c - 1]; else text += c;
    }
    text += '\n';
    if (text.size() > kMostText) return {};
  }
  return text;
}

// The place of the game with this print.
const uint8_t* gameIn(const Shelf& s, const std::string& print) {
  if (!s.games || print.size() != 16) return nullptr;
  uint8_t key[8];
  for (int i = 0; i < 8; ++i) key[i] = uint8_t(std::strtoul(print.substr(size_t(i) * 2, 2).c_str(), nullptr, 16));
  uint32_t low = 0, high = s.games;
  while (low < high) {
    const uint32_t middle = (low + high) / 2;
    if (std::memcmp(s.game(middle), key, 8) < 0) low = middle + 1;
    else high = middle;
  }
  return low >= s.games || std::memcmp(s.game(low), key, 8) ? nullptr : s.game(low);
}

} // namespace

std::string trackLine(const Track& t) {
  char numbers[200];
  std::snprintf(numbers, sizeof numbers, "%d\t%d\t%.3f\t%d\t%d\t%d\t%.4f\t%lld\t%lld\t%d", t.subsong, t.jingle ? 2 : t.music ? 1 : 0, t.play, t.loops ? 1 : 0, t.sampleRate, t.channels, double(t.gain),
                static_cast<long long>(t.loopStart), static_cast<long long>(t.loopEnd), t.number);
  return std::string(numbers) + "\t" + safeText(t.file) + "\t" + safeText(t.title) + "\t" + safeText(t.artist) + "\t" + safeText(t.album) + "\t" + safeText(t.codec);
}

bool trackFrom(const std::string& line, Track& t) {
  std::vector<std::string> v(1);
  for (const char c : line) if (c == '\t') v.emplace_back(); else v.back() += c;
  if (v.size() < 15) return false;
  t.subsong = std::atoi(v[0].c_str()), t.jingle = v[1] == "2", t.music = v[1] != "0", t.play = std::atof(v[2].c_str()), t.loops = v[3] == "1";
  t.sampleRate = std::atoi(v[4].c_str()), t.channels = std::atoi(v[5].c_str()), t.gain = float(std::atof(v[6].c_str()));
  t.loopStart = std::atoll(v[7].c_str()), t.loopEnd = std::atoll(v[8].c_str()), t.number = std::atoi(v[9].c_str());
  t.file = plainText(v[10]), t.title = plainText(v[11]), t.artist = plainText(v[12]), t.album = plainText(v[13]), t.codec = plainText(v[14]);
  // (Of a list from elsewhere anything may be asked: only what a song can be is taken.)
  if (!(t.play >= 0 && t.play < 1e6) || !(t.gain >= 0 && t.gain < 1000) || t.sampleRate < 0 || t.sampleRate > 768000 || t.channels < 0 || t.channels > 64) return false;
  if (t.loopStart < -1 || t.loopEnd < -1 || t.loopEnd > (int64_t(1) << 40) || t.loopStart > (int64_t(1) << 40)) return false;
  t.samples = int64_t(t.play * t.sampleRate);
  return true;
}

int answerCount() { return int(shelf().games); }

uint32_t answerSign(const std::string& print) {
  const uint8_t* game = gameIn(shelf(), print);
  return game ? std::max<uint32_t>(1, u32(game + 16)) : 0;
}

bool useAnswerLists(const uint8_t* at, size_t size) {
  const Shelf s = shelfAt(at, size);
  if (!s.games) return false;
  gShelf.store(new Shelf(s));
  return true;
}

bool answerFor(const std::string& print, std::vector<Track>* tracks) {
  const Shelf& s = shelf();
  const uint8_t* game = gameIn(s, print);
  if (!game) return false;
  if (!tracks) return true;
  const uint32_t block = u32(game + 8), place = u32(game + 12);
  if (block >= s.blocks) return false;
  const uint32_t from = u32(s.block(block)), size = u32(s.block(block) + 4);
  if (from >= s.size || size > kMostText) return false;
  // (The block last asked for stays: the games of one console lie next to each other.)
  static std::mutex lock;
  static uint32_t had = ~0u;
  static const uint8_t* of = nullptr;
  static std::shared_ptr<const std::string> open;
  std::shared_ptr<const std::string> text;
  {
    std::lock_guard guard(lock);
    if (had == block && of == s.at && place < open->size()) text = open;
  }
  if (!text) {
    auto fresh = std::make_shared<std::string>(size, '\0');
    static const ISzAlloc memory{[](ISzAllocPtr, size_t n) { return std::malloc(n); }, [](ISzAllocPtr, void* p) { std::free(p); }};
    SizeT got = size, in = SizeT(s.size - from);
    ELzmaStatus status;
    if (Lzma2Decode(reinterpret_cast<Byte*>(fresh->data()), &got, s.at + from, &in, 40, LZMA_FINISH_ANY, &status, &memory) != SZ_OK || got != size) return false;
    *fresh = rebuilt(*fresh);
    if (place >= fresh->size()) return false;
    text = fresh;
    std::lock_guard guard(lock);
    had = block, of = s.at, open = text;
  }
  std::vector<Track> out;
  for (size_t i = place; i < text->size();) {
    size_t to = text->find('\n', i);
    if (to == std::string::npos) to = text->size();
    if (to == i) break;
    Track t;
    if (!trackFrom(text->substr(i, to - i), t)) return false;
    out.push_back(std::move(t));
    i = to + 1;
  }
  *tracks = std::move(out);
  return true;
}

} // namespace gamemusic
