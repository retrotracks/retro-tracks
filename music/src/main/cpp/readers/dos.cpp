// DOS games (see dos.h).
#include "dos.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>

#include "../gamemusic/amiga_songs.h"
#include "amiga.h"
#include "../gamemusic/dos_songs.h"

namespace gamemusic {

namespace {

constexpr int64_t kLargestFile = int64_t(256) << 20;

std::vector<uint8_t> all(Container& container, const Entry& entry, int64_t most = kLargestFile) {
  if (entry.size <= 0 || entry.size > most) return {};
  auto source = container.open(entry);
  std::vector<uint8_t> bytes(size_t(source ? source->size() : 0));
  if (!source || source->size() > most || !source->read(0, bytes.data(), bytes.size())) return {};
  return bytes;
}

uint32_t big(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

// --- Recordings ---------------------------------------------------------------------------------------------------------

struct Recording { int rate = 0, channels = 1; std::vector<int16_t> samples; };

// Creative's voice files. `whole` gets their length; with `out` null they are only measured.
bool voice(const uint8_t* b, size_t size, size_t& whole, double& seconds, int& rate, int& channels, Recording* out) {
  if (size < 32 || std::memcmp(b, "Creative Voice File\x1A", 20) != 0) return false;
  size_t at = le16(b + 20);
  if (at < 20 || at > 64) return false;
  seconds = 0, rate = 0, channels = 1;
  int stereoNext = 0, rateNext = 0, bits = 8;
  while (at < size && b[at]) {
    if (at + 4 > size) break;
    const int kind = b[at];
    size_t length = le32(b + at) >> 8;
    if (kind > 9) return false;
    const uint8_t* p = b + at + 4;
    if (length > size - at - 4) length = size - at - 4;
    size_t skip = 0;
    int codec = -1;
    if (kind == 1 && length > 2) {
      codec = p[1], skip = 2, bits = 8;
      const int r = rateNext ? rateNext : 1000000 / (256 - p[0]);
      if (!rate) rate = r, channels = stereoNext ? 2 : 1;
      rateNext = stereoNext = 0;
    } else if (kind == 9 && length > 12) {
      codec = le16(p + 6) == 0 || le16(p + 6) == 4 ? 0 : 99, skip = 12, bits = p[4] == 16 ? 16 : 8;
      if (!rate) rate = int(le32(p)), channels = p[5] == 2 ? 2 : 1;
    } else if (kind == 2) {
      codec = 0;
    } else if (kind == 8 && length >= 4) {
      stereoNext = p[3], rateNext = int(256000000 / (65536 - le16(p)) / (p[3] ? 2 : 1));
    } else if (kind == 3 && length >= 3 && rate) {
      const int silent = le16(p) + 1;
      seconds += double(silent) / rate;
      if (out) out->samples.resize(out->samples.size() + size_t(silent) * size_t(channels));
    }
    if (codec > 0) return false;  // (packed ones are not read)
    if (codec == 0 && rate >= 2000 && rate <= 50000) {
      const size_t count = (length - skip) / size_t(bits / 8);
      seconds += double(count) / channels / rate;
      if (out) for (size_t i = 0; i < count; ++i) out->samples.push_back(bits == 16 ? int16_t(le16(p + skip + i * 2)) : int16_t((int(p[skip + i]) - 128) * 256));
    }
    at += 4 + length;
  }
  whole = std::min(size, at + 1);
  if (out) out->rate = rate, out->channels = channels;
  return rate >= 2000 && rate <= 50000 && seconds > 0;
}

bool wave(const uint8_t* b, size_t size, size_t& whole, double& seconds, int& rate, int& channels, Recording* out) {
  if (size < 44 || std::memcmp(b, "RIFF", 4) != 0 || std::memcmp(b + 8, "WAVE", 4) != 0) return false;
  size_t at = 12;
  int bits = 0, codec = 0;
  while (at + 8 <= size) {
    const size_t length = le32(b + at + 4);
    if (std::memcmp(b + at, "fmt ", 4) == 0 && at + 24 <= size) {
      codec = le16(b + at + 8), channels = le16(b + at + 10), rate = int(le32(b + at + 12)), bits = le16(b + at + 22);
    } else if (std::memcmp(b + at, "data", 4) == 0) {
      if (codec != 1 || (bits != 8 && bits != 16) || channels < 1 || channels > 2 || rate < 2000 || rate > 50000) return false;
      const size_t have = std::min(length, size - at - 8), count = have / size_t(bits / 8);
      seconds = double(count) / channels / rate, whole = at + 8 + have;
      if (out) {
        out->rate = rate, out->channels = channels;
        for (size_t i = 0; i < count; ++i) out->samples.push_back(bits == 16 ? int16_t(le16(b + at + 8 + i * 2)) : int16_t((int(b[at + 8 + i]) - 128) * 256));
      }
      return count > 0;
    }
    if (length > size - at - 8) return false;
    at += 8 + length + (length & 1);
  }
  return false;
}

// --- Instruments ----------------------------------------------------------------------------------------------------------

struct Banks {
  std::map<std::string, std::shared_ptr<OplBank>> miles;  // by the file's name without its ending
  std::shared_ptr<OplBank> best, hmi, doom;
};

std::string stem(const std::string& path) {
  std::string name = lowerCase(path.substr(path.find_last_of('/') + 1));
  return name.substr(0, name.find_last_of('.'));
}

std::shared_ptr<Banks> banksOf(Container& container) {
  std::lock_guard lock(container.noteLock);
  auto& note = container.notes["dos banks"];
  if (note) return std::static_pointer_cast<Banks>(note);
  auto banks = std::make_shared<Banks>();
  size_t most = 0;
  std::vector<uint8_t> tones, kit;
  // (By their endings first; a bank under another name, in a game with songs to play, is told by how it is built.)
  for (const Entry& e : container.files()) {
    const std::string kind = extensionOf(e.path);
    if (e.size > 60 && e.size < 200000 && (kind == "ad" || kind == "opl" || kind == "adl" || kind == "opt" || kind == "tmb" || kind == "adv")) {
      if (auto bank = milesBank(all(container, e))) {
        const size_t worth = bank->patches.size() + bank->drums.size() + (kind == "opl" ? 40 : 0);
        auto& kept = banks->miles[stem(e.path)];
        if (!kept || kind == "opl") kept = bank;
        if (worth > most) most = worth, banks->best = bank;
      }
    } else if (kind == "bnk" && e.size > 100 && e.size < 200000) {
      auto bytes = all(container, e);
      const std::string name = stem(e.path);
      const bool drums = name.find("drum") != std::string::npos || name.find("perc") != std::string::npos;
      if (drums && kit.empty()) kit = std::move(bytes);
      else if (!drums && (tones.empty() || name.find("melod") != std::string::npos)) tones = std::move(bytes);
    } else if (kind == "wad" && e.size > 100000) {
      auto source = container.open(e);
      uint8_t head[12], row[16];
      if (!source || !source->read(0, head, 12) || std::memcmp(head + 1, "WAD", 3) != 0) continue;
      const int64_t count = le32(head + 4), list = le32(head + 8);
      for (int64_t i = 0; i < std::min<int64_t>(count, 20000); ++i) {
        if (!source->read(list + i * 16, row, 16)) break;
        if (std::memcmp(row + 8, "GENMIDI\0", 8) != 0) continue;
        std::vector<uint8_t> lump(std::min<size_t>(le32(row + 4), 65536));
        if (source->read(le32(row), lump.data(), lump.size())) banks->doom = genmidiBank(lump.data(), lump.size());
      }
    }
  }
  if (!tones.empty()) banks->hmi = adlibBanks(tones, kit);
  note = banks;
  return banks;
}

std::shared_ptr<const OplBank> bankFor(Container& container, const std::string& path, const std::string& kind) {
  const auto banks = banksOf(container);
  if (kind == "MUS" && banks->doom) return banks->doom;
  if ((kind == "HMI" || kind == "HMP") && banks->hmi) return banks->hmi;
  if (kind == "XMI") if (const auto own = banks->miles.find(stem(path.substr(0, path.find("/@")))); own != banks->miles.end()) return own->second;
  if (banks->best) return banks->best;
  if (banks->hmi) return banks->hmi;
  if (banks->doom) return banks->doom;
  return plainBank();
}

std::shared_ptr<NoteSong> notesOf(const std::string& kind, const uint8_t* b, size_t size) {
  if (kind == "MIDI") { auto own = adlibMidi(b, size); return own ? own : midiSong(b, size); }
  if (kind == "HMP") return hmpSong(b, size);
  if (kind == "HMI") return hmiSong(b, size);
  if (kind == "MUS") return musSong(b, size);
  if (kind == "CMF") return cmfSong(b, size);
  return nullptr;
}

// What begins here: its kind and its length.
const char* kindAt(const uint8_t* b, size_t size, size_t& whole) {
  if (size < 32) return nullptr;
  double seconds;
  int rate, channels;
  switch (b[0]) {
    case 'F': if (std::memcmp(b, "FORM", 4) == 0 && (std::memcmp(b + 8, "XDIR", 4) == 0 || std::memcmp(b + 8, "XMID", 4) == 0)) return xmiParts(b, size, whole).empty() ? nullptr : "XMI"; break;
    case 'M':
      if (b[1] == 'T' && (whole = midiSize(b, size))) return "MIDI";
      if (b[1] == 'U' && (whole = musSize(b, size))) return "MUS";
      break;
    case 'H':
      if ((whole = hmpSize(b, size))) return "HMP";
      if ((whole = hmiSize(b, size))) return "HMI";
      break;
    case 'C':
      if (b[1] == 'T' && cmfSong(b, size, &whole)) return "CMF";
      if (b[1] == 'r' && voice(b, size, whole, seconds, rate, channels, nullptr)) return "VOC";
      break;
    case 'R': if (b[1] == 'I' && wave(b, size, whole, seconds, rate, channels, nullptr)) return "WAV"; break;
  }
  return nullptr;
}

const char* endingOf(const std::string& kind) {
  return kind == "XMI" ? "xmi" : kind == "MIDI" ? "mid" : kind == "MUS" ? "mus" : kind == "HMP" ? "hmp" : kind == "HMI" ? "hmi" : kind == "CMF" ? "cmf" : kind == "VOC" ? "voc" : kind == "WAV" ? "wav"
      : kind == "MOD" ? "mod" : kind == "PSM" ? "psm" : kind == "AMF" ? "amf" : kind == "STM" ? "stm" : kind == "SFX" ? "sfx" : kind == "MED" ? "med" : "s3m";
}

// --- Names ---------------------------------------------------------------------------------------------------------------------

// "DUNE1.XMI" and the like, in front of whatever follows; empty when it is something else.
std::string shortName(const uint8_t* p, const uint8_t* end) {
  std::string name;
  const auto good = [](uint8_t c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '$' || c == '&' || c == '!' || c == '#' || c == '~'; };
  while (p < end && good(*p) && name.size() < 9) name += char(*p++);
  if (name.empty() || name.size() > 8 || p >= end || *p != '.') return {};
  size_t after = 0;
  name += char(*p++);
  while (p < end && good(*p) && after < 4) name += char(*p++), ++after;
  return after >= 1 && after <= 3 && (p >= end || *p < 33 || *p > 126 || !good(*p)) ? name : std::string();
}

// What an archive calls the pieces found in it. Dozens of makers built their own, nearly all with a list of names and
// places: the list is found by looking for names that have one of the places beside them, always at the same distance.
std::map<size_t, std::string> namesIn(const std::vector<uint8_t>& bytes, const std::vector<size_t>& places) {
  std::map<size_t, std::string> names;
  const uint8_t *b = bytes.data(), *end = b + bytes.size();
  const size_t size = bytes.size();
  if (size < 64 || places.empty()) return names;
  if (std::memcmp(b + 1, "WAD", 3) == 0) {
    const size_t count = le32(b + 4), list = le32(b + 8);
    for (size_t i = 0; i < count && list + i * 16 + 16 <= size; ++i) {
      const uint8_t* row = b + list + i * 16;
      std::string name;
      for (int k = 8; k < 16 && row[k] > 32 && row[k] < 127; ++k) name += char(row[k]);
      if (!name.empty()) names[le32(row)] = name;
    }
    return names;
  }
  if (std::memcmp(b, "KenSilverman", 12) == 0) {
    const size_t count = le32(b + 12);
    size_t at = 16 + count * 16;
    for (size_t i = 0; i < count && 32 + i * 16 <= size; ++i) {
      const uint8_t* row = b + 16 + i * 16;
      std::string name;
      for (int k = 0; k < 12 && row[k] > 32 && row[k] < 127; ++k) name += char(row[k]);
      names[at] = name, at += le32(row + 12);
    }
    return names;
  }
  // The name right before the file itself.
  for (size_t at : places) {
    for (size_t back = 4; back <= 40 && back <= at; ++back) {
      if (back < at && b[at - back - 1] > 32 && b[at - back - 1] < 127) continue;
      const std::string name = shortName(b + at - back, b + at);
      if (name.size() < 5) continue;
      names[at] = name;
      break;
    }
  }
  if (names.size() * 2 >= places.size()) return names;
  // A list at the beginning or the end.
  const std::set<size_t> wanted(places.begin(), places.end());
  std::map<int, std::map<size_t, std::string>> found;
  const auto look = [&](size_t from, size_t to) {
    for (size_t p = from; p + 4 < to; ++p) {
      if (p > 0 && ((b[p - 1] >= 'A' && b[p - 1] <= 'Z') || (b[p - 1] >= '0' && b[p - 1] <= '9') || (b[p - 1] >= 'a' && b[p - 1] <= 'z') || b[p - 1] == '_')) continue;
      const std::string name = shortName(b + p, end);
      if (name.empty()) continue;
      for (int far = -12; far <= 28; ++far) {
        const int64_t q = int64_t(p) + far;
        if (q < 0 || size_t(q) + 4 > size || (far > -4 && far < int(name.size()))) continue;
        const size_t at = le32(b + q);
        if (wanted.count(at)) found[far].emplace(at, name);
      }
      p += name.size() - 1;
    }
  };
  look(0, std::min<size_t>(size, 256 << 10));
  if (size > (256 << 10)) look(std::max<size_t>(256 << 10, size - std::min<size_t>(size, 256 << 10)), size);
  const auto best = std::max_element(found.begin(), found.end(), [](const auto& x, const auto& y) { return x.second.size() < y.second.size(); });
  if (best != found.end() && best->second.size() > names.size() && best->second.size() * 3 >= places.size()) return best->second;
  return names;
}

// --- Playing ------------------------------------------------------------------------------------------------------------------

class RecordingPlayer : public PackPlayer {
public:
  explicit RecordingPlayer(Recording r) : r_(std::move(r)) {}
  int rate() const override { return r_.rate; }
  int64_t position() const override { return at_; }
  int64_t length() const override { return int64_t(r_.samples.size()) / r_.channels; }
  int render(int16_t* out, int frames) override {
    frames = int(std::min<int64_t>(frames, length() - at_));
    for (int i = 0; i < frames; ++i) {
      const size_t k = size_t(at_ + i) * size_t(r_.channels);
      out[i * 2] = r_.samples[k], out[i * 2 + 1] = r_.samples[k + size_t(r_.channels - 1)];
    }
    at_ += std::max(0, frames);
    return std::max(0, frames);
  }
  void seek(int64_t sample) override { at_ = std::clamp<int64_t>(sample, 0, length()); }

private:
  Recording r_;
  int64_t at_ = 0;
};

std::string cleaned(const std::string& said) {
  std::string out;
  for (char c : said) if (uint8_t(c) >= 32 && uint8_t(c) < 127) out += c;
  while (!out.empty() && out.back() == ' ') out.pop_back();
  while (!out.empty() && out.front() == ' ') out.erase(0, 1);
  return out;
}

} // namespace

// The same for the same notes in the same order, whatever plays them.
uint64_t dosTune(const NoteSong& song) {
  uint64_t h = 1469598103934665603ull;
  for (const NoteEvent& e : song.events) {
    if ((e.kind != 9 || !e.b) && e.kind != 1) continue;
    for (const uint8_t x : {uint8_t(e.kind == 1 ? e.a : e.channel), uint8_t(e.kind == 1 ? e.b : e.a), uint8_t(e.at / 2205), uint8_t(e.at / 2205 >> 8)}) h = (h ^ x) * 1099511628211ull;
  }
  return h;
}

bool dosZip(const std::vector<ZipEntry>& entries) {
  bool program = false, cartridge = false;
  for (const ZipEntry& e : entries) {
    const std::string kind = extensionOf(e.name);
    program = program || kind == "exe" || kind == "com" || kind == "bat";
    for (const char* k : {"nes", "fds", "sfc", "smc", "gb", "gbc", "gba", "nds", "n64", "z64", "v64", "md", "gen", "smd", "32x", "sms", "gg", "sg", "pce", "sgx", "p8", "vb", "ws", "wsc", "ngp", "ngc", "col", "chd", "cso", "iso", "rvz", "cdi"})
      cartridge = cartridge || (kind == k && e.size > (64 << 10));
  }
  return program && !(cartridge && entries.size() <= 12);  // (a DOS game may use such an ending for a file of its own)
}

std::string dosSigns(const std::vector<ZipEntry>& entries) {
  static const std::set<std::string> changing = {"sav", "cfg", "ini", "conf", "bat", "txt", "doc", "nfo", "diz", "pif", "log", "hi", "scr", "sco", "bak", "tmp", "lnk", "me", "1st", "htm", "html", "pdf", "jpg", "png", "gam", "sve"};
  std::vector<const ZipEntry*> own;
  for (const ZipEntry& e : entries) if (e.size > 0 && !changing.count(extensionOf(lowerCase(e.name)))) own.push_back(&e);
  std::sort(own.begin(), own.end(), [](const ZipEntry* a, const ZipEntry* b) { return a->size != b->size ? a->size > b->size : a->name < b->name; });
  if (own.size() > 8) own.resize(8);
  std::string signs = "dos";
  for (const ZipEntry* e : own) signs += "\n" + lowerCase(e->name) + ":" + std::to_string(e->size) + ":" + std::to_string(e->crc);
  return signs;
}

bool isDos(Container& container) { return std::strcmp(container.format(), "DOS") == 0 || (isAmiga(container) && !isAmigaCd(container)); }
bool isAmiga(Container& container) { return std::strcmp(container.format(), "Amiga") == 0 || std::strcmp(container.format(), "Jaguar") == 0 || isAmigaCd(container); }
bool isAmigaCd(Container& container) { return container.notes.count("amigacd") != 0; }
bool dosSongFile(Container& container, const std::string& file) { return isDos(container) || (isAmigaCd(container) && file.rfind(kAmigaCd, 0) == 0); }

namespace {

// Every song in these bytes, wherever it begins. `one`: the bytes are one song's, unpacked.
// For Roland's MT-32: it sets that machine's own instruments, or says so in its name.
bool forRoland(const uint8_t* b, size_t size, const std::string& name) {
  static constexpr uint8_t sign[] = {0x41, 0x10, 0x16, 0x12};
  if (std::search(b, b + size, sign, sign + 4) != b + size) return true;
  const std::string low = lowerCase(name.substr(name.rfind('/') + 1));
  for (const char* k : {"mt32", "_mt.", "mt.mid", "mt.xmi", "mt.hmp", "rol.", "r32.", "lapc"}) if (low.find(k) != std::string::npos) return true;
  return false;
}

std::vector<uint32_t> melodyOf(const NoteSong& song) {
  std::vector<uint32_t> list;
  for (const NoteEvent& e : song.events) if (e.kind == 9 && e.b && e.channel != 9 && list.size() < 20000) list.push_back(uint32_t(e.at / 4410) << 7 | (e.a & 127));
  std::sort(list.begin(), list.end());
  list.erase(std::unique(list.begin(), list.end()), list.end());
  return list;
}

std::vector<DosSong> songsIn(const Entry& entry, const std::vector<uint8_t>& bytes, bool one, const std::function<bool()>& stop, bool amiga = false, bool jaguar = false) {
  std::vector<DosSong> songs;
  const size_t size = bytes.size();
  const uint8_t* b = bytes.data();
  const auto name = [&](size_t at, size_t whole, const std::string& kind) {
    // (A file that is the song has its own name, whatever is left over behind it.)
    if (at == 0 && (one || whole + 1024 >= size)) return entry.path;
    char text[64];
    std::snprintf(text, sizeof text, "/@%012lld-%lld.%s", static_cast<long long>(at), static_cast<long long>(whole), endingOf(kind));
    return entry.path + text;
  };
  for (size_t at = 0; at + 32 <= size;) {
    if ((at & 0xFFFFF) == 0 && stop && stop()) return songs;
    size_t whole = 0;
    const uint8_t c = b[at];
    const char* kind = c == 'F' || c == 'M' || c == 'H' || c == 'C' || c == 'R' ? kindAt(b + at, size - at, whole) : nullptr;
    // (Notes as MIDI on the Jaguar are for the game's own instruments, which are not read.)
    if (jaguar && kind && std::strcmp(kind, "WAV") != 0 && std::strcmp(kind, "VOC") != 0) kind = nullptr;
    size_t from = at;
    if (!kind && at >= 1080 && (c == 'M' || c == 'F' || c == 'N' || (c >= '1' && c <= '9')) && (whole = modSize(b + at - 1080, size - at + 1080))) kind = "MOD", from = at - 1080;
    if (!kind && at >= 0x2C && c == 'S' && b[at + 1] == 'C' && (whole = s3mSize(b + at - 0x2C, size - at + 0x2C))) kind = "S3M", from = at - 0x2C;
    if (!kind && c == 'P' && (whole = psmSize(b + at, size - at))) kind = "PSM";
    if (!kind && c == 'A' && b[at + 1] == 'M' && (whole = amfSize(b + at, size - at))) kind = "AMF";
    if (!kind && at >= 20 && (c == '!' || c == 'B') && (whole = stmSize(b + at - 20, size - at + 20))) kind = "STM", from = at - 20;
    if (amiga && !kind && c == 'S' && at >= 60 && (std::memcmp(b + at, "SONG", 4) == 0 || (at >= 124 && std::memcmp(b + at, "SO31", 4) == 0))) {
      const size_t back = b[at + 1] == 'O' && b[at + 2] == '3' ? 124 : 60;
      if ((whole = sfxSize(b + at - back, size - at + back))) kind = "SFX", from = at - back;
    }
    if (amiga && !kind && c == 'M' && (whole = medSize(b + at, size - at))) kind = "MED";
    if (amiga && !kind && at == 0 && c == 'A' && (whole = amigaSongSize(b, size))) {
      for (auto tune = amigaTune(b, size); tune && int(songs.size()) < tune->songs();) {
        DosSong song;
        song.kind = "Amiga", song.file = entry.path, song.number = int(songs.size()), song.parts = tune->songs();
        const auto l = AmigaPlayer::measure(*tune, song.number);
        song.seconds = l.seconds, song.loop = l.loop, song.notes = l.notes;
        songs.push_back(song);
      }
      return songs;
    }
    if (amiga && !kind && at == 0 && (whole = oldModSize(b, size))) kind = "MOD";
    if (!kind || whole < 16) { ++at; continue; }
    DosSong song;
    song.kind = kind;
    song.file = name(from, whole, kind);
    if (song.kind == "MOD" || song.kind == "S3M" || song.kind == "PSM" || song.kind == "AMF" || song.kind == "STM" || song.kind == "SFX" || song.kind == "MED") {
      if (auto m = moduleOf(b + from, whole)) {
        const auto starts = ModulePlayer::starts(m);
        for (size_t i = 0; i < starts.size(); ++i) {
          m->first = starts[i], m->notes = 0, m->loop = -1;
          ModulePlayer::measure(m);
          song.number = m->first, song.parts = int(starts.size());
          if (amiga) {  // (the same song on several disks)
            song.tune = 1469598103934665603ull ^ uint64_t(m->first);
            for (size_t k = 0; k < whole; ++k) song.tune = (song.tune ^ b[from + k]) * 1099511628211ull;
          }
          song.title = cleaned(m->title), song.seconds = m->seconds, song.loop = m->loop, song.notes = m->notes;
          if (!song.title.empty() && i) song.title += " " + std::to_string(i + 1);
          if (m->notes) songs.push_back(song);
        }
      }
    } else if (song.kind == "VOC" || song.kind == "WAV") {
      size_t w = 0;
      if (song.kind == "VOC" ? voice(b + from, whole, w, song.seconds, song.rate, song.channels, nullptr) : wave(b + from, whole, w, song.seconds, song.rate, song.channels, nullptr)) songs.push_back(song);
    } else if (song.kind == "XMI") {
      size_t w = 0;
      const auto parts = xmiParts(b + from, whole, w);
      song.parts = int(parts.size());
      for (size_t i = 0; i < parts.size(); ++i) {
        auto notes = xmiSong(b + from + parts[i].first, parts[i].second);
        if (!notes) continue;
        song.number = int(i), song.notes = notes->notes, song.tune = dosTune(*notes), song.melody = melodyOf(*notes), song.roland = forRoland(b + from + parts[i].first, parts[i].second, song.file);
        song.seconds = double(notes->length) / OplSong::kRate, song.loop = notes->loopEnd > notes->loopStart && notes->loopStart >= 0 ? double(notes->loopStart) / OplSong::kRate : -1;
        songs.push_back(song);
      }
    } else if (auto notes = notesOf(song.kind, b + from, whole)) {
      song.notes = notes->notes, song.tune = dosTune(*notes), song.melody = melodyOf(*notes), song.roland = forRoland(b + from, whole, song.file);
      const bool round = notes->loopEnd > notes->loopStart && notes->loopStart >= 0;
      song.seconds = double(round ? notes->loopEnd : notes->length) / OplSong::kRate, song.loop = round ? double(notes->loopStart) / OplSong::kRate : -1;
      songs.push_back(song);
    }
    if (one) break;
    at = std::max(at + 1, from + whole);
  }
  // Their names in the archive.
  std::vector<size_t> places;
  const auto placeOf = [](const DosSong& s) { const size_t mark = s.file.rfind("/@"); return mark == std::string::npos ? size_t(0) : size_t(std::strtoull(s.file.c_str() + mark + 2, nullptr, 10)); };
  for (const DosSong& s : songs) if (const size_t p = placeOf(s); p && (places.empty() || places.back() != p)) places.push_back(p);
  if (!places.empty()) {
    const auto names = namesIn(bytes, places);
    for (DosSong& s : songs) if (const auto found = names.find(placeOf(s)); found != names.end() && placeOf(s)) s.name = found->second;
  }
  return songs;
}

} // namespace

std::vector<DosSong> amigaCdSongs(const Entry& entry, const std::vector<uint8_t>& bytes, const std::function<bool()>& stop) {
  // (Recordings in files are found on this disc as on any other.)
  auto songs = songsIn(entry, bytes, false, stop, true);
  songs.erase(std::remove_if(songs.begin(), songs.end(), [](const DosSong& s) { return s.kind == "VOC" || s.kind == "WAV"; }), songs.end());
  return songs;
}

std::vector<DosSong> dosSongs(Container& container, const Entry& entry, const std::function<bool()>& stop) {
  if (dosList(entry.path)) if (auto listed = dosListed(container, entry, stop); !listed.empty()) return listed;
  if (dosAdlib(entry.path)) if (auto own = dosAdlibSongs(container, entry); !own.empty()) return own;
  const auto bytes = all(container, entry);
  // (Songs packed in the file: each on its own, the piece in the upper part of its number.)
  if (const size_t pieces = dosPieces(entry.path, bytes)) {
    std::vector<DosSong> songs;
    for (size_t i = 0; i < pieces; ++i) {
      if (stop && stop()) return songs;
      const auto part = dosPiece(entry.path, bytes, i);
      auto some = songsIn(entry, part, true, stop);
      for (DosSong& s : some) {
        if (s.file != entry.path || s.number > 255) continue;
        s.number |= int(i) << 8, s.parts = std::max(s.parts, int(pieces));
        // (Songs rewritten as MIDI bring their names along.)
        if (s.kind == "MIDI" && part.size() > 40 && part[12] == 0x1A && part[13] == 0x40 && part[23] == 0xFF && part[24] == 3) s.title = cleaned(std::string(part.begin() + 26, part.begin() + 26 + std::min<size_t>(part[25], part.size() - 26)));
        songs.push_back(std::move(s));
      }
    }
    if (!songs.empty()) {
      if (dosLoose(entry.path, bytes)) for (DosSong& s : songsIn(entry, bytes, false, stop)) if (s.file != entry.path) songs.push_back(std::move(s));
      return songs;
    }
  }
  return songsIn(entry, bytes, false, stop, isAmiga(container), std::strcmp(container.format(), "Jaguar") == 0);
}

std::unique_ptr<PackPlayer> openDosSong(Container& container, const Entry& entry, int number, bool forever, bool quick) {
  if (dosList(entry.path)) if (auto listed = openDosListed(container, entry, number, forever, quick)) return listed;
  if (dosAdlib(entry.path)) if (auto own = openDosAdlib(container, entry, number, forever, quick)) return own;
  auto bytes = all(container, entry);
  if (dosPieces(entry.path, bytes)) {
    auto part = dosPiece(entry.path, bytes, size_t(std::max(number, 0)) >> 8);
    size_t whole = 0;
    if (part.size() >= 32 && (kindAt(part.data(), part.size(), whole) || moduleSize(part.data(), part.size()))) bytes = std::move(part), number &= 255;
  }
  const uint8_t* b = bytes.data();
  const size_t size = bytes.size();
  if (size < 32) return nullptr;
  size_t whole = 0;
  if (auto tune = amigaTune(b, size)) {
    if (number < 0 || number >= tune->songs()) return nullptr;
    const auto l = AmigaPlayer::measure(*tune, number);
    return std::make_unique<SongPlayer<AmigaPlayer>>(std::make_unique<AmigaPlayer>(std::move(tune), number), l.seconds, l.loop, forever);
  }
  if (moduleSize(b, size)) {
    auto m = moduleOf(b, size);
    if (!m || number < 0 || size_t(number) >= std::max<size_t>(1, m->order.size())) return nullptr;
    m->first = number;
    if (isAmiga(container)) m->level = 0.36 / 0.62;
    ModulePlayer::measure(m);
    return std::make_unique<SongPlayer<ModulePlayer>>(std::make_unique<ModulePlayer>(m), m->seconds, m->loop, forever);
  }
  const char* kind = kindAt(b, size, whole);
  if (!kind) return nullptr;
  if (std::strcmp(kind, "VOC") == 0 || std::strcmp(kind, "WAV") == 0) {
    Recording r;
    double seconds;
    int rate, channels;
    if (!(kind[0] == 'V' ? voice(b, size, whole, seconds, rate, channels, &r) : wave(b, size, whole, seconds, rate, channels, &r)) || r.samples.empty()) return nullptr;
    return std::make_unique<RecordingPlayer>(std::move(r));
  }
  std::shared_ptr<NoteSong> song;
  if (std::strcmp(kind, "XMI") == 0) {
    const auto parts = xmiParts(b, size, whole);
    if (number >= 0 && size_t(number) < parts.size()) song = xmiSong(b + parts[size_t(number)].first, parts[size_t(number)].second);
  } else {
    song = notesOf(kind, b, size);
  }
  if (!song) return nullptr;
  const bool round = song->loopEnd > song->loopStart && song->loopStart >= 0;
  const double seconds = double(round ? song->loopEnd : song->length) / OplSong::kRate, loop = round ? double(song->loopStart) / OplSong::kRate : -1;
  auto played = std::make_unique<OplSong>(song, bankFor(container, entry.path, kind), quick || std::getenv("DOSQUICK"));
  return std::make_unique<SongPlayer<OplSong>>(std::move(played), seconds, loop, forever);
}

} // namespace gamemusic
