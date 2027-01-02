// Sound files a game keeps inside its own data files, without a list this app could read: each kind that says how long
// it is can be found by how it begins.
#include "psadpcm.h"
#include "readers.h"

#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>

namespace gamemusic {

namespace {

constexpr int64_t kLeast = 64 << 10;  // shorter ones are effects; music is what is looked for

// Sega's sequences and their instruments (Dreamcast), one behind the other without a name: from the first to the end of both.
// Several songs in a row share the instruments behind them (Sentimental Graffiti 2: fifteen, then two banks) or those of the
// bundle before them, `bundle` bytes long (Sister Princess: 42).
int64_t segaPair(Source& file, int64_t at, const uint8_t* h, int64_t bundle = 0) {
  const bool notesFirst = !std::memcmp(h, "SMSB", 4);
  int64_t place = at, size = bundle ? bundle : int64_t(le32(h + 8)), whole = 0;
  if (le32(h + 4) > 4 || size < 0x20 || (!bundle && size > (8 << 20))) return 0;
  const auto until = [&](int64_t end) { return std::min(end, file.size()) - at; };
  for (int units = 1; units < 200; ++units) {
    uint8_t next[0x1000];
    const int64_t from = place + (size & ~int64_t(3)), room = std::min<int64_t>(sizeof next, file.size() - from);
    if (room < 16 || !file.read(from, next, size_t(room))) return whole;
    int64_t i = 0;
    while (i + 16 <= room && std::memcmp(next + i, "SMSB", 4) && std::memcmp(next + i, "SMPB", 4)) i += 4;
    if (i + 16 > room) return whole;
    const bool notes = !std::memcmp(next + i, "SMSB", 4);
    place = from + i, size = le32(next + i + 8);
    if (le32(next + i + 4) > 4 || size < 0x20 || size > (8 << 20) || place + size - at > (24 << 20)) return whole;
    if (bundle) {
      if (!notes) return whole;
      whole = until(place + size + 32);
      continue;
    }
    if (!notesFirst) {
      // (Banks, then songs: until the next bank.)
      if (!notes && whole) return whole;
      if (notes) whole = until(place + size + 32);
      continue;
    }
    if (notes && whole) return whole;
    if (!notes) whole = until(place + size + 32);
  }
  return whole;
}

// The whole length of the sound file that begins here, 0 when there is none. `h` holds at least 64 bytes.
int64_t lengthAt(Source& file, int64_t at, const uint8_t* h, const char*& kind) {
  auto is = [&](int from, const char* text) { return std::memcmp(h + from, text, std::strlen(text)) == 0; };
  switch (h[0]) {
    case 'R':
      if (is(0, "RIFF") && is(8, "WAVE")) {
        const uint16_t codec = le16(h + 20);
        // (0xFFFE with a short head is Ubisoft's sound for the GameCube and the Wii: Beyond Good & Evil, King Kong.)
        kind = is(12, "fmt ") && (codec == 0x270 || (codec == 0xFFFE && le32(h + 16) != 0x12)) ? ".at3" : ".wav";
        return int64_t(le32(h + 4)) + 8;
      }
      if (is(0, "RIFX") && is(8, "WAVE")) return kind = ".wem", int64_t(be32(h + 4)) + 8;
      if (is(0, "RSTM")) return kind = ".brstm", be16(h + 4) == 0xFEFF ? int64_t(be32(h + 8)) : 0;
      break;
    case 'C':
      if (is(0, "CSTM") && le16(h + 4) == 0xFEFF) return kind = ".bcstm", le32(h + 12);
      if (is(0, "CWAV") && le16(h + 4) == 0xFEFF && le16(h + 6) == 0x40) return kind = ".bcwav", le32(h + 12);
      if (is(0, "CSAR") && le16(h + 4) == 0xFEFF && le16(h + 6) == 0x40) return kind = ".bcsar", le32(h + 12);
      break;
    case 'F':
      if (is(0, "FSAR") && (be16(h + 4) == 0xFEFF ? be16(h + 6) : le16(h + 6)) == 0x40) return kind = ".bfsar", be16(h + 4) == 0xFEFF ? int64_t(be32(h + 12)) : int64_t(le32(h + 12));
      if (is(0, "FSTM")) return kind = ".bfstm", be16(h + 4) == 0xFEFF ? int64_t(be32(h + 12)) : int64_t(le32(h + 12));
      if (is(0, "FSB5")) return kind = ".fsb", (le32(h + 4) ? 60 : 64) + int64_t(le32(h + 12)) + le32(h + 16) + le32(h + 20);
      if (is(0, "FSB4") && le32(h + 4) < 100000) return kind = ".fsb", 48 + int64_t(le32(h + 8)) + le32(h + 12);
      if (is(0, "FSB3") && le32(h + 4) < 100000) return kind = ".fsb", 24 + int64_t(le32(h + 8)) + le32(h + 12);
      break;
    case 'S':
      if (is(0, "SShd") && is(32, "SSbd")) return kind = ".ads", 40 + int64_t(le32(h + 36));
      if (is(0, "Svag") && le32(h + 8) >= 4000 && le32(h + 8) <= 48000) return kind = ".svag", 0x800 + int64_t(le32(h + 4));
      if (is(0, "SCHl") && le32(h + 4) < 0x200) {
        // Electronic Arts: a sound, or a song in short pieces.
        EaWalk first;
        const int64_t end = eaWalk(file, at, file.size(), first, 1);
        if (!end) break;
        if (first.channels >= 2 && first.pieces[0].seconds < 40) {
          EaWalk all;
          const int64_t last = eaWalk(file, at, file.size(), all);
          double seconds = 0;
          for (const EaPiece& p : all.pieces) seconds += p.seconds;
          if (all.pieces.size() >= 4 && seconds < 30.0 * double(all.pieces.size())) return kind = ".mus", last - at;
        }
        return kind = ".asf", end - at;
      }
      if (is(0, "SMLT") && le32(h + 4) <= 4 && le32(h + 8) >= 1 && le32(h + 8) <= 128) {
        // Sega's bundle for the Dreamcast's sound chip: a table says where its parts lie.
        std::vector<uint8_t> table(size_t(le32(h + 8)) * 32);
        if (!file.read(at + 32, table.data(), table.size())) break;
        int64_t end = 0;
        bool songs = false, tones = false;
        for (size_t i = 0; i < table.size(); i += 32) {
          const uint32_t from = le32(&table[i + 16]), size = le32(&table[i + 20]);
          if (table[i] != 'S') return 0;
          if (from == 0xFFFFFFFFu || size == 0xFFFFFFFFu) continue;
          end = std::max(end, int64_t(from) + size);
          songs |= !std::memcmp(&table[i], "SMSB", 4), tones |= !std::memcmp(&table[i], "SMPB", 4);
        }
        if (end > (32 << 20)) return 0;
        if (const int64_t whole = tones && !songs ? segaPair(file, at, h, end) : 0) return kind = ".msp", whole;
        return kind = ".mlt", end;
      }
      if (is(0, "SMPB")) return kind = ".msp", segaPair(file, at, h);
      if (is(0, "SMSB")) return kind = ".msp", segaPair(file, at, h);
      if (is(0, "SGXD") && is(16, "WAVE") && le32(h + 4) < (8 << 20)) return kind = ".sgd", int64_t(le32(h + 4)) + (le32(h + 12) & 0x7FFFFFFF);
      break;
    case 'V':
      // (SNK's collections, .ngx: the speed, the sides, how many frames a side, where it goes round.)
      if (is(0, "VAGm") && le32(h + 4) == 0 && le32(h + 8) >= 4000 && le32(h + 8) <= 96000 && (le32(h + 12) == 1 || le32(h + 12) == 2) && le32(h + 16) > 0 && le32(h + 16) < (4u << 20))
        return kind = ".vagm", 32 + int64_t(le32(h + 16)) * 16 * le32(h + 12);
      if ((is(0, "VAGp") || is(0, "VAGi")) && be32(h + 16) <= 96000 && be32(h + 12) < (200u << 20)) return kind = ".vag", 48 + int64_t(be32(h + 12)) * (is(0, "VAGi") ? 2 : 1);
      break;
    case 'M':
      // (Guerrilla's: the speed, one to eight stereo tracks played together, 2048 bytes a turn. Killzone.)
      if (is(0, "MCSS") && le32(h + 8) == 0x800 && le32(h + 24) == 0x800 && le32(h + 16) >= 8000 && le32(h + 16) <= 48000 && le16(h + 22) >= 2 && le16(h + 22) <= 16 && le16(h + 22) % 2 == 0)
        return kind = ".mcss", 0x800 + int64_t(le32(h + 12));
      if (is(0, "MSF") && h[3] >= 1 && be32(h + 4) < 16 && be32(h + 8) >= 1 && be32(h + 8) <= 8 && be32(h + 16) <= 96000) return kind = ".msf", 64 + int64_t(be32(h + 12));
      break;
    case 'W':
      if (is(0, "WBND")) {
        // The last of its five parts holds the sound.
        int64_t end = 0;
        for (int i = 0; i < 5; ++i) end = std::max(end, int64_t(le32(h + (le32(h + 4) <= 1 ? 8 : 12) + i * 8)) + le32(h + (le32(h + 4) <= 1 ? 12 : 16) + i * 8));
        return kind = ".xwb", end;
      }
      break;
    case 'N':
      // Namco's sound container (Super Smash Bros. Ultimate, Tekken): a song is an AUDIINDX one, a bank holds effects.
      if (is(0, "NUS3") && is(8, "AUDIINDX")) return kind = ".nus3audio", int64_t(le32(h + 4)) + 8;
      // Its older one, a song each (Tekken 5, Ridge Racer).
      if (is(0, "NPSF") && le32(h + 12) >= 1 && le32(h + 12) <= 2 && le32(h + 16) <= 0x1000 && le32(h + 24) >= 8000 && le32(h + 24) <= 48000 && le32(h + 8) < (100u << 20))
        return kind = ".npsf", int64_t(le32(h + 16)) + (int64_t(le32(h + 8)) + 0x7FF) / 0x800 * 0x800 * le32(h + 12);
      break;
    case 'O':
      if (is(0, "OggS") && h[4] == 0 && (h[5] & 2)) {
        // Page after page until the one marked as the last.
        int64_t to = at;
        for (int pages = 0; pages < 200000; ++pages) {
          uint8_t page[27 + 255];
          if (!file.read(to, page, 27) || std::memcmp(page, "OggS", 4) != 0 || (page[26] && !file.read(to + 27, page + 27, page[26]))) break;
          to += 27 + page[26];
          for (int i = 0; i < page[26]; ++i) to += page[27 + i];
          if (page[5] & 4) break;
        }
        return kind = ".ogg", to - at;
      }
      break;
    case 0x10:
      return le32(h) == 16 && le32(h + 4) == 16 ? blockedLength(file, at, h, kind) : 0;
    case 0x80: {
      // CRI ADX: its length follows from the count of samples.
      const uint32_t header = be16(h + 2), samples = be32(h + 12), rate = be32(h + 8);
      if (h[1] != 0 || h[4] < 2 || h[4] > 4 || h[5] != 18 || h[6] != 4 || h[7] == 0 || h[7] > 8 || rate < 8000 || rate > 48000 || header < 0x14 || header > 0x1000) break;
      uint8_t mark[6];
      if (!file.read(at + header - 2, mark, 6) || std::memcmp(mark, "(c)CRI", 6) != 0) break;
      return kind = ".adx", int64_t(header) + 4 + int64_t((samples + 31) / 32) * 18 * h[7];
    }
    default:
      break;
  }
  return 0;
}

bool mayBegin(uint8_t c) { return c == 'R' || c == 'C' || c == 'F' || c == 'S' || c == 'V' || c == 'M' || c == 'W' || c == 'O' || c == 'N' || c == 0x10 || c == 0x80; }

// Point of View's .pak (Spawn: Armageddon, The Scorpion King: Rise of the Akkadian): how many, then for each where it lies,
// how long it is, its sides, their turns and a VAG head with the speed; the sound itself follows further back.
std::vector<std::string> pakSongs(Source& file, const Entry& entry) {
  std::vector<std::string> names;
  uint8_t h[24];
  if (!file.read(0, h, sizeof h) || std::memcmp(h + 20, "VAGp", 4)) return names;
  const uint32_t many = le32(h);
  if (many < 1 || many > 8000 || 4 + int64_t(many) * 72 > file.size()) return names;
  std::vector<uint8_t> list(size_t(many) * 72);
  if (!file.read(4, list.data(), list.size())) return names;
  for (size_t i = 0; i < list.size(); i += 72) {
    const uint8_t* e = &list[i];
    RawSound s;
    s.codec = 'p', s.offset = le32(e), s.size = le32(e + 4), s.channels = e[8], s.block = int(le32(e + 12)), s.rate = int(be32(e + 32));
    if (s.channels < 1 || s.channels > 2 || s.block < 512 || s.block % 16 || s.rate < 4000 || s.rate > 48000 || s.offset < int64_t(list.size()) || s.offset + s.size > file.size()) return {};
    if (s.channels == 1) s.block = 0;
    if (s.size >= (16 << 10)) names.push_back(rawName(entry.path, s));
  }
  return names;
}

// Midway's songs (Mortal Kombat: Deadly Alliance, Deception and Armageddon, Psi-Ops). A .ms2 begins with a list (how many, a
// number, place and size each, then the names) of sounds and of banks. A sound has 20 bytes in front: 1 for two sides, 0x10000,
// the sides, the speed, the bytes of a side; the sides turn by turn of 16 bytes. Later games keep long songs in a .ms4 beside it,
// in turns of 0x4000 bytes. A bank, 6 or 11 at its start, has its sounds from where 16 says to where 20 says, 16 or 36 bytes
// each: two zeros, a number (in the list, or where its name is), in the longer ones the speed, and of a song in the .ms4 its
// place, its size, how much of the last turns is used, left and right (0: one side only), 1. What a bank is called tells music
// from talk: behind the path, after a tab.
std::vector<std::string> midwaySongs(Container& container, const Entry& entry) {
  std::vector<std::string> names;
  const bool stream = extensionOf(entry.path) == "ms4";
  const Entry* beside = stream ? container.find(entry.path.substr(0, entry.path.size() - 1) + "2") : &entry;
  auto list = beside ? container.open(*beside) : nullptr;
  uint8_t h[24];
  if (!list || !list->read(0, h, sizeof h)) return names;
  const uint32_t count = le32(h + 4), version = le32(h);
  if (version < 1 || version > 2 || count < 2 || count > 50000 || le32(h + 16) != uint64_t(beside->size)) return names;
  std::vector<uint8_t> all(size_t(count - 1) * 12);
  const int64_t words = int64_t(le32(h + 8)) - 24 - int64_t(all.size());
  if (words < 0 || words > 1 << 20 || !list->read(24, all.data(), all.size())) return names;
  std::vector<uint8_t> text(size_t(words) + 1);
  if (words && !list->read(24 + int64_t(all.size()), text.data(), size_t(words))) return names;
  size_t letter = text[0] ? 0 : 1;
  const auto worthOf = [](const std::string& name) {
    const auto begins = [&](std::initializer_list<const char*> with) { return std::any_of(with.begin(), with.end(), [&](const char* w) { return name.compare(0, std::strlen(w), w) == 0; }); };
    const auto has = [&](const char* word) { return name.find(word) != std::string::npos; };
    if (has("_nis") || has("ending") || has("_fx") || has("mission")) return 1;
    return has("tune") || begins({"bg_", "mus", "konq", "kq_music", "chess", "crypt", "puzzle", "menu_mus", "bigbatt", "medbatt", "smallbatt", "bossbatt", "intense"}) ? 3 : begins({"shell"}) ? 2 : 0;
  };
  struct Song { RawSound sound; std::string name; int worth; };
  std::vector<Song> songs;
  std::map<uint32_t, std::pair<std::string, int>> called;  // (a sound of the .ms2: the best of the banks that play it)
  for (size_t i = 0; i < all.size(); i += 12) {
    const int64_t at = le32(&all[i + 4]), size = le32(&all[i + 8]);
    std::string bank;
    // (In the later ones only what has no mark in its number has a name.)
    if (!(le32(&all[i]) >> 28)) {
      while (letter < text.size() && text[letter]) bank += char(text[letter++]);
      ++letter;
      bank = lowerCase(bank.substr(0, bank.rfind('.')));
    }
    uint8_t b[40];
    if (size < 0x60 || at + size > beside->size || !list->read(at, b, sizeof b)) continue;
    const uint32_t kind = le32(b);
    if (kind < 2) {
      if (!bank.empty()) called.try_emplace(le32(&all[i]), bank, worthOf(bank));
      continue;
    }
    const int64_t from = le32(b + 16), to = le32(b + 20), each = kind == 6 ? 16 : 36;
    if ((kind != 6 && kind != 11) || size > (1 << 20) || from != 0x60 || to < from || to > size) continue;
    std::vector<uint8_t> sounds(size_t((to - from) / each * each));
    if (!list->read(at + from, sounds.data(), sounds.size())) continue;
    int number = 0;
    for (size_t k = 0; k + size_t(each) <= sounds.size(); k += size_t(each)) {
      const uint8_t* s = &sounds[k];
      const uint32_t which = le32(s + 8);
      if (le32(s) || le32(s + 4)) continue;
      ++number;
      std::string name = bank + " " + std::to_string(number);
      if (const int64_t own = le32(b + 36); kind == 11 && which < 0x10000 && own > to && own + which < size) {
        char letters[49] = {};
        if (list->read(at + own + which, letters, size_t(std::min<int64_t>(48, size - own - which))) && letters[0]) name = lowerCase(letters);
      }
      const int worth = worthOf(name);
      if (which >> 28)
        if (const auto known = called.find(which); known == called.end() || known->second.second < worth) called[which] = {name, worth};
      if (!stream || kind != 11) continue;
      const int64_t bytes = le32(s + 20), left = le32(s + 24), right = le32(s + 28);
      if (le32(s + 32) != 1 || bytes < 0x4000 || bytes % 0x4000 || left > 0x4000 || right > 0x4000 || !left) continue;
      RawSound r;
      r.codec = 'p', r.rate = int(le32(s + 12)), r.channels = right ? 2 : 1, r.block = right ? 0x4000 : 0, r.offset = le32(s + 16);
      r.size = right ? bytes : bytes - 0x4000 + left;
      // (The left side's first turn is the short one, the right side's last: read in even turns the ears were up to 37 ms apart.)
      if (right && left < 0x4000 && left % 16 == 0) r.codec = 'c', r.period = 0x4000, r.skip = left, r.size = left + bytes - 0x8000 + right;
      if (r.rate < 8000 || r.rate > 48000 || (right && bytes % 0x8000) || r.offset + bytes > entry.size) continue;
      const auto same = std::find_if(songs.begin(), songs.end(), [&](const Song& o) { return o.sound.offset == r.offset; });
      if (same == songs.end()) songs.push_back({r, name, worth});
      else if (worth > same->worth) same->name = name, same->worth = worth;
    }
  }
  for (size_t i = 0; i < all.size() && !stream; i += 12) {
    const int64_t at = le32(&all[i + 4]), size = le32(&all[i + 8]);
    uint8_t b[20];
    if (size < (32 << 10) || at + size > entry.size || !list->read(at, b, sizeof b) || le32(b) != 1 || le32(b + 4) != 0x10000 || le32(b + 8) != 2) continue;
    RawSound r;
    r.codec = 'p', r.rate = int(le32(b + 12)), r.channels = 2, r.block = 16, r.offset = at + 20, r.size = int64_t(le32(b + 16)) * 2;
    if (r.rate < 8000 || r.rate > 48000 || r.size + 20 != size) continue;
    const auto name = called.find(le32(&all[i]));
    if (name == called.end()) songs.push_back({r, "", 0}); else songs.push_back({r, name->second.first, name->second.second});
  }
  std::sort(songs.begin(), songs.end(), [](const Song& a, const Song& b) { return a.sound.offset < b.sound.offset; });
  for (const Song& s : songs) names.push_back(rawName(entry.path, s.sound) + (s.name.empty() ? "" : (s.worth > 1 ? "\tmusic/" : s.worth ? "\tsounds/" : "\t") + s.name));
  return names;
}

// Inevitable's and Midway's archives on the PlayStation 2 (Area 51, The Hobbit): a .dfs lists what is in the .000 beside it ("SFDX",
// 1 or 3; how many, where the list is, where the names are; 24 bytes each: two parts of the name, folder, ending, place, size).
// What sounds is in packages, "*.AUDIOPKG", "v1.": somewhere in the head 40 bytes for each side of a song: place, size (of both
// sides), two numbers, the kind, samples, rate, three numbers. The sides in turns of 0x8000 bytes.
std::vector<std::string> packageSongs(Container& container, Source& file, const Entry& entry) {
  std::vector<std::string> names;
  const std::string stem = entry.path.substr(0, entry.path.size() - 3);
  const Entry* beside = container.find(stem + "DFS");
  if (!beside) beside = container.find(stem + "dfs");
  auto list = beside && beside->size < 4 << 20 ? container.open(*beside) : nullptr;
  if (!list) return names;
  std::vector<uint8_t> d(size_t(beside->size) + 1);
  if (d.size() < 64 || !list->read(0, d.data(), d.size() - 1) || std::memcmp(d.data(), "SFDX", 4) != 0) return names;
  const bool later = le32(&d[4]) >= 3;
  const size_t count = le32(&d[later ? 20 : 16]), at = le32(&d[later ? 36 : 32]), words = le32(&d[later ? 44 : 36]);
  const auto word = [&](size_t i) { return words + i < d.size() ? std::string(reinterpret_cast<const char*>(&d[words + i])) : std::string(); };
  for (size_t i = 0; i < count && at + (i + 1) * 24 < d.size(); ++i) {
    const uint8_t* e = &d[at + i * 24];
    const int64_t from = le32(e + 16), size = le32(e + 20);
    if (lowerCase(word(le32(e + 12))) != ".audiopkg" || size < 0x1000 || from + size > file.size()) continue;
    const std::string called = lowerCase(word(le32(e)) + word(le32(e + 4)));
    std::vector<uint8_t> p(size_t(std::min<int64_t>(size, 0x10000)));
    if (!file.read(from, p.data(), p.size()) || std::memcmp(p.data(), "v1.", 3) != 0) continue;
    size_t end = p.size();  // (the first sound ends the head)
    int number = 0;
    const auto sound = [&](size_t q) {
      if (q + 40 > end) return false;
      const int64_t place = le32(&p[q]), bytes = le32(&p[q + 4]), samples = le32(&p[q + 20]), rate = le32(&p[q + 24]);
      const int64_t whole = bytes / 16 * 28;
      const auto near_ = [&](int64_t most) { return samples <= most && samples > most - most / 8 - 65536 / 16 * 28; };
      return bytes >= 0x100 && place >= 0x100 && place + bytes <= size + 0x800 && le32(&p[q + 16]) < 4 && samples > 0 && (rate == 11025 || rate == 16000 || rate == 22050 || rate == 24000 || rate == 32000 || rate == 44100 || rate == 48000) && (near_(whole) || near_(whole / 2));
    };
    for (size_t q = 0xE0; q + 40 <= end;) {
      if (!sound(q)) { q += 2; continue; }
      end = std::min(end, size_t(le32(&p[q])));
      const bool both = sound(q + 40) && std::memcmp(&p[q], &p[q + 40], 8) == 0;
      RawSound r;
      r.codec = 'p', r.rate = int(le32(&p[q + 24])), r.channels = both ? 2 : 1, r.block = both ? 0x8000 : 0, r.offset = from + le32(&p[q]), r.size = std::min<int64_t>(le32(&p[q + 4]), from + size - r.offset);
      if (const double seconds = double(le32(&p[q + 20])) / r.rate; seconds >= (both ? 5 : 20))
        names.push_back(rawName(entry.path, r) + (called.rfind("music", 0) == 0 ? "\tmusic/" : called.rfind("amb", 0) == 0 ? "\t" : "\tsounds/") + called + " " + std::to_string(++number));
      q += both ? 80 : 40;
    }
  }
  return names;
}

// Game Arts' .stz (Grandia II, Grandia Xtreme, Grandia III, Silpheed): songs and talk on whole sectors, each with a sector for
// its head: the sides, the speed, where it goes round (within its sector, in samples of it, the sector, the samples before
// that), how long it is in bytes and in samples.
std::vector<std::string> stzSongs(Source& file, const Entry& entry, const std::function<bool(int64_t bytes)>& more) {
  std::vector<std::string> names;
  constexpr int64_t kSector = 2048, kBlock = 4 << 20;
  std::vector<uint8_t> block;
  for (int64_t at = 0, next = 0; at < file.size(); at += kBlock) {
    if (more && !more(at)) return names;
    if (next >= at + kBlock) continue;
    block.resize(size_t(std::min(kBlock, file.size() - at)));
    if (!file.read(at, block.data(), block.size())) return names;
    for (int64_t i = std::max<int64_t>(0, next - at); i + 48 <= int64_t(block.size()); i += kSector) {
      const uint8_t* h = &block[size_t(i)];
      const int64_t sides = le32(h), rate = le32(h + 4), size = le32(h + 24), samples = le32(h + 28);
      if (sides < 1 || sides > 2 || rate < 8000 || rate > 48000 || size < 0x100 || le32(h + 16) % 2048 || at + i + kSector + size > file.size()) continue;
      if (std::abs(samples - size / sides / 16 * 28) > 4096) continue;
      RawSound s;
      s.codec = 'p', s.rate = int(rate), s.channels = int(sides), s.block = sides > 1 ? 2048 : 0;
      s.offset = at + i + kSector, s.size = size;
      const int64_t from = int64_t(le32(h + 20)) + le32(h + 12);
      if (le32(h + 16) > 2048 && from > 0 && from < samples) s.loopStart = from, s.loopEnd = samples;
      if (size >= (16 << 10) && names.size() < 8000) names.push_back(rawName(entry.path, s));
      next = (at + i + kSector + size + kSector - 1) / kSector * kSector;
      if (next >= at + kBlock) break;
      i = next - at - kSector;
    }
  }
  return names;
}

} // namespace

bool arcStreamRange(Source& file, int64_t& from, int64_t& to) {
  uint8_t h[0x38];
  if (file.size() < int64_t(sizeof h) || !file.read(0, h, sizeof h) || le32(h) != 0x98765432u || le32(h + 4) != 0xABCDEFu) return false;
  const int64_t stream = int64_t(le32(h + 8)) | int64_t(le32(h + 12)) << 32, files = int64_t(le32(h + 16)) | int64_t(le32(h + 20)) << 32;
  if (stream < int64_t(sizeof h) || files <= stream || files > file.size()) return false;
  from = std::max(from, stream);
  to = std::min(to < 0 ? file.size() : to, files);
  return from < to;
}

bool arcStreamRange(Container& container, const Entry& entry, int64_t& from, int64_t& to) {
  auto file = container.open(entry);
  return file && arcStreamRange(*file, from, to);
}

namespace {

// Super Smash Bros. Ultimate's data.arc keeps its songs ("stream" files) unpacked, one after another, before
// everything else: from one song's head to the next, a few bytes read each (anything else between them is passed by).
std::vector<std::string> arcSongs(Source& file, const Entry& entry, const std::function<bool(int64_t bytes)>& more, int64_t from, int64_t to) {
  std::vector<std::string> names;
  std::vector<uint8_t> window;
  for (int64_t at = from; at + 16 <= to;) {
    if (more && !more(at - from)) return names;
    uint8_t h[16];
    if (!file.read(at, h, sizeof h)) break;
    if (std::memcmp(h, "NUS3", 4) == 0) {
      const int64_t size = int64_t(le32(h + 4)) + 8;
      if (size < 16 || at + size > to) break;
      if (std::memcmp(h + 8, "AUDIINDX", 8) == 0 && size >= kLeast) {
        char place[64];
        std::snprintf(place, sizeof place, "/@%012lld-%lld", static_cast<long long>(at), static_cast<long long>(size));
        names.push_back(entry.path + place + ".nus3audio");
        if (names.size() >= 8000) return names;
      }
      at += size;
      continue;
    }
    // The next song: a little padding, or something else first.
    const size_t span = size_t(std::min<int64_t>(1 << 20, to - at));
    window.resize(span);
    if (!file.read(at, window.data(), span)) break;
    size_t next = span;
    for (size_t i = 4; i + 4 <= span; i += 4) if (std::memcmp(window.data() + i, "NUS3", 4) == 0) { next = i; break; }
    at += int64_t(next == span ? span - 3 : next);
  }
  return names;
}

} // namespace

std::vector<std::string> carve(Container& container, const Entry& entry, const std::function<bool(int64_t bytes)>& more, PsFinder* raw, int64_t from, int64_t to, NoteFinder* notes) {
  {
    auto file = container.open(entry);
    int64_t first = from, last = to;
    if (file && !raw && !notes && arcStreamRange(*file, first, last)) return arcSongs(*file, entry, more, first, last);
  }
  std::vector<std::string> names;
  auto file = container.open(entry);
  if (!file) return names;
  if (raw && from == 0 && extensionOf(entry.path) == "pak") if (names = pakSongs(*file, entry); !names.empty()) return names;
  if (raw && from == 0 && (extensionOf(entry.path) == "ms4" || extensionOf(entry.path) == "ms2")) if (names = midwaySongs(container, entry); !names.empty()) return names;
  if (raw && from == 0 && extensionOf(entry.path) == "000") if (names = packageSongs(container, *file, entry); !names.empty()) return names;
  if (raw && from == 0 && extensionOf(entry.path) == "stz") if (names = stzSongs(*file, entry, more); !names.empty()) return names;
  constexpr size_t kBlock = 4 << 20, kTail = 64;
  std::vector<uint8_t> block;
  int64_t skip = 0;  // inside something found already
  if (to < 0 || to > file->size()) to = file->size();
  for (int64_t at = from; at + int64_t(kTail) < to; at += kBlock) {
    if (more && !more(at - from)) return names;
    // (What may be wrong about its size hides nothing from the other finder.)
    if (skip >= at + int64_t(kBlock) && !raw && !notes) continue;
    const size_t length = size_t(std::min<int64_t>(kBlock + kTail, to - at));
    block.resize(length);
    if (!file->read(at, block.data(), length)) continue;
    if (raw) raw->feed(at, block.data(), std::min(length, kBlock) & ~size_t(0x7FF));
    if (notes) for (size_t i = 0; i + kTail < length && i < kBlock; i += 16) if (block[i] == 'B' || block[i] == 'W' || block[i] == 'I' || block[i] == 1 || block[i] == 3) notes->look(entry.path, at + int64_t(i), block.data() + i);
    // Files lie on at least a 4-byte boundary in an archive. Only Ogg files are packed without any gap (Sonic Mania, Dead Cells).
    auto ogg = [&](size_t i) { return block[i] == 'O' && block[i + 1] == 'g' && block[i + 2] == 'g' && block[i + 3] == 'S' && block[i + 4] == 0 && (block[i + 5] & 2); };
    for (size_t i = skip > at ? size_t((skip - at) & ~int64_t(3)) : 0; i + kTail < length && i < kBlock; i += 4) {
      size_t found = 0;
      for (size_t p = i; p < i + 4 && p + kTail <= length; ++p) {
        if (at + int64_t(p) < skip || (p == i ? !mayBegin(block[p]) : !ogg(p))) continue;
        const char* kind = "";
        const int64_t size = lengthAt(*file, at + int64_t(p), block.data() + p, kind);
        if (size < kLeast || at + int64_t(p) + size > file->size()) continue;
        char place[64];
        std::snprintf(place, sizeof place, "/@%012lld-%lld", static_cast<long long>(at + int64_t(p)), static_cast<long long>(size));
        // (After 4,000 only what is large: Darksiders keeps 8,400 spoken lines in front of its songs.)
        std::string name = entry.path + place + kind;
        if (!std::strcmp(kind, ".vagm")) {
          const uint8_t* h = block.data() + p;
          RawSound s;
          s.codec = 'p', s.rate = int(le32(h + 8)), s.channels = int(le32(h + 12)), s.block = s.channels > 1 ? 16 : 0;
          s.offset = at + int64_t(p) + 32, s.size = size - 32;
          if (le32(h + 28) > le32(h + 24) && le32(h + 28) <= le32(h + 16)) s.loopStart = int64_t(le32(h + 24)) * 28, s.loopEnd = int64_t(le32(h + 28)) * 28;
          name = rawName(entry.path, s);
        } else if (!std::strcmp(kind, ".mcss")) {
          const uint8_t* h = block.data() + p;
          const int sides = le16(h + 22);
          RawSound s;
          s.codec = sides > 2 ? 'x' : 'p', s.rate = int(le32(h + 16)), s.channels = 2, s.block = 0x800;
          s.offset = at + int64_t(p) + 0x800, s.size = size - 0x800;
          if (sides > 2) {
            s.period = sides, s.skip = 0;
            for (int i = 0; i < sides; ++i) s.beside += i % 2 ? 'r' : 'l';
          }
          name = rawName(entry.path, s);
        }
        if (names.size() < 4000 || size >= (300 << 10)) names.push_back(name);
        if (names.size() >= 8000) return names;
        skip = at + int64_t(p) + size;
        found = 1;
        break;
      }
      if (!found) continue;
      if (skip >= at + int64_t(kBlock)) break;
      i = size_t((skip - at) & ~int64_t(3)) - 4;
    }
  }
  if (raw) raw->close();
  return names;
}

} // namespace gamemusic
