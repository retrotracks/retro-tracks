// PlayStation 1 songs kept as notes: Sony's ("SEQ" and "SEP" with "VAB" instruments). Both begin with a word of their own
// wherever they lie, in a file or in a game's archive, so the whole disc is walked once; then every song gets the bank
// whose instruments its notes ask for, the one lying nearest first. Songs are named by their places on the disc:
// "@disc/@score~notes~v0~<song>-<size>~<head>-<size>~<body>-<size>.ps2score" (opened by foundScore, notes.cpp).
#include "readers.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>

namespace gamemusic {

std::vector<uint8_t> squareUnpacked(const std::vector<uint8_t>& packed);
std::vector<uint8_t> armsUnpacked(const std::vector<uint8_t>& packed, size_t* used);

namespace {

struct Bank {
  bool plain = false;  // "SShd", for "SSsq" songs
  int64_t at = 0, body = -1;
  std::vector<std::pair<int64_t, int64_t>> parts;  // when the sounds lie in several pieces
  VabHead head;
  std::vector<uint8_t> bytes;
  int64_t squeezed = 0;  // how long its head is on the disc, when that is not Sony's own
};
struct Song {
  bool plain = false;
  int64_t bank = -1;  // where its bank is, when that is said
  bool packed = false;  // `bytes` is what comes out
  int64_t at = 0, size = 0;
  int count = 0;
  std::vector<uint8_t> bytes;
};

// Square's: a song, or a collection of sounds with the numbers they go by.
struct Akao {
  int64_t at = 0, size = 0;
  int number = 0, first = 0, count = 0;  // (of a song: number is its own, first the collection it asks for)
  int64_t inside = -1, whole = 0;        // of a song packed in a file: where it begins once unpacked, and how long it is
  bool old = false;                      // collections that are laid over one another: the shared one, then the song's
  int64_t also = -1, more = 0;           // of a collection in two files: its sounds, behind the list of them
};

std::vector<uint8_t> piece(Source& disc, int64_t at, int64_t size) {
  std::vector<uint8_t> data;
  if (at < 0 || size <= 0 || at >= disc.size()) return data;
  data.resize(size_t(std::min(size, disc.size() - at)));
  if (!disc.read(at, data.data(), data.size())) data.clear();
  return data;
}

// Sixteen bytes of PlayStation sound: a filter of at most 4, a shift of at most 12, a mark below 8.
bool soundBlock(const uint8_t* b) { return b[0] >> 4 <= 4 && (b[0] & 15) <= 12 && b[1] < 8; }

// Do the bank's sounds lie here (0 to 1)? Each begins with sound (mostly after sixteen empty bytes) where the one before ends.
double fits(Source& disc, int64_t at, const VabHead& head) {
  if (at < 0 || at + head.body > disc.size()) return 0;
  int good = 0, all = 0;
  uint8_t b[64];
  for (size_t i = 0; i < head.starts.size(); ++i) {
    const int64_t from = head.starts[i], to = i + 1 < head.starts.size() ? head.starts[i + 1] : head.body;
    if (to - from < 48) continue;  // (left out, or too short to say anything)
    // (The first few and then some of the rest: a wrong place is seen at once.)
    if (all >= 12 && i % 4) continue;
    ++all;
    if (!disc.read(at + from, b, 48)) continue;
    bool ok = soundBlock(b) && soundBlock(b + 16) && soundBlock(b + 32) && std::any_of(b + 16, b + 48, [](uint8_t v) { return v != 0; });
    if (ok && disc.read(at + to - 16, b, 16)) ok = soundBlock(b) || b[2] == 0x77 || std::all_of(b, b + 16, [&](uint8_t v) { return v == b[15]; });
    if (ok && from >= 16 && disc.read(at + from - 16, b, 16)) ok = b[1] & 1 || b[2] == 0x77 || std::all_of(b, b + 16, [&](uint8_t v) { return v == b[15]; });
    good += ok;
    if (all == 3 && good == 0) return 0;
  }
  return all ? double(good) / all : 0;
}

// Naughty Dog's levels (Crash Bandicoot, .NSF) keep a bank's sounds in pieces of 64 KB, each an entry with a number of its
// own; the entry of a level's songs says which: how many songs, the bank's number, the pieces' numbers.
struct Waves {
  struct Piece { int64_t at, size; };
  std::map<std::pair<const Entry*, uint32_t>, Piece> pieces;
  struct Songs { const Entry* file; int64_t at, end; std::vector<uint32_t> numbers; };
  std::vector<Songs> songs;
  void look(Source& disc, const Entry* file, int64_t at, const uint8_t* h) {
    if (le32(h + 8) == 14 && le32(h + 12) == 2 && le32(h + 16) == 0x1c && le32(h + 20) == 0x24 && le32(h + 32) <= 0x10000) pieces[{file, le32(h + 4)}] = {at + 0x24, int64_t(le32(h + 32))};
    if (le32(h + 8) != 13 || le32(h + 12) < 2 || le32(h + 12) > 40) return;
    const auto words = piece(disc, at, 16 + (int64_t(le32(h + 12)) + 1) * 4 + 36);
    const size_t first = 16 + (size_t(le32(h + 12)) + 1) * 4;
    if (words.size() < first + 36) return;
    Songs s{file, at, at + int64_t(le32(&words[first - 4])), {}};
    for (size_t i = 2; i < 9; ++i) s.numbers.push_back(le32(&words[first + i * 4]));
    songs.push_back(std::move(s));
  }
  std::vector<std::pair<int64_t, int64_t>> of(int64_t bank) const {
    std::vector<std::pair<int64_t, int64_t>> parts;
    for (const Songs& s : songs) {
      if (bank < s.at || bank >= s.end) continue;
      for (const uint32_t number : s.numbers) if (const auto p = pieces.find({s.file, number}); p != pieces.end()) parts.push_back({p->second.at, p->second.size});
      break;
    }
    return parts;
  }
};

std::string named(const std::string& path) {
  const size_t from = path.rfind('/') + 1, dot = path.rfind('.');
  return path.substr(from, dot != std::string::npos && dot > from ? dot - from : std::string::npos);
}
std::string stem(const std::string& path) { return lowerCase(named(path)); }
// How much of two files' names is the same from the end on: Tomba!'s song S_AR010X goes with the bank SND001_X (an
// underscore stands for any digit). Nothing when what is the same says nothing.
int sameEnd(const std::string& a, const std::string& b) {
  size_t n = 0;
  bool number = false;
  while (n < a.size() && n < b.size()) {
    const char x = a[a.size() - 1 - n], y = b[b.size() - 1 - n];
    const bool digit = std::isdigit(static_cast<unsigned char>(x)) || std::isdigit(static_cast<unsigned char>(y));
    if (x != y && !(digit && (x == '_' || y == '_'))) break;
    number |= digit, ++n;
  }
  return n >= (number ? 2u : 3u) ? int(std::min<size_t>(n, 5)) : 0;
}
std::string folder(const std::string& path) { return path.substr(0, path.rfind('/') == std::string::npos ? 0 : path.rfind('/')); }

// The disc's own files by their place (not what lies inside archives).
struct Places {
  explicit Places(Container& container) {
    for (const Entry& e : container.files()) if (e.size > 0 && e.path.find("/@") == std::string::npos) files.push_back(&e);
    std::stable_sort(files.begin(), files.end(), [](const Entry* a, const Entry* b) { return a->offset < b->offset; });
  }
  const Entry* at(int64_t place) const {
    auto next = std::upper_bound(files.begin(), files.end(), place, [](int64_t p, const Entry* e) { return p < e->offset; });
    return next != files.begin() && place < (*(next - 1))->offset + (*(next - 1))->size ? *(next - 1) : nullptr;
  }
  std::vector<const Entry*> files;
};

int numberIn(const Entry* file) {
  const std::string name = file ? stem(file->path) : "";
  size_t at = name.size();
  while (at > 0 && std::isdigit(static_cast<unsigned char>(name[at - 1]))) --at;
  return at < name.size() && name.size() - at < 6 ? std::atoi(name.c_str() + at) : 0x10000;
}

// Final Fantasy VII: every room's file (.DAT) is packed, its songs among the rest; the instruments are two files.
void packedSongs(Container& container, Source& disc, const Places& places, std::vector<Akao>& songs, std::vector<Akao>& sets) {
  const Entry *list = container.find("SOUND/INSTR.DAT"), *sounds = container.find("SOUND/INSTR.ALL");
  if (!list || !sounds || list->size > 0x4000) return;
  Akao set;
  set.at = list->offset, set.size = list->size, set.also = sounds->offset, set.more = sounds->size, set.count = 128;
  sets.push_back(set);
  std::set<std::pair<int, int64_t>> seen;
  for (const Entry* e : places.files) {
    if (scanStopped()) return;
    if (e->size < 64 || e->size > (400 << 10) || lowerCase(e->path.substr(e->path.rfind('.') + 1)) != "dat") continue;
    const auto packed = piece(disc, e->offset, e->size);
    if (packed.size() < 64 || int64_t(le32(packed.data())) + 4 != e->size) continue;
    const auto all = squareUnpacked(packed);
    for (size_t at = 0; at + 96 <= all.size(); at += 1) {
      if (std::memcmp(&all[at], "AKAO", 4) != 0) continue;
      const std::vector<uint8_t> head(all.begin() + std::ptrdiff_t(at), all.begin() + std::ptrdiff_t(at) + 96);
      const int kind = akaoKind(head);
      if (kind != 3 && kind != 5) continue;
      Akao a;
      a.at = e->offset, a.size = e->size, a.number = akaoNumber(head), a.first = a.number;
      a.inside = int64_t(at), a.whole = std::min<int64_t>(akaoSize(head), int64_t(all.size() - at));
      // (Seven hundred rooms, some ninety songs.)
      if (seen.insert({a.number, a.whole}).second) songs.push_back(a);
    }
  }
}

uint32_t half(const std::vector<uint8_t>& d, size_t p) { return p + 2 <= d.size() ? uint32_t(d[p] | d[p + 1] << 8) : 0; }
uint32_t whole(const std::vector<uint8_t>& d, size_t p) { return half(d, p) | half(d, p + 2) << 16; }

// Parasite Eve: its sound sets have no number of their own. The game keeps a table of where each begins (in sectors, one
// after another), and every place's file has a list of its songs: how long, where in the file, which set, which song.
std::map<int, const Akao*> akaoTable(Source& disc, const std::vector<Akao>& sets) {
  std::map<int, const Akao*> table;
  std::vector<const Akao*> own;
  for (const Akao& a : sets) if (a.old && a.first == 32 && a.at % 2048 == 0) own.push_back(&a);
  std::sort(own.begin(), own.end(), [](const Akao* a, const Akao* b) { return a->at < b->at; });
  if (own.size() < 16) return table;
  const auto head = piece(disc, 0, std::min<int64_t>(disc.size(), 4 << 20));
  const auto value = [&](size_t p) { return p + 2 <= head.size() ? int64_t(half(head, p)) : -1; };
  for (size_t p = 512; p + 1024 < head.size(); p += 2) {
    bool same = true;
    for (size_t i = 1; i < 8 && same; ++i) same = value(p + i * 2) - value(p) == (own[i]->at - own[0]->at) / 2048;
    if (!same) continue;
    // The table begins with 0, the set every song shares.
    int before = 0;
    while (before < 100 && value(p - size_t(before) * 2) > 0) ++before;
    const int64_t base = own[0]->at - value(p) * 2048;
    for (int i = 0; i < 256; ++i) {
      const int64_t from = value(p + size_t(i) * 2 - size_t(before) * 2), next = value(p + size_t(i) * 2 - size_t(before) * 2 + 2);
      if (next < from) break;
      if (next == from) continue;
      for (const Akao& a : sets) if (a.old && a.at == base + from * 2048) table[i] = &a;
    }
    break;
  }
  return table;
}
const Akao* akaoListed(Source& disc, const Akao& song, const std::map<int, const Akao*>& table) {
  const auto file = piece(disc, song.at, std::min<int64_t>(disc.size() - song.at, 0x40000));
  const uint32_t length = uint32_t(song.size);
  for (size_t p = 0; p + 12 <= file.size(); p += 4) {
    if (whole(file, p) != length) continue;
    const int64_t begin = song.at - int64_t(whole(file, p + 4));
    const auto set = table.find(int(half(file, p + 8)));
    if (begin > 0 && begin % 2048 == 0 && set != table.end()) return set->second;
  }
  return nullptr;
}

void akaoTracks(Container& container, Source& disc, const std::vector<Akao>& songs, const std::vector<Akao>& sets, const std::vector<int64_t>& lists, std::vector<Track>& tracks) {
  const bool say = std::getenv("PSXSAY");
  std::set<uint64_t> seen;
  const std::map<int, const Akao*> table = sets[0].old && sets[0].also < 0 ? akaoTable(disc, sets) : std::map<int, const Akao*>();
  if (say && !table.empty()) std::fprintf(stderr, "akao: a table of %zu sets\n", table.size());
  for (const Akao& song : songs) {
    if (scanStopped()) return;
    auto notes = piece(disc, song.at, song.size);
    if (song.inside >= 0) {
      notes = squareUnpacked(notes);
      notes = song.inside + song.whole <= int64_t(notes.size()) ? std::vector<uint8_t>(notes.begin() + song.inside, notes.begin() + song.inside + song.whole) : std::vector<uint8_t>();
    }
    uint64_t print = 1469598103934665603u;
    for (uint8_t c : notes) print = (print ^ c) * 1099511628211u;
    if (notes.empty() || !seen.insert(print).second) continue;
    // The collection it names (the nearest copy), and one for every other range of numbers: those every song shares.
    std::map<int, const Akao*> others;
    const Akao* own = nullptr;
    const auto away = [&](const Akao& a) { return std::llabs(a.at - song.at); };
    if (!table.empty()) own = akaoListed(disc, song, table);
    else for (const Akao& a : sets) if (a.number == song.first && a.number < 0x10000 && (!own || away(a) < away(*own))) own = &a;
    for (const Akao& a : sets) {
      if (own && !own->old && a.first < own->first + own->count && own->first < a.first + a.count) continue;
      if (own && own->old && a.first >= own->first) continue;
      const Akao*& best = others[a.first];
      if (!best || a.number < best->number || (a.number == best->number && away(a) < away(*best))) best = &a;
    }
    std::vector<const Akao*> use;
    if (sets[0].old) {
      // (The wrong instruments are worse than no song.)
      const bool told = own || sets[0].also >= 0 || std::any_of(others.begin(), others.end(), [&](const auto& o) { return o.first > 0 && o.first < 128 && away(*o.second) < (4 << 20); });
      if (!told) continue;
      for (const auto& [first, a] : others) if (use.size() < 7) use.push_back(a);
      if (own) use.push_back(own);
      others.clear();
    } else if (own) {
      use.push_back(own);
    }
    for (const auto& [first, a] : others) {
      if (use.size() >= 6) break;
      if (std::none_of(use.begin() + (own ? 1 : 0), use.end(), [&](const Akao* u) { return a->first < u->first + u->count && u->first < a->first + a->count; })) use.push_back(a);
    }
    std::string text = song.inside >= 0 ? "k1" : "k0";
    char two[48];
    const auto place = [&](const Akao& a) { std::snprintf(two, sizeof two, "~%llx-%llx", static_cast<long long>(a.at), static_cast<long long>(a.size)), text += two; };
    place(song);
    if (song.inside >= 0) std::snprintf(two, sizeof two, "~%llx-%llx", static_cast<long long>(song.inside), static_cast<long long>(song.whole)), text += two;
    for (const Akao* a : use) {
      place(*a);
      if (a->also >= 0) std::snprintf(two, sizeof two, "~%llx-%llx", static_cast<long long>(a->also), static_cast<long long>(a->more)), text += two;
    }
    // The game's sound effects, when the song sets some of them off, and the sounds that lie nearest to them.
    uint32_t orders = 0;
    if (akaoStrikes(notes, orders) && !lists.empty()) {
      const int64_t at = *std::min_element(lists.begin(), lists.end(), [&](int64_t a, int64_t b) { return std::llabs(a - song.at) < std::llabs(b - song.at); });
      const Akao* bank = nullptr;
      for (const Akao& a : sets) if (!a.old && a.first == 0 && (!bank || std::llabs(a.at - at) < std::llabs(bank->at - at))) bank = &a;
      if (const int64_t size = akaoEffects(piece(disc, at, 0x810)); size && bank) {
        Akao list;
        list.at = at, list.size = std::min(size, disc.size() - at);
        place(list), place(*bank);
      }
    }
    if (say) std::fprintf(stderr, "wider orders of song %d: %08x\n", song.number, orders);
    const std::string path = std::string(kWholeDisc) + "/@score~notes~" + text + ".ps2score";
    const auto score = openScore(container, path);
    const size_t before = tracks.size();
    if (score) scoreTrack(path, score, psxTitle(container, text, std::to_string(song.number)), tracks);
    if (say) std::fprintf(stderr, "akao song %d at %llx+%llx asks for %d: %s%s\n", song.number, static_cast<long long>(song.at), static_cast<long long>(song.size), song.first, own ? "there" : "MISSING", tracks.size() > before ? "" : score ? ", hardly a note" : ", not read");
  }
}

// Square's other driver: every song names its banks by number, the nearest copy of each is taken.
struct Smds { int64_t at, size; int key; };
void smdsTracks(Container& container, Source& disc, const std::vector<Smds>& songs, const std::vector<Smds>& banks, std::vector<Track>& tracks) {
  const bool say = std::getenv("PSXSAY");
  std::set<uint64_t> seen;
  int number = 0;
  for (const Smds& song : songs) {
    if (scanStopped()) return;
    const auto notes = piece(disc, song.at, song.size);
    uint64_t print = 1469598103934665603u;
    for (uint8_t c : notes) print = (print ^ c) * 1099511628211u;
    if (notes.empty() || !seen.insert(print).second) continue;
    std::string text = "x0", missing;
    char two[48];
    const auto place = [&](const Smds& s) { std::snprintf(two, sizeof two, "~%llx-%llx", static_cast<long long>(s.at), static_cast<long long>(s.size)), text += two; };
    place(song);
    int found = 0;
    for (const int key : smdsBanks(notes)) {
      const Smds* best = nullptr;
      for (const Smds& b : banks) if (b.key == key && (!best || std::llabs(b.at - song.at) < std::llabs(best->at - song.at))) best = &b;
      if (!best) missing += " " + std::to_string(key);
      else if (found < 8) place(*best), ++found;
    }
    const std::string path = std::string(kWholeDisc) + "/@score~notes~" + text + ".ps2score";
    const auto score = found ? openScore(container, path) : nullptr;
    double played = 0, used = 0;
    if (score) scoreFit(*score, played, used);
    ++number;
    if (say) std::fprintf(stderr, "smds song %d at %llx (%s): %s, %.2f of its notes, no bank%s\n", number, static_cast<long long>(song.at), smdsTitle(notes).c_str(), score ? "read" : "NOT READ", played, missing.c_str());
    if (played >= 0.7) scoreTrack(path, score, psxTitle(container, text, std::to_string(number)), tracks);
  }
}

// tri-Ace's: every song has a number and its own instruments behind it; those that many songs share stand by themselves near
// the front of the disc, as do the ones of short pieces that come without any.
void aceTracks(Container& container, Source& disc, const std::vector<Smds>& songs, const std::vector<Smds>& banks, std::vector<Track>& tracks) {
  const bool say = std::getenv("PSXSAY");
  Smds common{0, 0, 0};
  constexpr int kPart = 1 << 20;
  for (int64_t at = 0; at < std::min<int64_t>(disc.size(), 64 << 20) && !common.size; at += kPart) {
    if (scanStopped()) return;
    const auto part = piece(disc, at, kPart);
    for (size_t p = 0; p + 12 <= part.size(); p += 2048) {
      static constexpr uint8_t kShared[6] = {0x14, 0, 1, 0, 0, 0};
      if (std::memcmp(&part[p + 6], kShared, 6) != 0) continue;
      const int64_t size = aceBankSize({part.begin() + std::ptrdiff_t(p), part.begin() + std::ptrdiff_t(p + 12)});
      const auto end = size ? piece(disc, at + int64_t(p) + (part[p + 4] | part[p + 5] << 8) - 4, 4) : std::vector<uint8_t>{};
      if (end != std::vector<uint8_t>(4, 0xFF)) continue;
      common = {at + int64_t(p), size, 0};
      break;
    }
  }
  if (say) std::fprintf(stderr, "tri-Ace's shared instruments: %llx, %llx long\n", static_cast<long long>(common.at), static_cast<long long>(common.size));
  std::set<uint64_t> seen;
  // (Some songs are there more than once, and not every copy has its instruments behind it.)
  for (const bool alone : {false, true}) {
    for (size_t i = 0; i < songs.size(); ++i) {
      if (scanStopped()) return;
      if (alone == (banks[i].size > 0) || (alone && !common.size)) continue;
      const auto notes = aceOpened(piece(disc, songs[i].at, songs[i].size));
      uint64_t print = 1469598103934665603u;
      for (uint8_t c : notes) print = (print ^ c) * 1099511628211u;
      if (notes.empty() || !seen.insert(print).second) continue;
      std::string text = "y0";
      char two[48];
      for (const Smds& s : {songs[i], banks[i], common}) if (s.size) std::snprintf(two, sizeof two, "~%llx-%llx", static_cast<long long>(s.at), static_cast<long long>(s.size)), text += two;
      const std::string path = std::string(kWholeDisc) + "/@score~notes~" + text + ".ps2score";
      const auto score = openScore(container, path);
      if (say) std::fprintf(stderr, "tri-Ace song %d at %llx: %s\n", aceNumber(notes), static_cast<long long>(songs[i].at), score ? alone ? "read, with the shared instruments" : "read" : "NOT READ");
      if (score) scoreTrack(path, score, "Song " + std::to_string(aceNumber(notes)), tracks);
    }
  }
}

// HeartBeat's: every song names its banks by number; the banks are kept in one place, or behind the song itself.
struct Heart { int64_t at; HeartHead head; };
void heartTracks(Container& container, Source& disc, const std::vector<Heart>& songs, const std::vector<Heart>& banks, std::vector<Track>& tracks) {
  const bool say = std::getenv("PSXSAY");
  std::set<uint64_t> seen;
  for (const Heart& song : songs) {
    if (scanStopped()) return;
    const auto notes = piece(disc, song.at + 60, song.head.song);
    uint64_t print = 1469598103934665603u;
    for (uint8_t c : notes) print = (print ^ c) * 1099511628211u;
    if (notes.empty() || !seen.insert(print).second) continue;
    std::string text = "b" + std::to_string(song.head.volume);
    char two[48];
    const auto place = [&](int64_t at, int64_t size) { std::snprintf(two, sizeof two, "~%llx-%llx", static_cast<long long>(at), static_cast<long long>(size)), text += two; };
    place(song.at + 60, song.head.song);
    int found = 0;
    for (int i = 0; i < 4; ++i) {
      const HeartHead::Bank* best = song.head.banks[i].tones ? &song.head.banks[i] : nullptr;
      int64_t base = song.at;
      if (!best && song.head.banks[i].number != 0xFFFF) for (const Heart& h : banks) for (const auto& b : h.head.banks) {
        if (b.number != song.head.banks[i].number || !b.tones) continue;
        if (!best || std::llabs(h.at - song.at) < std::llabs(base - song.at)) best = &b, base = h.at;
      }
      if (best) place(base + best->at + best->sounds, best->tones), place(base + best->at, best->sounds), ++found;
      else place(0, 0), place(0, 0);
    }
    if (!found) continue;
    const std::string path = std::string(kWholeDisc) + "/@score~notes~" + text + ".ps2score";
    const auto score = openScore(container, path);
    const size_t before = tracks.size();
    if (score) scoreTrack(path, score, "Song " + std::to_string(song.head.number), tracks);
    if (say) std::fprintf(stderr, "heart song %d at %llx, %d banks%s\n", song.head.number, static_cast<long long>(song.at), found, tracks.size() > before ? "" : ": not read");
  }
}

// Dino Crisis: a file is a list of parts (what it is, how long, where it goes), each on a sector of its own: 3 a bank, 4 its
// sounds, 5 a song for the bank before it.
void gianSongs(Container& container, Source& disc, const Places& places, std::vector<Track>& tracks) {
  const bool say = std::getenv("PSXSAY");
  std::set<uint64_t> seen;
  for (const Entry* file : places.files) {
    if (scanStopped()) return;
    if (file->size < 6144 || file->size > (8 << 20)) continue;
    const auto list = piece(disc, file->offset, 2048);
    struct Part { uint32_t kind, size, to; int64_t at; };
    std::vector<Part> parts;
    int64_t at = file->offset + 2048;
    bool ended = false;
    for (size_t i = 0; i + 16 <= list.size(); i += 16) {
      if (std::memcmp(&list[i], "dummy header", 12) == 0) { ended = true; break; }
      const Part p{le32(&list[i]), le32(&list[i + 4]), le32(&list[i + 8]), at};
      if (p.kind > 32 || p.size > (4u << 20)) break;
      parts.push_back(p), at += (int64_t(p.size) + 2047) / 2048 * 2048;
    }
    if (!ended) continue;
    const Part *head = nullptr, *body = nullptr;
    int number = 0;
    const long count = std::count_if(parts.begin(), parts.end(), [](const Part& p) { return p.kind == 5; });
    for (const Part& p : parts) {
      if (p.kind == 3) head = &p, body = nullptr;
      if (p.kind == 4) body = &p;
      if (p.kind != 5) continue;
      ++number;
      const auto notes = piece(disc, p.at, p.size);
      uint64_t print = 1469598103934665603u;
      for (uint8_t c : notes) print = (print ^ c) * 1099511628211u;
      if (!head || !body || notes.empty() || !seen.insert(print).second) continue;
      char text[200];
      std::snprintf(text, sizeof text, "d0~%llx-%x~%llx-%x~%llx-%x~%x-1", static_cast<long long>(p.at), p.size, static_cast<long long>(head->at), head->size, static_cast<long long>(body->at), body->size, head->to);
      const std::string path = std::string(kWholeDisc) + "/@score~notes~" + text + ".ps2score";
      const auto score = openScore(container, path);
      double played = 0, share = 0;
      if (score) scoreFit(*score, played, share);
      if (say) std::fprintf(stderr, "song in %s: %s, %.2f of its notes\n", file->path.c_str(), score ? "read" : "NOT READ", played);
      if (played >= 0.7) scoreTrack(path, score, psxTitle(container, text, count > 1 ? std::to_string(number) : "0"), tracks);
    }
  }
}

// Crash Team Racing: a file with every song, its instruments in a few of the banks. Two short songs are there in nearly every
// file (the masks'), three race tracks share one, and the world map's plays with other instruments in each of the five worlds.
void howlTracks(Container& container, Source& disc, int64_t from, std::vector<Track>& tracks) {
  const bool say = std::getenv("PSXSAY");
  HowlHead h;
  if (!howlHead(piece(disc, from, 40), h) || !howlHead(piece(disc, from, int64_t(h.size)), h) || h.lengths.empty()) return;
  std::vector<std::vector<int>> has;
  std::vector<uint32_t> long_;
  for (const uint32_t at : h.banks) {
    uint32_t size = 0;
    has.push_back(howlBank(h, piece(disc, from + at, 2048), size));
    long_.push_back(size);
  }
  std::set<uint64_t> seen;
  int number = 0;
  for (const uint32_t at : h.songs) {
    if (scanStopped()) return;
    auto file = piece(disc, from + at, 4);
    if (file.size() < 4 || le32(file.data()) > (256u << 10)) continue;
    file = piece(disc, from + at, le32(file.data()));
    const HowlSong song = howlSong(file);
    std::set<int> open(song.sounds.begin(), song.sounds.end());
    char text[80];
    std::snprintf(text, sizeof text, "~%llx-%zx~%llx-%zx", static_cast<long long>(from), h.size, static_cast<long long>(from + at), file.size());
    std::string places = text;
    // The fewest banks with all it needs: the one with the most of what is open, until there is none left.
    for (int n = 0; n < 12 && !open.empty(); ++n) {
      size_t best = 0, most = 0;
      for (size_t b = 0; b < has.size(); ++b) {
        const size_t count = size_t(std::count_if(open.begin(), open.end(), [&](int s) { return std::find(has[b].begin(), has[b].end(), s) != has[b].end(); }));
        if (count > most) most = count, best = b;
      }
      if (!most) break;
      for (const int s : has[best]) open.erase(s);
      std::snprintf(text, sizeof text, "~%llx-%x", static_cast<long long>(from + h.banks[best]), long_[best]);
      places += text;
    }
    if (say && !open.empty()) std::fprintf(stderr, "howl song at %x: %zu sounds are in no bank\n", at, open.size());
    for (size_t i = 0; i < song.songs.size(); ++i) {
      std::vector<int> ways{0};
      if (file[song.songs[i] + 1] == 20) {
        // Which of its tracks each world plays (bits: Gem Stone Valley, N. Sanity Beach, The Lost Ruins, Glacier Park, Citadel City).
        static constexpr uint8_t kWorlds[20] = {31, 23, 8, 31, 16, 31, 1, 8, 1, 16, 1, 31, 4, 4, 2, 31, 16, 8, 16, 2};
        for (int w = 0; w < 5; ++w) {
          int bits = 0;
          for (int t = 0; t < 20; ++t) bits |= (kWorlds[t] >> w & 1) << t;
          ways.push_back(bits);
        }
      }
      for (const int way : ways) {
        const std::string said = "r" + std::to_string(int(i) | way << 4) + places, path = std::string(kWholeDisc) + "/@score~notes~" + said + ".ps2score";
        uint64_t print = 0;
        if (!howlScore(piece(disc, from, int64_t(h.size)), file, int(i) | way << 4, {}, &print) || !seen.insert(print).second) continue;
        const auto score = openScore(container, path);
        double played = 0, share = 0;
        if (score) scoreFit(*score, played, share);
        ++number;
        if (say) std::fprintf(stderr, "howl song %d at %x (%zu, %x): %s, %.2f of its notes, %s\n", number, at, i, way, score ? "read" : "NOT READ", played, path.c_str());
        if (score && played >= 0.7) scoreTrack(path, score, psxTitle(container, said, std::to_string(number)), tracks);
      }
    }
  }
}

// Crystal Dynamics' banks (Soul Reaver): each with the sounds that lie behind it. Many areas share their songs.
void crystalTracks(Container& container, Source& file, const std::string& name, const std::vector<int64_t>& banks, bool plain, std::vector<Track>& tracks) {
  const bool say = std::getenv("PSXSAY");
  std::set<uint64_t> seen;
  int number = 0;
  for (size_t b = 0; b < banks.size(); ++b) {
    if (scanStopped()) return;
    const int64_t at = banks[b];
    CrystalHead h;
    auto bank = piece(file, at, 512 << 10);
    if (const auto open = crystalOpened(bank); !crystalHead(open, h) || h.size > open.size()) continue;
    // Its sounds begin on a round place behind it, before the next bank does.
    const int64_t next = b + 1 < banks.size() ? banks[b + 1] : INT64_MAX;
    int64_t from = 0, size = 0;
    for (size_t p = 2048; p + 64 <= bank.size() && at + int64_t(p) < next; p += 2048) {
      if (std::memcmp(&bank[p], "PMSa", 4) == 0) { from = at + int64_t(p), size = int64_t(le32(&bank[p + 4])) + 8, bank.resize(p); break; }
      // (Gex: Enter the Gecko has no word there: how long they are, an empty block, then sound.)
      const uint32_t long_ = le32(&bank[p]);
      if (!plain && long_ >= 0x1000 && long_ <= 0x80000 && !(long_ & 15) && std::all_of(&bank[p + 4], &bank[p + 20], [](uint8_t c) { return !c; }) && soundBlock(&bank[p + 20]) && soundBlock(&bank[p + 36])) {
        from = at + int64_t(p), size = int64_t(long_) + 4, bank.resize(p);
        break;
      }
    }
    if (size < 64 || size > (4 << 20) || from + size > file.size()) continue;
    const auto sounds = piece(file, from, size), opened = crystalOpened(bank);
    for (uint32_t i = 0; i < h.songs; ++i) {
      uint64_t print = 0;
      if (!crystalScore(opened, sounds, int(i), plain, &print) || !seen.insert(print).second) continue;
      char text[120];
      std::snprintf(text, sizeof text, "%c%u~%llx-%zx~%llx-%llx", plain ? 'a' : 'l', i, static_cast<long long>(at), bank.size(), static_cast<long long>(from), static_cast<long long>(size));
      const std::string path = name + "/@score~notes~" + text + ".ps2score";
      const auto score = openScore(container, path);
      double played = 0, share = 0;
      if (score) scoreFit(*score, played, share);
      ++number;
      if (say) std::fprintf(stderr, "crystal song %d (%u of the bank at %llx): %s, %.2f of its notes\n", number, i, static_cast<long long>(at), score ? "read" : "NOT READ", played);
      if (score && played >= 0.7) scoreTrack(path, score, plain ? "Song " + std::to_string(number) : psxTitle(container, text, std::to_string(number)), tracks);
    }
  }
}

} // namespace

// The same in a file of the Dreamcast's: a list of what lies in it at its beginning (where, how long), everything on round places.
bool crystalFile(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  if (lowerCase(entry.path.substr(entry.path.rfind('/') + 1)) != "bigfile.dat") return false;
  const auto file = container.open(entry);
  if (!file) return false;
  const auto head = piece(*file, 0, 4);
  const uint32_t count = head.size() == 4 ? le32(head.data()) : 0;
  if (!count || count > 20000) return false;
  const auto list = piece(*file, 4, int64_t(count) * 16);
  std::vector<int64_t> banks;
  uint8_t word[4];
  for (size_t p = 0; p + 16 <= list.size(); p += 16) {
    const int64_t at = le32(&list[p + 8]);
    if (at + 64 <= file->size() && file->read(at, word, 4) && std::memcmp(word, "DNSa", 4) == 0) banks.push_back(at);
  }
  std::sort(banks.begin(), banks.end());
  const size_t before = tracks.size();
  if (!banks.empty()) crystalTracks(container, *file, entry.path, banks, true, tracks);
  return tracks.size() > before;
}

namespace {

// Threads of Fate: every room has its song's pack along (the same one up to dozens of times), its sounds in the file before.
void hosaTracks(Container& container, Source& disc, const std::vector<int64_t>& packs, std::vector<Track>& tracks) {
  const bool say = std::getenv("PSXSAY");
  std::set<uint64_t> seen;
  int number = 0;
  for (const int64_t at : packs) {
    if (scanStopped()) return;
    auto pack = piece(disc, at, 128 << 10);
    const auto sounds = hosaSounds(pack);
    size_t used = 0;
    if (sounds.empty() || !hosaScore(pack, {}, &used) || used > pack.size()) continue;
    pack.resize(used);
    uint64_t print = 1469598103934665603u;
    for (uint8_t c : pack) print = (print ^ c) * 1099511628211u;
    if (!seen.insert(print).second) continue;
    // The file before it begins where every sound has its empty block at the place it should.
    const int64_t least = (int64_t(sounds.back()) + 32 + 2047) / 2048 * 2048, back = std::max<int64_t>(0, at - least - (256 << 10));
    const auto before = piece(disc, back, at - back);
    int64_t from = -1;
    const auto silent = [&](size_t p) { return p + 32 <= before.size() && std::all_of(before.begin() + std::ptrdiff_t(p), before.begin() + std::ptrdiff_t(p) + 16, [](uint8_t c) { return !c; }); };
    for (int64_t p = at - least; p >= back && from < 0; p -= 2048) {
      if (silent(size_t(p - back)) && std::all_of(sounds.begin(), sounds.end(), [&](uint32_t s) { return silent(size_t(p - back) + s); })) from = p;
    }
    ++number;
    char text[120];
    std::snprintf(text, sizeof text, "o0~%llx-%zx~%llx-%llx", static_cast<long long>(at), used, static_cast<long long>(from), static_cast<long long>(at - from));
    const std::string path = std::string(kWholeDisc) + "/@score~notes~" + text + ".ps2score";
    const auto score = from >= 0 ? openScore(container, path) : nullptr;
    double played = 0, share = 0;
    if (score) scoreFit(*score, played, share);
    if (say) std::fprintf(stderr, "hosa song %d at %llx: %s, %.2f of its notes\n", number, static_cast<long long>(at), score ? "read" : "NOT READ", played);
    if (score && played >= 0.7) scoreTrack(path, score, psxTitle(container, text, std::to_string(number)), tracks);
  }
}

// Metal Gear Solid: STAGE.DIR lists the stages (a name, a sector); a stage its files (a number, two letters, how long), those
// for the sound "s": m a file of songs, w a table of sounds. The table that begins at 0 stays for the whole game.
void gearTracks(Container& container, Source& disc, const Places& places, std::vector<Track>& tracks) {
  const bool say = std::getenv("PSXSAY");
  for (const Entry* file : places.files) {
    const std::string name = lowerCase(file->path);
    if (name.size() < 9 || name.compare(name.size() - 9, 9, "stage.dir") != 0) continue;
    const auto list = piece(disc, file->offset, 1 << 16);
    if (list.size() < 64) continue;
    const uint32_t count = le32(list.data()) / 12;
    if (count < 1 || count > 400 || 4 + count * 12 > list.size()) continue;
    struct Part { int64_t at, size; };
    struct Stage { std::vector<Part> songs, tables; };
    std::vector<Stage> stages;
    Part shared{0, 0};
    for (uint32_t i = 0; i < count; ++i) {
      const int64_t from = file->offset + int64_t(le32(&list[12 + i * 12])) * 2048;
      const auto head = piece(disc, from, 2048);
      if (head.size() < 2048) continue;
      Stage stage;
      int64_t at = from + 2048;
      for (size_t p = 4; p + 8 <= head.size() && head[p + 2]; p += 8) {
        const char mode = char(head[p + 2]), what = char(head[p + 3]);
        const int64_t size = le32(&head[p + 4]);
        if (mode == 'c' && uint8_t(what) != 0xFF) continue;  // (these lie in one piece, whose length the last one says)
        if (mode == 's' && what == 'm') stage.songs.push_back({at, size});
        if (mode == 's' && what == 'w') {
          stage.tables.push_back({at, size});
          GearTable t;
          if (!shared.size && gearTable(piece(disc, at, size), t) && t.first == 0) shared = {at, size};
        }
        at += (size + 2047) / 2048 * 2048;
      }
      stages.push_back(std::move(stage));
    }
    std::set<uint64_t> seen;
    int number = 0;
    for (const Stage& stage : stages) for (const Part& part : stage.songs) {
      if (scanStopped()) return;
      const auto bytes = piece(disc, part.at, part.size);
      for (int i = 0; i < gearSongs(bytes); ++i) {
        std::string text = "m" + std::to_string(i);
        char two[48];
        const auto place = [&](const Part& p) { std::snprintf(two, sizeof two, "~%llx-%llx", static_cast<long long>(p.at), static_cast<long long>(p.size)), text += two; };
        place(part);
        if (shared.size) place(shared);
        for (const Part& t : stage.tables) if (t.at != shared.at) place(t);
        // (The alarm's song comes with nearly every stage.) Told by its orders.
        const size_t list_ = le32(&bytes[4 + size_t(i) * 4]);
        uint64_t print = 1469598103934665603u;
        for (int t = 0; t < 13; ++t) for (size_t p = le32(&bytes[list_ + size_t(t) * 4]); p + 4 <= bytes.size(); p += 4) {
          for (size_t k = 0; k < 4; ++k) print = (print ^ bytes[p + k]) * 1099511628211u;
          if (!bytes[p + 3] || bytes[p + 3] == 0xFF || bytes[p + 3] == 0xEC) break;
        }
        if (!seen.insert(print).second) continue;
        const std::string path = std::string(kWholeDisc) + "/@score~notes~" + text + ".ps2score";
        const auto score = openScore(container, path);
        double played = 0, share = 0;
        if (score) scoreFit(*score, played, share);
        const size_t before = tracks.size();
        ++number;
        if (score && played >= 0.7) scoreTrack(path, score, psxTitle(container, text, std::to_string(number)), tracks);
        if (say) std::fprintf(stderr, "gear song %d: %s, %.2f of its notes%s\n", number, score ? "read" : "NOT READ", played, tracks.size() > before ? "" : ", left out");
      }
    }
    return;
  }
}

bool passed(const std::string& kind) { return kind == "str" || kind == "xa" || kind == "mov" || kind == "iki" || kind == "wav" || kind == "da" || kind == "bs"; }

} // namespace

// Square's packing: eight marks to a byte, a byte as it is or a piece of the last 4,096 bytes again (3 to 18 of them).
std::vector<uint8_t> squareUnpacked(const std::vector<uint8_t>& d) {
  std::vector<uint8_t> out;
  if (d.size() < 5) return out;
  const size_t end = std::min(d.size(), size_t(le32(d.data())) + 4);
  for (size_t p = 4; p < end && out.size() < (4u << 20);) {
    const int marks = d[p++];
    for (int bit = 0; bit < 8 && p < end; ++bit) {
      if (marks >> bit & 1) { out.push_back(d[p++]); continue; }
      if (p + 1 >= end) return out;
      const int from = d[p] | (d[p + 1] & 0xF0) << 4, count = (d[p + 1] & 15) + 3;
      p += 2;
      const int64_t tail = int64_t(out.size());
      int64_t at = tail - ((tail - 18 - from) & 0xFFF);
      for (int i = 0; i < count; ++i, ++at) out.push_back(at < 0 || at >= int64_t(out.size()) ? 0 : out[size_t(at)]);
    }
  }
  return out;
}

// The same packing with the length it unpacks to in front (Wild Arms).
std::vector<uint8_t> armsUnpacked(const std::vector<uint8_t>& d, size_t* used) {
  std::vector<uint8_t> out;
  if (d.size() < 16) return out;
  const size_t size = le32(d.data());
  if (size < 32 || size > (512u << 10)) return out;
  size_t p = 4;
  while (p < d.size() && out.size() < size) {
    const int marks = d[p++];
    for (int bit = 0; bit < 8 && p < d.size() && out.size() < size; ++bit) {
      if (marks >> bit & 1) { out.push_back(d[p++]); continue; }
      if (p + 1 >= d.size()) return {};
      const int from = d[p] | (d[p + 1] & 0xF0) << 4, count = (d[p + 1] & 15) + 3;
      p += 2;
      const int64_t tail = int64_t(out.size());
      int64_t at = tail - ((tail - 18 - from) & 0xFFF);
      for (int i = 0; i < count; ++i, ++at) out.push_back(at < 0 || at >= int64_t(out.size()) ? 0 : out[size_t(at)]);
    }
  }
  if (out.size() < size) return {};
  out.resize(size);
  if (used) *used = p;
  return out;
}

bool psxDisc(Container& disc) {
  if (disc.find("PSX.EXE")) return true;
  const Entry* said = disc.find("SYSTEM.CNF");
  auto file = said && said->size < 4096 ? disc.open(*said) : nullptr;
  if (!file) return false;
  std::string text(size_t(file->size()), '\0');
  if (!file->read(0, text.data(), text.size())) return false;
  return text.find("BOOT2") == std::string::npos && text.find("BOOT") != std::string::npos;
}

std::string psxTitle(Container& disc, const std::string& said, const std::string& number) {
  long long at = 0;
  int index = 0;
  char kind = 0;
  if (std::sscanf(said.c_str(), "%c%d~%llx", &kind, &index, &at) != 3) return "Music " + number;
  const Entry* in = Places(disc).at(at);
  // (Square's songs have numbers of their own.)
  if (kind == 'k' || kind == 'b' || kind == 'm' || kind == 'o' || kind == 'r' || kind == 'l') return "Song " + number;
  if (kind == 'x') {
    // (These have a title in them, if only the name of the file they were made from.)
    const auto disc_ = disc.image();
    const std::string title = disc_ ? smdsTitle(piece(*disc_, at, 256)) : "";
    return title.size() < 3 || title.rfind("music", 0) == 0 ? "Song " + number : title;
  }
  const std::string name = in ? named(in->path) : "Music";
  return number.empty() || number == "0" ? name : name + " " + number;
}

// The head of a sound sector in a film of Square's (raw.cpp), at 128 or 256 in the sector.
struct FilmHead { int64_t sector; uint32_t picture, pitch, size; int64_t skip; };
bool filmHead(const uint8_t* p, int64_t at, FilmHead& h) {
  const int64_t in = at & 2047;
  if ((in != 128 && in != 256) || le32(p + 24) != 0x11 || le32(p + 8) || le32(p + 12)) return false;
  h = {at / 2048, le32(p + 4), le32(p + 28), le32(p + 32), in == 128 ? 208 : 368};
  return (h.pitch == 4096 && h.size == 1680) || (h.pitch == 4458 && (h.size == 1824 || h.size == 1840));
}

// Three seconds at least, of fifteen pictures each.
void squareFilm(Source& disc, const FilmHead& h, int64_t step, int64_t pictures, std::vector<Track>& tracks) {
  if (step < 2 || step > 32 || pictures < 45) return;
  RawSound s;
  s.codec = 'q', s.channels = 2, s.rate = h.pitch == 4096 ? 44100 : 48000, s.block = h.pitch == 4096 ? 1680 : 0;
  s.offset = h.sector * 2048, s.period = step * 2048, s.skip = h.skip;
  s.size = std::min(disc.size() - s.offset, (pictures - 1) * s.period + 4096);
  int number = 1;
  for (const Track& t : tracks) number += t.title.rfind("Film ", 0) == 0;
  tracks.push_back(rawTrack(kWholeDisc, s, "Film " + std::to_string(number)));
}

// Those in a file of films, which isn't walked: from picture to picture, the end of each by halving.
void squareFilmsIn(Source& disc, int64_t from, int64_t to, std::vector<Track>& tracks) {
  const auto at = [&](int64_t sector, FilmHead& h) {
    uint8_t p[2][36];
    FilmHead right;
    for (const int in : {128, 256}) {
      if ((sector + 2) * 2048 > to || !disc.read(sector * 2048 + in, p[0], 36) || !disc.read(sector * 2048 + 2048 + in, p[1], 36)) return false;
      if (le32(p[0]) == 0x4F414B41 && le32(p[1]) == 0x4F414B41 && filmHead(p[0], sector * 2048 + in, h) && filmHead(p[1], sector * 2048 + 2048 + in, right)) return h.picture == right.picture && h.pitch == right.pitch;
    }
    return false;
  };
  FilmHead first, h;
  for (int64_t sector = from / 2048; at(sector, first) && !first.picture;) {
    int64_t step = 2;
    while (step <= 32 && !(at(sector + step, h) && h.picture == 1)) ++step;
    if (step > 32) return;
    int64_t good = 1, bad = (to / 2048 - sector) / step + 1;  // (picture `good` is there, `bad` is not)
    while (bad - good > 1) {
      const int64_t middle = (good + bad) / 2;
      (at(sector + middle * step, h) && h.picture == uint32_t(middle) && h.pitch == first.pitch ? good : bad) = middle;
    }
    squareFilm(disc, first, step, good + 1, tracks);
    sector += (good + 1) * step;
  }
}

void squareFilms(Source& disc, const std::vector<FilmHead>& heads, std::vector<Track>& tracks) {
  for (size_t i = 0; i + 1 < heads.size();) {
    const auto pair = [&](size_t k) { return k + 1 < heads.size() && heads[k + 1].sector == heads[k].sector + 1 && heads[k + 1].picture == heads[k].picture && heads[k + 1].pitch == heads[k].pitch; };
    if (!pair(i) || heads[i].picture) { ++i; continue; }
    size_t end = i + 2;
    const int64_t step = pair(end) ? heads[end].sector - heads[i].sector : 0;
    while (pair(end) && heads[end].picture == heads[end - 2].picture + 1 && heads[end].pitch == heads[i].pitch && heads[end].sector == heads[end - 2].sector + step) end += 2;
    squareFilm(disc, heads[i], step, int64_t(end - i) / 2, tracks);
    i = end;
  }
}

void psxSongs(Container& container, std::vector<Track>& tracks, std::vector<std::pair<int64_t, int64_t>>* instruments) {
  const auto disc = container.image();
  if (!disc || disc->size() > (int64_t(900) << 20)) return;
  const Places places(container);
  std::vector<Bank> banks;
  std::vector<Song> songs;
  Waves waves;
  std::vector<Akao> akaoSongs, akaoSets;
  std::vector<int64_t> akaoLists;  // (lists of sound effects)
  std::vector<Heart> heartSongs, heartBanks;
  std::vector<int64_t> hmpk, hosa, howls, crystal;
  std::vector<Smds> smdsSongs, wdsBanks, aceSongs, aceBanks;
  std::vector<FilmHead> films;
  std::vector<int64_t> begins;  // where a sound may begin: sixteen empty bytes, then sound
  // Where films and long streams lie nothing is looked for. (Not at place 0: a CD's audio tracks are told apart by a name
  // alone, and a directory may name the films of a game's other discs. Nor where other files lie as well.)
  std::vector<std::pair<int64_t, int64_t>> skip;
  const auto isFilm = [](const Entry& e) { return passed(lowerCase(e.path.substr(e.path.rfind('.') + 1))); };
  for (const Entry* e : places.files) {
    if (!isFilm(*e) || e->size <= (1 << 20) || e->path.find(".MIX.") != std::string::npos || e->offset < 16 * 2048) continue;
    // (A long stream may say its length in raw sectors, and so reach a little into the next file.)
    int64_t to = e->offset + e->size;
    for (const Entry* o : places.files) if (o->offset >= e->offset && o->size > 2048 && !isFilm(*o) && e->path.compare(0, o->path.size() + 1, o->path + "/") != 0) { to = std::min(to, o->offset); break; }
    if (to - e->offset >= e->size / 8 * 7 - (64 << 10)) skip.push_back({e->offset, to});
  }
  constexpr int64_t kPart = 1 << 20;
  std::vector<uint8_t> part(size_t(kPart) + 96);
  if (std::getenv("PSXSAY")) for (const auto& [from, to] : skip) std::fprintf(stderr, "left out: %llx-%llx\n", static_cast<long long>(from), static_cast<long long>(to));
  size_t film = 0;
  for (int64_t at = 0; at + 96 < disc->size(); at += kPart) {
    if (scanStopped()) return;
    while (film < skip.size() && skip[film].second <= at) ++film;
    if (film < skip.size() && skip[film].first <= at && skip[film].second >= at + kPart) continue;
    const size_t n = size_t(std::min<int64_t>(int64_t(part.size()), disc->size() - at));
    if (!disc->read(at, part.data(), n)) continue;
    for (size_t i = 0; i + 96 <= n && i < size_t(kPart); ++i) {  // (every byte: some archives keep no round places)
      uint32_t v;
      std::memcpy(&v, part.data() + i, 4);
      if (v == 0x56414270) {  // "pBAV"
        VabHead head;
        const std::vector<uint8_t> first(part.begin() + std::ptrdiff_t(i), part.begin() + std::ptrdiff_t(i) + 32);
        if (!vabHead(first, head) || banks.size() >= 4000) continue;
        Bank bank;
        bank.at = at + int64_t(i), bank.bytes = piece(*disc, bank.at, head.size);
        if (bank.bytes.size() == size_t(head.size) && vabHead(bank.bytes, bank.head) && bank.head.body > 0) banks.push_back(std::move(bank));
      } else if (v == 0x53455170 || v == 0x3154444B || v == 0x6468544D) {  // "pQES", Konami's "KDT1", or a MIDI file
        if (songs.size() >= 4000) continue;
        Song song;
        song.at = at + int64_t(i), song.bytes = piece(*disc, song.at, 512 << 10);
        song.size = seqSize(song.bytes);
        if (song.size < 32 && v == 0x53455170 && song.at >= 5 && part[i + 4] == 0xEB && part[i + 5] == 0xF0) {
          // (Packed, Wild Arms: how long it will be, the marks of the first eight pieces, then the word itself.)
          size_t used = 0;
          song.packed = true, song.at -= 5;
          song.bytes = armsUnpacked(piece(*disc, song.at, 256 << 10), &used);
          if (seqSize(song.bytes) < 32) continue;
          song.bytes.resize(size_t(seqSize(song.bytes)));
          song.size = int64_t(used);
        }
        if (song.size < 32) continue;
        if (!song.packed) song.bytes.resize(size_t(song.size));
        song.bytes.shrink_to_fit();  // (it was read with half a megabyte's room: a disc may have a thousand)
        song.count = seqSongs(song.bytes);
        songs.push_back(std::move(song));
      } else if ((v & 0xFFFF) == 0xEEEE && !part[i + 3] && at + int64_t(i) >= 16 && le32(&part[i + 12]) == 0xFFFFFFFF && banks.size() < 4000) {  // (Resident Evil 3's)
        Bank bank;
        bank.at = at + int64_t(i) - 16;
        const auto raw = piece(*disc, bank.at, 0x10000);
        bank.bytes = squeezedHead(raw);
        if (bank.bytes.empty() || !vabHead(bank.bytes, bank.head)) continue;
        bank.squeezed = le32(&raw[4]);
        // Its songs lie right before it, each as long as it says.
        const int64_t back = std::max<int64_t>(0, bank.at - 0x20000);
        const auto before = piece(*disc, back, bank.at - back);
        for (size_t end = before.size(), n = 0; n < 16; ++n) {
          size_t from = end;
          for (size_t p = end >= 24 ? end - 24 : 0; p >= 4; p -= 4) if (p + le32(&before[p]) == end && !squeezedSong({before.begin() + int64_t(p), before.begin() + int64_t(end)}).empty()) { from = p; break; }
          if (from == end) break;
          Song song;
          song.bank = bank.at, song.at = back + int64_t(from), song.size = int64_t(end - from), song.count = 1;
          song.bytes.assign(before.begin() + int64_t(from), before.begin() + int64_t(end));
          songs.push_back(std::move(song));
          end = from;
        }
        banks.push_back(std::move(bank));
      } else if (v == 0x64685353 && at + int64_t(i) >= 12) {  // "SShd", twelve bytes into its bank
        VabHead head;
        Bank bank;
        bank.plain = true, bank.at = at + int64_t(i) - 12;
        if (banks.size() >= 4000 || !sshdHead(piece(*disc, bank.at, 32), head)) continue;
        bank.bytes = piece(*disc, bank.at, head.size);
        if (bank.bytes.size() == size_t(head.size) && sshdHead(bank.bytes, bank.head)) banks.push_back(std::move(bank));
      } else if (v == 0x71735353 && at + int64_t(i) >= 12) {  // "SSsq"
        if (songs.size() >= 4000) continue;
        Song song;
        song.plain = true, song.at = at + int64_t(i) - 12, song.bytes = piece(*disc, song.at, 256 << 10);
        song.size = seqSize(song.bytes);
        if (song.size < 0x120) continue;
        song.bytes.resize(size_t(song.size));
        song.bytes.shrink_to_fit();
        song.count = 1;
        songs.push_back(std::move(song));
      } else if (v == 0x73646D73 && smdsSongs.size() < 4000) {  // "smds"
        const auto head = piece(*disc, at + int64_t(i), 128);
        if (const int64_t size = smdsSize(head)) smdsSongs.push_back({at + int64_t(i), size, 0});
      } else if ((v == 0x20736477 || v == 0x73647764) && wdsBanks.size() < 4000) {  // "wds ", "dwds"
        Smds b{at + int64_t(i), 0, 0};
        if (wdsHead(piece(*disc, b.at, 48), b.key, b.size) && b.at + b.size <= disc->size()) wdsBanks.push_back(b);
      } else if ((v & 0xFFFFFF) == 0x5A4C53 && v >> 24 <= 3 && at + int64_t(i) >= 4 && aceSongs.size() < 4000) {  // "SLZ"
        const auto head = piece(*disc, at + int64_t(i) - 4, 28);
        const int64_t size = head.size() == 28 ? aceSize({head.begin() + 4, head.end()}) : 0;
        if (!size) continue;
        aceSongs.push_back({at + int64_t(i), size, 0});
        // (Before it stands how far on its instruments are.)
        const int64_t on = uint32_t(head[0] | head[1] << 8 | head[2] << 16 | head[3] << 24), bank = at + int64_t(i) - 4 + on;
        const int64_t long_ = on >= size && on < size + 64 && bank + 12 <= disc->size() ? aceBankSize(piece(*disc, bank, 12)) : 0;
        aceBanks.push_back({bank, bank + long_ <= disc->size() ? long_ : 0, 0});
      } else if (v == 0x4C574F48 && !((at + int64_t(i)) & 2047)) {  // "HOWL"
        if (howls.size() < 40) howls.push_back(at + int64_t(i));
      } else if ((v == 0x61534E44 || (v == 0x4E440000 && part[i + 4] == 'S' && part[i + 5] == 'a')) && !((at + int64_t(i)) & 2047)) {  // "DNSa", as it is or packed
        if (crystal.size() < 400) crystal.push_back(at + int64_t(i));
      } else if (v == 0x504D4742 && !((at + int64_t(i)) & 2047)) {  // "BGMPACK "
        if (hosa.size() < 2000) hosa.push_back(at + int64_t(i));
      } else if (v == 0x4B504D68 && !((at + int64_t(i)) & 2047)) {  // "hMPK"
        hmpk.push_back(at + int64_t(i));
      } else if (v == 0x53455171 && at + int64_t(i) >= 60) {  // "qQES", behind its head
        Heart h{at + int64_t(i) - 60, {}};
        uint8_t d[60];
        if (heartSongs.size() < 20000 && disc->read(h.at, d, 60) && heartHead(d, h.head) && h.head.song >= 64 && !h.head.effect) heartSongs.push_back(h);
      } else if (!(i & 3) && v < 0x40000 && !(v & 3) && part[i + 6] == 4 && i + 60 <= n) {  // (a head of HeartBeat's with banks)
        Heart h{at + int64_t(i), {}};
        if (heartBanks.size() >= 400 || !heartHead(&part[i], h.head)) continue;
        bool good = false;
        for (const auto& b : h.head.banks) if (b.tones) { good = heartTones(piece(*disc, h.at + b.at + b.sounds, b.tones)); if (!good) break; }
        if (good) heartBanks.push_back(h);
      } else if (FilmHead f; v == 0x4F414B41 && filmHead(&part[i], at + int64_t(i), f)) {
        if (films.size() < 400000) films.push_back(f);
      } else if (v == 0x4F414B41) {  // "AKAO"
        const std::vector<uint8_t> head(part.begin() + std::ptrdiff_t(i), part.begin() + std::ptrdiff_t(i) + 96);
        const int kind = akaoKind(head);
        if (!kind) continue;
        if (kind == 6) {
          if (akaoLists.size() < 64) akaoLists.push_back(at + int64_t(i));
          continue;
        }
        Akao a;
        a.at = at + int64_t(i), a.size = akaoSize(head), a.number = akaoNumber(head);
        if (a.at + a.size > disc->size()) continue;
        if (kind == 2 || kind == 4) akaoRange(head, a.first, a.count);
        else a.first = kind == 1 ? akaoSounds(head) : a.number;
        // (The older collections say no number; SaGa Frontier's files have the song's in their names: INSTR016.ALL.)
        if (kind == 4) a.number = numberIn(places.at(a.at)), a.old = true;
        // (Every room of a game may have its song and its sounds along: the same bytes are kept once... a collection as
        // often as it comes, for the one nearest to a song is the one it was put there for.)
        if ((kind & 1) && akaoSongs.size() < 6000) akaoSongs.push_back(a);
        if (!(kind & 1) && akaoSets.size() < 20000) akaoSets.push_back(a);
      } else if (v == 0x0100FFFF && (part[i + 8] == 13 || part[i + 8] == 14) && !part[i + 9]) {
        waves.look(*disc, places.at(at + int64_t(i)), at + int64_t(i), &part[i]);
      } else if (v == 0 && begins.size() < 2000000) {
        uint32_t w[5];
        std::memcpy(w, part.data() + i, sizeof w);
        if (!(w[1] | w[2] | w[3]) && part[i + 16] && soundBlock(&part[i + 16]) && soundBlock(&part[i + 32]) && soundBlock(&part[i + 48])) begins.push_back(at + int64_t(i));
      }
    }
  }
  const bool say = std::getenv("PSXSAY");
  for (const auto& [from, to] : skip) squareFilmsIn(*disc, from, std::min(to, disc->size()), tracks);
  std::erase_if(films, [&](const FilmHead& h) { return std::any_of(skip.begin(), skip.end(), [&](const auto& s) { return h.sector * 2048 >= s.first && h.sector * 2048 < s.second; }); });
  squareFilms(*disc, films, tracks);
  if (instruments) for (const Akao& a : akaoSets) instruments->push_back({a.at, a.at + a.size});
  if (say) std::fprintf(stderr, "psx: %zu banks, %zu songs, %zu places sounds may begin\n", banks.size(), songs.size(), begins.size());
  if (say) std::fprintf(stderr, "heart: %zu songs, %zu with banks\n", heartSongs.size(), heartBanks.size());
  if (!heartSongs.empty() && !heartBanks.empty()) heartTracks(container, *disc, heartSongs, heartBanks, tracks);
  if (!aceSongs.empty()) aceTracks(container, *disc, aceSongs, aceBanks, tracks);
  if (!smdsSongs.empty() && !wdsBanks.empty()) smdsTracks(container, *disc, smdsSongs, wdsBanks, tracks);
  {
    // Parasite Eve II: the bank, its song and its sounds, each on the next sector.
    std::set<uint64_t> heard;
    int number = 0;
    for (const int64_t from : hmpk) {
      const auto head = piece(*disc, from, 0x4000);
      uint32_t size = 0, song = 0, body = 0;
      if (!hmpkHead(head, size, song, body)) continue;
      const auto after = [](int64_t place) { return (place + 2047) / 2048 * 2048; };
      const int64_t notes = after(from + size), sounds = after(notes + song);
      const auto bytes = piece(*disc, notes, song);
      uint64_t print = 1469598103934665603u;
      for (uint8_t c : bytes) print = (print ^ c) * 1099511628211u;
      if (bytes.size() < 40 || std::memcmp(bytes.data(), "MThd", 4) != 0 || !heard.insert(print).second) continue;
      char text[160];
      std::snprintf(text, sizeof text, "e0~%llx-%x~%llx-%x~%llx-%x", static_cast<long long>(notes), song, static_cast<long long>(from), size, static_cast<long long>(sounds), body);
      const std::string path = std::string(kWholeDisc) + "/@score~notes~" + text + ".ps2score";
      const auto score = openScore(container, path);
      double played = 0, share = 0;
      if (score) scoreFit(*score, played, share);
      if (say) std::fprintf(stderr, "hmpk song at %llx: %s, %.2f of its notes\n", static_cast<long long>(notes), score ? "read" : "NOT READ", played);
      ++number;
      if (played >= 0.7) scoreTrack(path, score, psxTitle(container, text, std::to_string(number)), tracks);
    }
  }
  for (const int64_t from : howls) howlTracks(container, *disc, from, tracks);
  if (!crystal.empty()) crystalTracks(container, *disc, kWholeDisc, crystal, false, tracks);
  if (!hosa.empty()) hosaTracks(container, *disc, hosa, tracks);
  gianSongs(container, *disc, places, tracks);
  gearTracks(container, *disc, places, tracks);
  packedSongs(container, *disc, places, akaoSongs, akaoSets);
  if (say) std::fprintf(stderr, "akao: %zu songs, %zu collections\n", akaoSongs.size(), akaoSets.size());
  if (!akaoSongs.empty() && !akaoSets.empty()) akaoTracks(container, *disc, akaoSongs, akaoSets, akaoLists, tracks);
  if (songs.empty() || banks.empty()) return;

  // The Legend of Dragoon: a song, its bank and its sounds in one group with a number; the sounds that have no room there
  // follow from the next sector on. Songs alone in their groups (fights that are won) take the banks of the songs behind them,
  // the first the first and so on (the fight's own instruments go on playing); else the bank of their number.
  std::map<int64_t, int64_t> groups;    // where a group begins, its bank
  std::map<int, int64_t> numberedBanks;
  const auto group = [&](int64_t place, int64_t& from, std::vector<uint8_t>& bytes, uint32_t& files) {
    for (from = place / 2048 * 2048; from >= 0 && place - from < 0x10000; from -= 2048) {
      bytes = piece(*disc, from, 64);
      if (bytes.size() == 64 && std::memcmp(bytes.data(), "MRG\x1a", 4) == 0) return files = le32(&bytes[4]), files >= 3 && files <= 5;
    }
    return false;
  };
  for (Bank& b : banks) {
    int64_t from = 0;
    uint32_t files = 0;
    std::vector<uint8_t> head;
    if (!b.plain || !group(b.at, from, head, files) || files < 4 || from + le32(&head[8 + (files - 2) * 8]) != b.at) continue;
    const int64_t at = from + le32(&head[8 + (files - 1) * 8]), size = std::min<int64_t>(le32(&head[12 + (files - 1) * 8]), b.head.body);
    if (at <= b.at || size <= 0) continue;
    b.body = at, b.parts = {{at, size}};
    if (size < b.head.body) b.parts.push_back({(at + size + 2047) / 2048 * 2048, b.head.body - size});
    groups[from] = b.at;
    if (const auto number = piece(*disc, from + le32(&head[8]), 2); number.size() == 2) numberedBanks.emplace(number[0] | number[1] << 8, b.at);
  }
  std::vector<Song*> alone;
  if (!groups.empty()) for (Song& s : songs) {
    int64_t from = 0, place = 0;
    uint32_t files = 0;
    std::vector<uint8_t> head, more;
    if (!s.plain || !group(s.at, from, head, files)) continue;
    if (const auto own = groups.find(from); own != groups.end()) { s.bank = own->second, alone.clear(); continue; }
    alone.push_back(&s);
    std::vector<int64_t> next;
    const auto after = std::upper_bound(songs.begin(), songs.end(), s.at, [](int64_t at, const Song& other) { return at < other.at; });
    const bool last = after == songs.end() || !after->plain || (group(after->at, place, more, files) && groups.count(place));
    if (last) {
      for (auto g = groups.upper_bound(s.at); g != groups.end() && g->first < s.at + (8 << 20) && next.size() < alone.size(); ++g) next.push_back(g->second);
      if (next.size() == alone.size()) for (size_t i = 0; i < alone.size(); ++i) alone[i]->bank = next[i];
      alone.clear();
      if (s.bank >= 0) continue;
    }
    if (const auto number = piece(*disc, from + le32(&head[8]), 2); number.size() == 2)
      if (const auto other = numberedBanks.find(number[0] | number[1] << 8); other != numberedBanks.end()) s.bank = other->second;
  }

  // Ape Escape: before the first of a level's two banks stands how long five things are and where they begin from there: the
  // song's bank, the effects' bank, the song, and the sounds of either bank.
  for (Bank& b : banks) {
    if (!b.plain || !b.parts.empty() || b.at < 40) continue;
    const auto head = piece(*disc, b.at - 40, 40);
    if (head.size() < 40 || le32(&head[20]) != 40 || int64_t(le32(&head[0])) != b.head.size || int64_t(le32(&head[12])) != b.head.body || le32(&head[28]) <= 40 || le32(&head[32]) <= le32(&head[28])) continue;
    const int64_t own = b.at - 40 + le32(&head[28]);
    for (Song& s : songs) {
      if (!s.plain || s.at != own) continue;
      s.bank = b.at, b.body = b.at - 40 + le32(&head[32]), b.parts = {{b.body, b.head.body}};
    }
  }

  // (Its mini games: two banks in one file; the sounds of both in another that begins with where they are.)
  for (size_t i = 0; i + 1 < banks.size(); ++i) {
    Bank &one = banks[i], &two = banks[i + 1];
    const Entry* own = places.at(one.at);
    if (!one.plain || !two.plain || !one.parts.empty() || !two.parts.empty() || !own || own != places.at(two.at)) continue;
    for (const Entry* e : places.files) {
      if (e == own || folder(e->path) != folder(own->path) || e->size < 12 + one.head.body + two.head.body) continue;
      const auto head = piece(*disc, e->offset, 12);
      if (head.size() < 12 || le32(&head[0]) != 12 || le32(&head[4]) != 12 + one.head.body || le32(&head[8]) != 12 + one.head.body + two.head.body) continue;
      one.body = e->offset + 12, one.parts = {{one.body, one.head.body}}, two.body = one.body + one.head.body, two.parts = {{two.body, two.head.body}};
      break;
    }
  }

  // Where each bank's sounds are: behind the head, in a file of the same name or length, or the nearest place they fit.
  for (Bank& b : banks) {
    if (!b.parts.empty()) continue;
    auto parts = waves.of(b.at);
    int64_t all = 0;
    for (auto& [at, size] : parts) size = std::min(size, b.head.body - all), all += size;
    std::erase_if(parts, [](const auto& p) { return p.second <= 0; });
    if (!parts.empty() && all == b.head.body) b.body = parts[0].first, b.parts = std::move(parts);
  }
  std::set<int64_t> used;
  for (int pass = 0; pass < 2; ++pass) {
    for (Bank& b : banks) {
      if (b.body >= 0) continue;
      if (scanStopped()) return;
      double best = 0.8;
      const auto attempt = [&](int64_t at, double less) {
        const double fit = fits(*disc, at, b.head) - less - (used.count(at) ? 0.1 : 0);
        if (fit > best) best = fit, b.body = at;
        return best >= 0.99;
      };
      const int64_t end = b.at + (b.squeezed ? b.squeezed : b.head.size);
      if (pass == 0) {
        if (attempt(end, 0) || attempt((end + 2047) / 2048 * 2048, 0)) { used.insert(b.body); continue; }
        const Entry* own = places.at(b.at);
        // (Right before the head; at the file's beginning behind a few words.)
        bool there = attempt(b.at - b.head.body, 0);
        for (int64_t k = 0; own && !there && k <= 64 && own->size >= b.head.body; k += 4) there = attempt(own->offset + k, 0.01);
        for (const Entry* e : places.files) {
          if (there || !own || e == own || e->size < b.head.body || e->size > b.head.body + 4096) continue;
          if (attempt(e->offset, stem(e->path) == stem(own->path) ? 0 : 0.02)) break;
        }
      } else {
        // Anywhere on the disc: where its sounds would begin, sounds do begin. Of several such places the nearest behind it.
        std::vector<uint32_t> marks;
        for (size_t i = 0; i < b.head.starts.size() && marks.size() < 24; ++i) if ((i + 1 < b.head.starts.size() ? b.head.starts[i + 1] : uint32_t(b.head.body)) >= b.head.starts[i] + 48) marks.push_back(b.head.starts[i]);
        if (marks.empty() || begins.empty()) continue;
        std::vector<std::pair<int64_t, int64_t>> likely;  // (how bad, where)
        for (const int64_t first : begins) {
          const int64_t at = first - marks[0];
          size_t good = 1;
          for (size_t i = 1; i < marks.size() && good + (marks.size() - i) > marks.size() / 4; ++i) good += std::binary_search(begins.begin(), begins.end(), at + marks[i]);
          // (A quarter is enough of a hint: many sounds begin without empty bytes. Whether they all fit is looked at next.)
          if (good * 4 < marks.size() || (marks.size() >= 6 && good < 3) || (marks.size() < 4 && std::llabs(at - b.at) > (4 << 20))) continue;
          likely.push_back({int64_t(marks.size() - good) * (int64_t(1) << 32) + (at >= b.at ? at - b.at : (b.at - at) * 2), at});
        }
        std::sort(likely.begin(), likely.end());
        for (size_t i = 0; i < likely.size() && i < 24; ++i) if (attempt(likely[i].second, 0.005 * double(i))) break;
      }
      if (b.body >= 0) used.insert(b.body);
    }
  }
  if (say) for (const Bank& b : banks) {
    const Entry* own = places.at(b.at);
    std::fprintf(stderr, "bank %llx in %s: head %llx, body %llx %s %llx\n", static_cast<long long>(b.at), own ? own->path.c_str() : "?", static_cast<long long>(b.head.size), static_cast<long long>(b.head.body), b.body < 0 ? "not found" : "at", static_cast<long long>(b.body));
  }
  std::erase_if(banks, [](const Bank& b) { return b.body < 0; });
  if (banks.empty()) return;

  // Songs in one file, banks in another, as many of one as of the other: the first with the first, and so on.
  std::map<const Entry*, std::vector<const Bank*>> banksIn;
  for (const Bank& b : banks) banksIn[places.at(b.at)].push_back(&b);
  std::map<const Entry*, int> songFiles;
  for (const Song& s : songs) ++songFiles[places.at(s.at)];
  std::map<const Entry*, int> inFile, numbered, order;
  std::set<uint64_t> seen;
  for (const Song& s : songs) inFile[places.at(s.at)] += s.count;
  // Suikoden II's files (".SDD", with "KCET" in front) hold songs and only what differs from the instruments every place
  // shares: those of the one file whose first byte is 1. Of two banks the first lies over the shared one and the second is
  // the song's other bank; a single one is the latter when the first byte is 0x11.
  std::map<const Entry*, int> kinds;
  const Bank* shared = nullptr;
  for (const auto& [file, count] : songFiles) {
    const auto head = file ? piece(*disc, file->offset, 8) : std::vector<uint8_t>();
    if (head.size() == 8 && std::memcmp(&head[4], "KCET", 4) == 0) kinds[file] = head[0];
  }
  for (const Bank& b : banks) if (!shared) if (const auto k = kinds.find(places.at(b.at)); k != kinds.end() && k->second == 1) shared = &b;
  const Bank* before = nullptr;
  std::map<int64_t, const Bank*> byPlace;
  for (const Bank& b : banks) if (b.squeezed) byPlace[b.at] = &b;
  for (const Song& song : songs) {
    if (scanStopped()) return;
    const Entry* file = places.at(song.at);
    uint64_t print = 1469598103934665603u;
    for (uint8_t c : song.bytes) print = (print ^ c) * 1099511628211u;
    const bool again = !seen.insert(print).second;
    const int turn = order[file]++;
    for (int i = 0; i < song.count; ++i) {
      const int number = ++numbered[file];
      if (again) continue;
      if (song.bank >= 0 && !song.plain) {
        const auto own = byPlace.find(song.bank);
        if (say && own == byPlace.end()) std::fprintf(stderr, "song %llx: no bank\n", static_cast<long long>(song.at));
        if (own == byPlace.end()) continue;
        char text[160];
        std::snprintf(text, sizeof text, "c0~%llx-%llx~%llx-%llx~%llx-%llx", static_cast<long long>(song.at), static_cast<long long>(song.size), static_cast<long long>(own->second->at), static_cast<long long>(own->second->squeezed), static_cast<long long>(own->second->body), static_cast<long long>(own->second->head.body));
        const std::string path = std::string(kWholeDisc) + "/@score~notes~" + text + ".ps2score";
        const auto score = openScore(container, path);
        double played = 0, share = 0;
        if (score) scoreFit(*score, played, share);
        if (say) std::fprintf(stderr, "song %llx in %s: %.2f of its notes\n", static_cast<long long>(song.at), file ? file->path.c_str() : "?", played);
        if (played >= 0.7) scoreTrack(path, score, psxTitle(container, text, inFile[file] > 1 ? std::to_string(number) : "0"), tracks);
        continue;
      }
      if (const auto kind = kinds.find(file); shared && kind != kinds.end() && !std::memcmp(song.bytes.data(), "KDT1", 4)) {
        std::vector<const Bank*> use{shared};
        const auto& own = banksIn[file];
        int second = 0;
        if (kind->second != 1) for (size_t k = 0; k < own.size() && k < 2; ++k) {
          if (own.size() > 1 ? k == 1 : kind->second == 0x11) second |= 1 << use.size();
          use.push_back(own[k]);
        }
        std::string text = "t" + std::to_string(second);
        char two[48];
        const auto place = [&](int64_t at, int64_t size) { std::snprintf(two, sizeof two, "~%llx-%llx", static_cast<long long>(at), static_cast<long long>(size)), text += two; };
        place(song.at, song.size);
        for (const Bank* b : use) place(b->at, b->head.size), place(b->body, b->head.body);
        const std::string path = std::string(kWholeDisc) + "/@score~notes~" + text + ".ps2score";
        const auto score = openScore(container, path);
        double played = 0, share = 0;
        if (score) scoreFit(*score, played, share);
        if (say) std::fprintf(stderr, "song %llx in %s: %zu banks, %.2f of its notes\n", static_cast<long long>(song.at), file->path.c_str(), use.size(), played);
        if (played >= 0.7) scoreTrack(path, score, psxTitle(container, text, inFile[file] > 1 ? std::to_string(number) : "0"), tracks);
        continue;
      }
      struct Choice { const Bank* bank; int64_t away; double bonus; };
      std::vector<Choice> near;
      for (const Bank& b : banks) {
        if (b.plain != song.plain || b.squeezed || (song.plain && song.bank >= 0 && song.bank != b.at)) continue;
        const int64_t from = std::min(b.at, b.body == b.at + b.head.size ? b.at : b.at), to = b.body == b.at + b.head.size ? b.body + b.head.body : b.at + b.head.size;
        const int64_t away = song.at >= to ? song.at - to : from >= song.at + song.size ? from - song.at - song.size : 0;
        const Entry* own = places.at(b.at);
        double bonus = 0;
        if (own && own == file) bonus += 0.25;
        else if (own && file && stem(own->path) == stem(file->path)) bonus += 0.4;
        else if (own && file && folder(own->path) == folder(file->path)) bonus += 0.1;
        if (own && file && own != file && stem(own->path) != stem(file->path)) {
          bonus += 0.12 * sameEnd(stem(own->path), stem(file->path));
          const auto& all = banksIn[own];
          if (all.size() >= 3 && int(all.size()) == songFiles[file] && all[size_t(turn)] == &b) bonus += 0.4;
        }
        // (The bank right before a song, or before the songs it follows, is nearly always its own.)
        if (own == file && b.at < song.at) {
          const bool last = std::none_of(banks.begin(), banks.end(), [&](const Bank& c) { return c.at > b.at && c.at < song.at && places.at(c.at) == file; });
          if (last) bonus += 0.3;
        }
        near.push_back({&b, away, bonus});
      }
      std::sort(near.begin(), near.end(), [](const Choice& a, const Choice& b) { return a.bonus != b.bonus ? a.bonus > b.bonus : a.away < b.away; });
      const Bank* best = nullptr;
      double top = 0;
      for (size_t k = 0; k < near.size() && k < 60; ++k) {
        const Bank& b = *near[k].bank;
        const auto score = seqScore(song.bytes, i, b.bytes, std::vector<uint8_t>(size_t(b.head.body)));
        double played = 0, share = 0;
        if (score) scoreFit(*score, played, share);
        if (played < 0.7) continue;
        const double fit = (played > 0.995 ? 1 : played * 0.8) + share * 0.5 + near[k].bonus + (&b == before ? 0.05 : 0) - 0.002 * double(k);
        if (fit > top) top = fit, best = &b;
      }
      if (say) std::fprintf(stderr, "song %llx+%llx (%d) in %s: %s %llx, fit %.2f\n", static_cast<long long>(song.at), static_cast<long long>(song.size), i, file ? file->path.c_str() : "?", best ? "bank" : "no bank", static_cast<long long>(best ? best->at : 0), top);
      if (!best) continue;
      before = best;
      std::string text = (song.packed ? "w" : song.plain ? "h" : "v") + std::to_string(i);
      const auto place = [&](int64_t at, int64_t size) {
        char two[48];
        std::snprintf(two, sizeof two, "~%llx-%llx", static_cast<long long>(at), static_cast<long long>(size));
        text += two;
      };
      place(song.at, song.size), place(best->at, best->head.size);
      if (best->parts.empty()) place(best->body, best->head.body);
      for (const auto& [at, size] : best->parts) place(at, size);
      const std::string path = std::string(kWholeDisc) + "/@score~notes~" + text + ".ps2score";
      scoreTrack(path, openScore(container, path), psxTitle(container, text, inFile[file] > 1 ? std::to_string(number) : "0"), tracks);
    }
  }
}

} // namespace gamemusic
