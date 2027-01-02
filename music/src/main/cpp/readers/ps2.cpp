// PlayStation 2 games that list their streams in tables of their own: each engine's table is read, so the music comes
// with its real names, speeds and lengths. (Games without such a reader are searched by psadpcm.cpp's finder.)
#include "psadpcm.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <numeric>
#include <set>

namespace gamemusic {

namespace {

std::vector<uint8_t> whole(Container& disc, const Entry& entry, int64_t most = 32 << 20) {
  std::vector<uint8_t> data;
  if (entry.size <= 0 || entry.size > most) return data;
  auto source = disc.open(entry);
  if (!source) return data;
  data.resize(size_t(entry.size));
  if (!source->read(0, data.data(), data.size())) data.clear();
  return data;
}

// "Streams\Music\IndiaSlow.wav" → "IndiaSlow"
std::string plainName(std::string name) {
  std::replace(name.begin(), name.end(), '\\', '/');
  name = name.substr(name.find_last_of('/') + 1);
  const size_t dot = name.rfind('.');
  if (dot != std::string::npos && dot > 0 && name.size() - dot <= 5) name.resize(dot);
  std::replace(name.begin(), name.end(), '_', ' ');
  return name;
}

// ---- IO Interactive (Hitman 2, Contracts, Blood Money; Freedom Fighters) -----------------------------------------
// Every scene has a list of its sounds (.WHD): short ones lie in the .WAV next to it, long ones in STREAMS.WAV.
bool hitman(Container& disc, std::vector<Track>& tracks) {
  const size_t before = tracks.size();
  std::string streams, index;
  std::vector<const Entry*> lists;
  for (const Entry& e : disc.files()) {
    const std::string name = lowerCase(e.path);
    if (name == "streams.wav" || hasSuffix(name, "/streams.wav")) streams = e.path;
    if (name == "streams.idx" || hasSuffix(name, "/streams.idx")) index = e.path;
    if (hasSuffix(name, ".whd")) lists.push_back(&e);
    if (hasSuffix(name, ".str") && e.size > 0x1000) {
      // Blood Money: one file with one list for the whole game.
      auto file = disc.open(e);
      uint8_t head[0x20];
      if (!file || !file->read(0, head, sizeof head) || std::memcmp(head, "IOISNDSTREAM", 12) != 0) continue;
      const int64_t table = le32(head + 16), count = le32(head + 20);
      if (count <= 0 || count > 100000 || table + count * 72 > file->size()) continue;
      std::vector<uint8_t> rows(size_t(count) * 72);
      if (!file->read(table, rows.data(), rows.size())) continue;
      // Each row: where its sound lies, how long, its details (coding 6 = 16-bit samples, 17 = two woven together),
      // its name; at +56 bit 2 = it begins with the speaker's lip movements ("LIP "), at +64 its place in a weave.
      struct Row { int64_t at, size; uint32_t codec, channels, rate, order; std::string name; bool lip; };
      std::vector<Row> list;
      std::map<int64_t, std::vector<size_t>> byPlace;
      for (int64_t i = 0; i < count; ++i) {
        const uint8_t* r = rows.data() + i * 72;
        const int64_t at = int64_t(le64(r + 8)), size = int64_t(le64(r + 16)), info = int64_t(le64(r + 24)), length = int64_t(le64(r + 40)), text = int64_t(le64(r + 48));
        uint8_t h[20];
        if (length <= 0 || length > 250 || le32(r + 32) < 20 || at + size > file->size() || !file->read(info, h, sizeof h)) continue;
        Row row{at, size, le32(h), le32(h + 8), le32(h + 12), uint32_t(le64(r + 64)), std::string(size_t(length), 0), (le64(r + 56) & 4) != 0};
        if (!file->read(text, row.name.data(), row.name.size())) continue;
        if ((row.codec != 6 && row.codec != 17) || row.channels < 1 || row.channels > 2 || row.rate < 4000 || row.rate > 48000) continue;
        byPlace[at].push_back(list.size());
        list.push_back(std::move(row));
      }
      // The speaker's lip movements before the sound: "LIP " and their length, its own 8 bytes counted.
      auto lips = [&](int64_t at, int64_t most) -> int64_t {
        uint8_t h[8];
        if (!file->read(at, h, sizeof h) || std::memcmp(h, "LIP ", 4) != 0) return 0;
        const int64_t n = int64_t(le32(h + 4)) & ~int64_t(1);
        return n >= 8 && n < most ? n : 0;
      };
      std::set<int64_t> woven;
      for (const auto& [at, rowsHere] : byPlace) {
        // Two sounds woven into one (coding 17), each sample by sample in turn: the first part's frames, then the
        // second's (Tosca: two frames of the 32 kHz backing, one sample of the 16 kHz singer; a song and its radio).
        const Row* group = nullptr;
        const Row* part[2] = {};
        for (size_t i : rowsHere) {
          const Row& r = list[i];
          if (r.codec == 17) group = &r;
          else if (r.order == 1 || r.order == 2) part[r.order - 1] = &r;
        }
        if (!group || !part[0] || !part[1] || part[0]->size + part[1]->size != group->size || group->size < 0x8000) continue;
        const uint32_t g = std::gcd(part[0]->rate, part[1]->rate);
        const int64_t len1 = int64_t(part[0]->rate / g) * part[0]->channels * 2, len2 = int64_t(part[1]->rate / g) * part[1]->channels * 2;
        const int64_t unit = len1 + len2, end = at + group->size;
        if (g < 1000 || unit > 64) continue;
        const int64_t start = at + (part[0]->lip || part[1]->lip ? lips(at, group->size / 2) : 0);
        // Where the turns begin is found by ear, as it were: the right start makes both parts' first channels smooth.
        const int64_t window = start + std::min<int64_t>(65536, (end - start) / 4);
        std::vector<uint8_t> d(size_t(unit * 1025));
        if (window + int64_t(d.size()) > end || !file->read(window, d.data(), d.size())) continue;
        int64_t best = -1;
        double bestRough = 0;
        for (int64_t phase = 0; phase < unit; phase += 2) {
          const int64_t from = ((start + phase - window) % unit + unit) % unit;
          double rough = 0;
          int prev[2] = {0, 0};
          for (int64_t u = 0; u < 1000; ++u) {
            const uint8_t* p = d.data() + from + u * unit;
            for (int side = 0; side < 2; ++side) {
              const int64_t frames = side ? len2 / (part[1]->channels * 2) : len1 / (part[0]->channels * 2);
              for (int64_t f = 0; f < frames; ++f) {
                const uint8_t* q = p + (side ? len1 : 0) + f * (side ? part[1]->channels : part[0]->channels) * 2;
                const int v = int16_t(q[0] | q[1] << 8);
                if (u || f) rough += std::abs(v - prev[side]);
                prev[side] = v;
              }
            }
          }
          if (best < 0 || rough < bestRough) best = phase, bestRough = rough;
        }
        const int64_t first = start + best;
        woven.insert(at);
        for (int side = 0; side < 2; ++side) {
          const Row& r = *part[side];
          if (r.size < 0x8000) continue;
          RawSound s;
          s.codec = 's', s.rate = int(r.rate), s.channels = int(r.channels), s.block = 2, s.period = unit;
          // (Of each turn the other part's bytes come first: the backing's turn is counted from the voice before it.)
          s.offset = side ? first : first - len2, s.skip = side ? len1 : len2;
          if (s.offset < 0) s.offset += unit;
          s.size = end - s.offset;
          tracks.push_back(rawTrack(e.path, s, plainName(r.name)));
          tracks.back().about = r.name;
        }
        // A backing and its singer (not a song and its radio version) are also given together, as the game plays them.
        std::string low = lowerCase(part[1]->name);
        if (part[1]->channels == 1 && part[0]->rate % part[1]->rate == 0 && low.find("radio") == std::string::npos && lowerCase(group->name).rfind("music", 0) == 0) {
          RawSound s;
          s.codec = 'w', s.rate = int(part[0]->rate), s.channels = int(part[0]->channels), s.block = 2, s.period = unit, s.skip = len1;
          s.offset = first, s.size = (end - first) / unit * unit;
          tracks.push_back(rawTrack(e.path, s, plainName(group->name)));
          tracks.back().about = group->name;
        }
      }
      for (const Row& r : list) {
        if (r.codec != 6 || r.size < 0x8000 || woven.count(r.at)) continue;
        RawSound s;
        s.offset = r.at, s.size = r.size, s.codec = 's', s.rate = int(r.rate), s.channels = int(r.channels), s.block = 2, s.lips = r.lip;
        tracks.push_back(rawTrack(e.path, s, plainName(r.name)));
        tracks.back().about = r.name;
      }
      return tracks.size() > before;
    }
  }
  const Entry* big = streams.empty() ? nullptr : disc.find(streams);
  // Freedom Fighters: one list for the whole game, "IndexFileVer200"; from 128, for each sound 256 bytes of name and its record (the same as below).
  if (const Entry* all = big && !index.empty() ? disc.find(index) : nullptr) {
    const std::vector<uint8_t> d = whole(disc, *all, 8 << 20);
    if (d.size() > 128 && std::memcmp(d.data(), "IndexFileVer200", 15) == 0) {
      const bool cube = disc.find("&&systemdata/main.dol") != nullptr;  // (Its numbers too are written low byte first, the sound itself is not.)
      for (size_t at = 128; at + 304 <= d.size(); at += 304) {
        const uint8_t* v = d.data() + at + 256;
        const std::string name(reinterpret_cast<const char*>(d.data() + at), strnlen(reinterpret_cast<const char*>(d.data() + at), 256));
        const uint32_t rate = le32(v + 12), size = le32(v + 20), channels = le32(v + 28), where = le32(v + 32);
        if (le32(v) != 6 || le32(v + 16) != 16 || name.empty() || rate < 4000 || rate > 48000 || channels < 1 || channels > 2 || int64_t(where) + size > big->size || size < 0x8000) continue;
        RawSound s;
        // (The GameCube takes each side from memory of its own: left and right change every 65,536 bytes there, in Hitman 2 every 32,768.)
        s.offset = where, s.size = size, s.codec = cube ? 'b' : 's', s.rate = int(rate), s.channels = int(channels), s.block = cube && channels == 2 ? 0x10000 : 2;
        tracks.push_back(rawTrack(big->path, s, plainName(name)));
        tracks.back().about = name;
      }
      if (tracks.size() > before) return true;
    }
  }
  if (!big || lists.empty()) return false;
  std::set<int64_t> seen;
  for (const Entry* list : lists) {
    const std::vector<uint8_t> d = whole(disc, *list, 4 << 20);
    // (On the GameCube everything is written high byte first.)
    const bool cube = d.size() > 16 && le32(d.data()) > d.size() && be32(d.data()) < d.size();
    auto number = [&](size_t at) { return cube ? be32(d.data() + at) : le32(d.data() + at); };
    for (size_t at = 16; at + 48 <= d.size(); at += 4) {
      // A record follows its own name: 6, where the name is, the coding, the speed, bits, bytes, bytes, channels, where.
      const uint32_t text = number(at + 4), coding = number(at + 8);
      if (number(at) != 6 || coding != 0x80000001u || text >= at || at - text > 260) continue;
      const std::string name(reinterpret_cast<const char*>(d.data() + text), strnlen(reinterpret_cast<const char*>(d.data() + text), at - text));
      const uint32_t rate = number(at + 12), size = number(at + 24), channels = number(at + 28), where = number(at + 32);
      if (name.empty() || rate < 4000 || rate > 48000 || channels < 1 || channels > 2 || int64_t(where) + size > big->size || size < 0x8000 || !seen.insert(where).second) continue;
      RawSound s;
      s.offset = where, s.size = size, s.codec = cube ? 'b' : 's', s.rate = int(rate), s.channels = int(channels), s.block = cube && channels == 2 ? 0x8000 : 2;
      tracks.push_back(rawTrack(big->path, s, plainName(name)));
      tracks.back().about = name;
    }
  }
  return tracks.size() > before;
}

// ---- Grand Theft Auto ----------------------------------------------------------------------------------------------
// III, Vice City and the two Stories: a radio station is one long sound without a header, always woven the same way.
bool theftAuto(Container& disc, std::vector<Track>& tracks) {
  const size_t before = tracks.size();
  bool stations = false, vice = false, liberty = false;
  for (const Entry& e : disc.files()) {
    const std::string name = lowerCase(e.path);
    if (hasSuffix(name, "audio/music/flash.vb")) stations = true;
    if (hasSuffix(name, "audio/music/vrock.vb")) vice = true;
    if (hasSuffix(name, "audio/music/lcj.vb")) liberty = true;
  }
  if (stations) {
    static const std::map<std::string, const char*> names = {
        {"head", "Head Radio"}, {"class", "Double Clef FM"}, {"double", "Double Clef FM"}, {"kjah", "K-JAH"}, {"rise", "Rise FM"}, {"lips", "Lips 106"}, {"game", "Game Radio"},
        {"chat", "Chatterbox"}, {"lcj", "The Liberty Jam"}, {"lcfr", "LCFR"}, {"mundo", "Radio Del Mundo"}, {"vrock", "V-Rock"}, {"wild", "Wildstyle"}, {"wave", "Wave 103"},
        {"fever", "Fever 105"}, {"emotion", "Emotion 98.3"}, {"espant", "Radio Espantoso"}, {"kchat", "K-Chat"}, {"vcpr", "VCPR"}, {"vcfl", "VCFL"}, {"fresh", "Fresh 105 FM"},
        {"paradise", "Paradise FM"}, {"end", "Ending"}, {"finale", "Finale"}, {"police", "Police radio"}, {"taxi", "Taxi radio"}, {"city", "City ambience"}, {"water", "Water ambience"},
        {"beachamb", "Beach ambience"}, {"mallamb", "Mall ambience"}, {"hcity", "City ambience 2"}, {"hwater", "Water ambience 2"}, {"hbeach", "Beach ambience 2"}, {"miscom", "Mission passed"},
        {"miscom2", "Mission passed 2"}, {"strip", "Strip club"}, {"malibu", "Malibu Club"}, {"dirtring", "Dirt ring ambience"}, {"hotel", "Hotel ambience"}, {"rockamb", "Rock ambience"}, {"ambsil", "Silence"}};
    for (const Entry& e : disc.files()) {
      const std::string name = lowerCase(e.path);
      if (!hasSuffix(name, ".vb") || e.size < 0x8000) continue;
      RawSound s;
      s.size = e.size & ~int64_t(0x3FFF), s.rate = 32000, s.channels = 2, s.block = 0x2000;
      std::string base = name.substr(name.find_last_of('/') + 1);
      base.resize(base.size() - 3);
      const bool music = name.find("/music/") != std::string::npos;
      std::string title = plainName(e.path);
      if (const auto known = names.find(base); music && known != names.end()) title = known->second;
      if (music && base == "flash") title = vice ? "Flash FM" : "Flashback FM";
      if (music && base == "msx") title = liberty ? "MSX 98" : "MSX FM";
      tracks.push_back(rawTrack(e.path, s, title));
      // (The speech of the missions lies in folders named after the people.)
      static const std::set<std::string> noise = {"police", "taxi", "city", "water", "beachamb", "mallamb", "hcity", "hwater", "hbeach", "rockamb", "ambsil", "dirtring", "hotel", "chat", "kchat", "vcpr", "lcfr", "miscom", "miscom2"};
      tracks.back().about = music && !noise.count(base) ? "music/" + title : "speech/" + title;
    }
    return tracks.size() > before;
  }
  // San Andreas: packs of pieces, each with its beats and lengths in front, listed in two small tables.
  const Entry *packs = nullptr, *pieces = nullptr;
  for (const Entry& e : disc.files()) {
    const std::string name = lowerCase(e.path);
    if (hasSuffix(name, "audio/config/strmpaks.dat")) packs = &e;
    if (hasSuffix(name, "audio/config/traklkup.dat")) pieces = &e;
  }
  if (!packs || !pieces) return false;
  const std::vector<uint8_t> names = whole(disc, *packs), rows = whole(disc, *pieces);
  static const std::map<std::string, const char*> radio = {
      {"CH", "Playback FM"}, {"CO", "K-Rose"}, {"CR", "K-DST"}, {"DS", "Bounce FM"}, {"HC", "SF-UR"}, {"MH", "Radio Los Santos"}, {"MR", "Radio X"}, {"NJ", "CSR 103.9"},
      {"RE", "K-Jah West"}, {"RG", "Master Sounds 98.3"}, {"TK", "WCTR"}, {"BEATS", "Mission beats"}, {"AA", "Other"}, {"AMBIENCE", "Ambience"}, {"ADVERTS", "Adverts"}, {"CUTSCENE", "Cutscene"}};
  const std::string folder = packs->path.substr(0, packs->path.size() - std::strlen("config/strmpaks.dat"));
  static const std::set<std::string> talk = {"TK", "AMBIENCE", "ADVERTS", "CUTSCENE", "AA"};
  std::map<std::string, std::vector<RawSound>> found;
  std::vector<std::string> order;
  std::map<std::string, std::shared_ptr<Source>> open;
  for (size_t at = 0; at + 12 <= rows.size(); at += 12) {
    const size_t pack = rows[at];
    const int64_t where = le32(rows.data() + at + 4), size = le32(rows.data() + at + 8);
    if ((pack + 1) * 16 > names.size()) continue;
    const std::string name(reinterpret_cast<const char*>(names.data() + pack * 16), strnlen(reinterpret_cast<const char*>(names.data() + pack * 16), 16));
    auto& file = open[name];
    if (!file) {
      const Entry* entry = disc.find(folder + "STREAMS/" + name + ".PAK");
      if (!entry || !(file = disc.open(*entry))) continue;
      order.push_back(name);
    }
    uint8_t h[64];
    constexpr int64_t kHead = 8068;
    if (size < 0x21000 || !file->read(where + 8000, h, sizeof h)) continue;
    // Four lengths and speeds: two tracks that steer the mouths and lights, then left and right (or only these two).
    uint32_t length = le32(h + 16), rate = le32(h + 20);
    if (length == 0) length = le32(h), rate = le32(h + 4);
    if (rate < 4000 || rate > 48000 || length < 0x1000 || length > size) continue;
    RawSound s;
    s.offset = where + kHead, s.size = size, s.rate = int(rate), s.channels = 2, s.block = 0x10000, s.period = 0x21000, s.skip = 0x1000;
    s.count = int64_t(length) / 16 * 28;
    found[name].push_back(s);
  }
  for (const std::string& name : order) {
    const std::vector<RawSound>& pieces = found[name];
    const std::string path = folder + "STREAMS/" + name + ".PAK";
    const auto known = radio.find(name);
    const std::string title = known != radio.end() ? known->second : name;
    std::set<size_t> used;
    int song = 0, other = 0;
    if (!talk.count(name) && name != "BEATS") {
      // A song is kept as its long middle, then its beginning and its ending, each first without the host and then with
      // them talking over it.
      for (size_t i = 0; i < pieces.size(); ++i) {
        if (pieces[i].count < int64_t(pieces[i].rate) * 90) continue;
        auto group = [&](size_t from) {
          size_t to = from;
          while (to < pieces.size() && pieces[to].count == pieces[from].count && pieces[to].count < int64_t(pieces[to].rate) * 60) ++to;
          return to;
        };
        const size_t opening = i + 1, ending = group(opening), after = group(ending);
        std::vector<RawSound> parts;
        if (ending > opening && after > ending) parts = {pieces[opening], pieces[i], pieces[ending]};
        else parts = {pieces[i]};
        tracks.push_back(joinedTrack(path, parts, title + " " + std::to_string(++song)));
        tracks.back().about = "music/song";
        for (size_t k = i; k < (parts.size() > 1 ? after : i + 1); ++k) used.insert(k);
      }
    }
    for (size_t i = 0; i < pieces.size(); ++i) {
      if (used.count(i)) continue;
      const bool music = name == "BEATS";
      tracks.push_back(rawTrack(path, pieces[i], title + (music ? " " : " talk ") + std::to_string(++other)));
      tracks.back().about = music ? "music/song" : "speech/talk";
    }
  }
  return tracks.size() > before;
}

// ---- Kingdom Hearts ------------------------------------------------------------------------------------------------
// Both games keep their files outside the disc's own list, found by a number made from the name. Files are packed from
// their end to their beginning: a marked byte stands for a piece already written.
std::vector<uint8_t> unpacked(const std::vector<uint8_t>& in, bool two) {
  int64_t at = int64_t(in.size()) - 1;
  uint8_t key = 0;
  if (two) while (at > 5 && !key) key = in[size_t(at--)];
  else if (at > 5) key = in[size_t(at--)];
  if (at < 4) return {};
  uint32_t size = in[size_t(at)] | in[size_t(at - 1)] << 8 | in[size_t(at - 2)] << 16;
  at -= 3;
  if (two) size |= uint32_t(in[size_t(at--)]) << 24;
  if (size > (32u << 20)) return {};
  std::vector<uint8_t> out(size);
  int64_t to = int64_t(size) - 1;
  while (to >= 0 && at >= 0) {
    const uint8_t b = in[size_t(at--)];
    const uint8_t back = b == key && at >= 0 ? in[size_t(at--)] : 0;
    if (b == key && back && at >= 0) {
      for (int n = in[size_t(at--)] + 3; n > 0 && to >= 0; --n, --to) out[size_t(to)] = to + back < int64_t(size) ? out[size_t(to + back)] : 0;
    } else {
      out[size_t(to--)] = b;
    }
  }
  return out;
}

class HeartFiles {
public:
  explicit HeartFiles(Container& disc) {
    if (const Entry* index = disc.find("KINGDOM.IDX")) {
      const Entry* first = disc.find("SYSTEM.CNF");
      list_ = whole(disc, *index);
      data_ = disc.image();
      if (first) base_ = first->offset;
      for (size_t at = 0; at + 16 <= list_.size(); at += 16) if (le32(&list_[at + 12])) where_.emplace(le32(&list_[at]), at);
      path = index->path;
    } else if (const Entry* second = disc.find("KH2.IDX")) {
      const Entry* image = disc.find("KH2.IMG");
      list_ = whole(disc, *second);
      if (image) data_ = disc.open(*image);
      for (size_t at = 4; at + 16 <= list_.size(); at += 16) if (le32(&list_[at + 12])) where_.emplace(le32(&list_[at]), at);
      path = second->path, two_ = true;
    }
    if (!data_) where_.clear();
  }
  bool any() const { return !where_.empty(); }
  std::vector<uint8_t> read(const std::string& name) const {
    const auto found = where_.find(codeOf(name));
    if (found == where_.end()) return {};
    const uint8_t* e = &list_[found->second];
    const int64_t at = base_ + int64_t(le32(e + 8)) * 2048;
    const uint32_t size = le32(e + 12);
    if (size > (32u << 20)) return {};
    const bool packed = two_ ? le16(e + 6) & 0x4000 : le32(e + 4) & 1;
    std::vector<uint8_t> data(packed && two_ ? (size_t(le16(e + 6) & 0x3FFF) + 1) * 2048 : size);
    if (!data_->read(at, data.data(), data.size())) return {};
    return packed ? unpacked(data, two_) : data;
  }
  std::shared_ptr<Ps2Score> score(int number) const {
    char name[40];
    std::snprintf(name, sizeof name, two_ ? "bgm/music%03d.bgm" : "amusic/music%03d.bgm", number);
    const auto notes = read(name);
    if (notes.size() < 0x28) return nullptr;
    std::snprintf(name, sizeof name, two_ ? "bgm/wave%04d.wd" : "amusic/wave%04d.wd", le16(notes.data() + 6));
    auto bank = read(name);
    return bank.empty() ? nullptr : squareScore(notes, std::move(bank), two_);
  }
  // The first game keeps the songs of its worlds apart: one pack for each, the notes and their instruments together. A pack begins
  // with how many pieces it holds; from its sixteenth byte on stand the place and the size of each.
  std::shared_ptr<Ps2Score> packed(uint32_t code, int* number = nullptr) const {
    const auto found = where_.find(code);
    if (two_ || found == where_.end()) return nullptr;
    const uint8_t* e = &list_[found->second];
    const int64_t at = base_ + int64_t(le32(e + 8)) * 2048;
    const uint32_t size = le32(e + 12);
    uint8_t head[64];
    if (le32(e + 4) & 1 || size < 0x1000 || size > (16u << 20) || !data_->read(at, head, sizeof head) || le32(head) != 2) return nullptr;
    const uint32_t notes = le32(head + 16), long1 = le32(head + 20), bank = le32(head + 24), long2 = le32(head + 28);
    if (notes < 32 || notes > 48 || long1 < 0x28 || long2 < 0x40 || notes + uint64_t(long1) > size || bank + uint64_t(long2) > size || std::memcmp(head + notes, "BGM ", 4)) return nullptr;
    if (number) *number = le16(head + notes + 4);
    std::vector<uint8_t> song(long1), sounds(long2);
    if (!data_->read(at + notes, song.data(), song.size()) || !data_->read(at + bank, sounds.data(), sounds.size())) return nullptr;
    return squareScore(song, std::move(sounds));
  }
  std::vector<uint32_t> codes() const {
    std::vector<uint32_t> all;
    if (!two_) for (const auto& [code, at] : where_) all.push_back(code);
    return all;
  }
  std::string path;

private:
  uint32_t codeOf(const std::string& name) const {
    uint32_t code = two_ ? 0xFFFFFFFF : 0;
    for (unsigned char c : name) {
      if (!two_) { code = code * 2 ^ (uint32_t(c) << 16) % 69665; continue; }
      code ^= uint32_t(c) << 24;
      for (int bit = 0; bit < 8; ++bit) code = code & 0x80000000 ? code << 1 ^ 0x04C11DB7 : code << 1;
    }
    return two_ ? ~code : code;
  }
  std::vector<uint8_t> list_;
  std::shared_ptr<Source> data_;
  std::map<uint32_t, size_t> where_;
  int64_t base_ = 0;
  bool two_ = false;
};

bool kingdomHearts(Container& disc, std::vector<Track>& tracks) {
  const HeartFiles files(disc);
  if (!files.any()) return false;
  const size_t before = tracks.size();
  std::set<int> have;
  for (int number = 0; number < 1000; ++number) {
    if (scanStopped()) return false;
    if (const auto score = files.score(number)) scoreTrack(files.path + "/@score~hearts~" + std::to_string(number) + ".ps2score", score, "Music " + std::to_string(number), tracks), have.insert(number);
  }
  for (const uint32_t code : files.codes()) {
    if (scanStopped()) return false;
    int number = 0;
    const auto score = files.packed(code, &number);
    if (!score || !have.insert(number).second) continue;
    char name[60];
    std::snprintf(name, sizeof name, "/@score~hearts~%d~%x.ps2score", number, code);
    scoreTrack(files.path + name, score, "Music " + std::to_string(number), tracks);
  }
  return tracks.size() > before;
}

// ---- Sony's own sequences ------------------------------------------------------------------------------------------
// A .SQ file (notes) with a .HD (instruments) and a .BD (their sounds) of the same name, or the only or nearest one.
const Entry* partner(Container& disc, const Entry& song, const char* kind, int64_t least) {
  const std::string name = lowerCase(song.path), stem = name.substr(0, name.rfind('.')), folder = name.substr(0, name.find_last_of('/') + 1);
  const Entry* best = nullptr;
  int bestSame = 0, level = 0;
  for (const Entry& e : disc.files()) {
    const std::string other = lowerCase(e.path);
    if (!hasSuffix(other, kind) || e.size < least) continue;
    if (other.compare(0, stem.size(), stem) == 0 && other.size() == stem.size() + std::strlen(kind)) return &e;
    if (other.compare(0, folder.size(), folder) != 0) continue;
    int same = 0;
    while (size_t(same) < stem.size() && size_t(same) < other.size() && stem[size_t(same)] == other[size_t(same)]) ++same;
    if (same > bestSame) best = &e, bestSame = same, level = 1;
    else if (same == bestSame) ++level;
  }
  return level == 1 ? best : nullptr;
}

std::shared_ptr<Ps2Score> sonyFiles(Container& disc, const Entry& song, int index) {
  const Entry *head = partner(disc, song, ".hd", 0x100), *body = head ? disc.find(head->path.substr(0, head->path.size() - 2) + "BD") : nullptr;
  if (!head || !body) return nullptr;
  return sonyScore(whole(disc, song, 4 << 20), index, whole(disc, *head, 8 << 20), whole(disc, *body, 16 << 20));
}

} // namespace

void scoreTrack(const std::string& path, const std::shared_ptr<Ps2Score>& score, const std::string& title, std::vector<Track>& tracks) {
  Ps2Player player(score, 0, 0);
  if (!player.ok()) return;
  int64_t length = 0, from = 0, to = 0;
  player.measure(length, from, to);
  int found = 0, missing = 0;
  player.notes(found, missing);
  if (found < 8 || missing > found) return;
  Track track;
  track.file = path;
  track.title = title;
  track.sampleRate = Ps2Player::kRate;
  track.channels = 2;
  track.samples = length;
  track.loops = to > from && from >= 0;
  track.loopStart = from, track.loopEnd = to;
  track.codec = path.find("/@score~notes~a") != std::string::npos ? "Dreamcast sequence" : path.find("/@score~cube") != std::string::npos ? "GameCube sequence" : psxNotes(path) ? "PS1 sequence" : "PS2 sequence";
  track.about = "music/song";
  tracks.push_back(std::move(track));
}

void ps2Scores(Container& disc, std::vector<Track>& tracks, bool cube) {
  for (const Entry& e : disc.files()) {
    const std::string kind = lowerCase(e.path.size() > 4 ? e.path.substr(e.path.size() - 4) : "");
    if (cube && kind != ".bgm") continue;
    if ((kind == ".mus" || kind == ".bnk" || kind == ".sbk") && e.size > 0x100 && e.size < 8 << 20) {
      uint8_t h[64];
      auto file = disc.open(e);
      if (!file || !file->read(0, h, sizeof h) || !nineSongs(h, sizeof h)) continue;
      if (scanStopped()) return;
      const auto bank = whole(disc, e, 8 << 20);
      const int songs = nineSongs(bank.data(), bank.size());
      int number = 0;
      for (int song = 0; song < songs; ++song) {
        for (const int index : nineVariants(bank, song)) {
          ++number;
          scoreTrack(e.path + "/@score~nine~" + std::to_string(index) + ".ps2score", nineScore(bank, index), plainName(e.path) + (number > 1 ? " (version " + std::to_string(number) + ")" : ""), tracks);
        }
      }
      continue;
    }
    if (kind == ".bgm" && e.size >= 0x28 && e.size < 4 << 20) {
      uint8_t h[16];
      const auto file = disc.open(e);
      if (!file || !file->read(0, h, sizeof h) || !squareCube(h)) continue;
      if (scanStopped()) return;
      const std::string path = e.path + "/@score~cube.ps2score";
      if (const auto score = openScore(disc, path)) scoreTrack(path, score, plainName(e.path), tracks);
      continue;
    }
    if (!hasSuffix(lowerCase(e.path), ".sq") || e.size < 0x60 || e.size > 4 << 20) continue;
    if (scanStopped()) return;
    const int count = sonySequences(whole(disc, e));
    for (int i = 0; i < count; ++i) {
      if (const auto score = sonyFiles(disc, e, i)) scoreTrack(e.path + "/@score~sony~" + std::to_string(i) + ".ps2score", score, plainName(e.path) + (count > 1 ? " " + std::to_string(i + 1) : ""), tracks);
    }
  }
}

std::shared_ptr<Ps2Score> openScore(Container& disc, const std::string& path) {
  const size_t mark = path.rfind("/@score~");
  if (mark == std::string::npos) return nullptr;
  const char* said = path.c_str() + mark + 8;
  int number = 0;
  if (std::strncmp(said, "notes~", 6) == 0) return foundScore(disc, path.substr(0, mark), said + 6);
  unsigned code = 0;
  if (std::sscanf(said, "hearts~%d~%x", &number, &code) == 2) return HeartFiles(disc).packed(code);
  if (std::sscanf(said, "hearts~%d", &number) == 1) return HeartFiles(disc).score(number);
  if (std::sscanf(said, "nine~%d", &number) == 1) {
    const Entry* bank = disc.find(path.substr(0, mark));
    return bank ? nineScore(whole(disc, *bank, 8 << 20), number) : nullptr;
  }
  if (std::strncmp(said, "cube", 4) == 0) {
    // (The song names its instruments by number: "Wave/wave0100.wd" beside its own folder.)
    const Entry* song = disc.find(path.substr(0, mark));
    auto notes = song ? whole(disc, *song, 4 << 20) : std::vector<uint8_t>();
    const size_t slash = path.rfind('/', mark - 1), above = slash == std::string::npos || !slash ? slash : path.rfind('/', slash - 1);
    if (notes.size() < 0x28 || slash == std::string::npos) return nullptr;
    char name[24];
    std::snprintf(name, sizeof name, "wave%04d.wd", notes[6] << 8 | notes[7]);
    const Entry* bank = disc.find(path.substr(0, slash + 1) + name);
    if (!bank) bank = disc.find((above == std::string::npos ? "" : path.substr(0, above + 1)) + "Wave/" + name);
    return bank ? squareCubeScore(std::move(notes), whole(disc, *bank, 8 << 20)) : nullptr;
  }
  if (std::sscanf(said, "sony~%d", &number) == 1) {
    const Entry* song = disc.find(path.substr(0, mark));
    return song ? sonyFiles(disc, *song, number) : nullptr;
  }
  return nullptr;
}

// ---- Koei (Dynasty Warriors, Samurai Warriors, Warriors Orochi, Dynasty Tactics, Kessen, Crimson Sea 2) ---------------------
// Every song lies behind a head of 0x800 bytes: how long that is, the rate, the channels (sixteen bytes of each in turn), how many
// frames of 28 samples there are, and from which of them it goes round. 0 and 1 mean: it is played once. (Of 288 songs with a 1 in 24
// games 286 end in silence. Two of Crimson Sea 2 end in full sound: those are taken to go round from their beginning.)
namespace {

constexpr int64_t kKoeiHead = 0x800;

// Whether the last twentieth of a second is (nearly) silent.
bool quietEnd(Source& file, const RawSound& sound) {
  const int64_t line = 16 * sound.channels, frames = std::min<int64_t>(sound.count / 28, 100);
  std::vector<uint8_t> d(size_t(frames * line));
  if (frames < 8 || !file.read(sound.offset + (sound.count / 28 - frames) * line, d.data(), d.size())) return true;
  static constexpr double kA[5] = {0, 60 / 64.0, 115 / 64.0, 98 / 64.0, 122 / 64.0}, kB[5] = {0, 0, -52 / 64.0, -55 / 64.0, -60 / 64.0};
  double sum = 0;
  for (int c = 0; c < sound.channels; ++c) {
    double one = 0, two = 0;
    for (int64_t f = 0; f < frames; ++f) {
      const uint8_t* b = &d[size_t(f * line + c * 16)];
      const int filter = std::min(b[0] >> 4, 4), shift = std::min(b[0] & 15, 12);
      for (int i = 0; i < 28; ++i) {
        const double x = double(int16_t((b[2 + i / 2] >> (i & 1 ? 4 : 0) & 15) << 12) >> shift) + one * kA[filter] + two * kB[filter];
        two = one, one = x;
        if (f >= 20) sum += x * x;  // (it begins in the middle of the sound: a moment until the numbers are right)
      }
    }
  }
  return sum < 700.0 * 700.0 * double(std::max<int64_t>(frames - 20, 1) * 28 * sound.channels);
}

// The head at `at` of a file `length` bytes long; false: there is none. `once`: the game says that it is played once.
bool koeiHead(Source& file, int64_t length, int64_t at, RawSound& sound, bool* once = nullptr) {
  uint8_t h[kKoeiHead];
  if (at < 0 || at + kKoeiHead >= length || !file.read(at, h, 32) || le32(h) != kKoeiHead) return false;
  sound = RawSound();
  sound.rate = int(le32(h + 4)), sound.channels = int(le32(h + 8)), sound.block = sound.channels > 1 ? int(le32(h + 12)) : 0;
  const int64_t frames = le32(h + 16), round = le32(h + 20), size = frames * 16 * sound.channels;
  if (sound.rate < 8000 || sound.rate > 48000 || sound.channels < 1 || sound.channels > 4 || (sound.channels > 1 && sound.block != 16) || !frames || round >= frames) return false;
  if (at + kKoeiHead + size > length + kKoeiHead || !file.read(at, h, sizeof h) || !std::all_of(h + 24, h + sizeof h, [](uint8_t v) { return !v; })) return false;
  sound.offset = at + kKoeiHead, sound.size = std::min(size, length - sound.offset), sound.count = frames * 28;
  const bool ends = round == 1 && quietEnd(file, sound);
  if (round && !ends) sound.loopStart = round * 28, sound.loopEnd = frames * 28;
  if (once) *once = ends;
  return true;
}

// (A song that is played once keeps its place among the songs, however short: the tune of a battle won is one.)
Track koeiTrack(const std::string& path, const RawSound& sound, const std::string& title, bool once) {
  Track t = rawTrack(path, sound, title);
  if (once) t.about = "music/once";
  return t;
}

// Where the head after this song would be.
int64_t koeiNext(const RawSound& sound) { return (sound.offset + sound.count / 28 * 16 * sound.channels + kKoeiHead - 1) & ~(kKoeiHead - 1); }

}  // namespace

// Guitar Hero III to Smash Hits, and Band Hero. The later songs begin with a list of their tracks (the song's number, then
// for each: where it lies, how long a turn is, its size, speed, volume and sides); the earlier ones, the menu's songs and the
// samples have a head with a name at the beginning of every side instead, and turns of 0x20000 bytes.
bool heroSongs(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  auto file = disc.open(entry);
  uint8_t h[0x200];
  if (!file || file->size() < 0x40000 || !file->read(0, h, sizeof h)) return false;
  constexpr int64_t kHead = 48, kTurn = 0x20000;
  const auto headed = [](const uint8_t* p) { return std::memcmp(p, "MSVp", 4) == 0 && be32(p + 4) == 0x20; };
  const auto called = [](const uint8_t* p) {
    std::string name(reinterpret_cast<const char*>(p + 32), strnlen(reinterpret_cast<const char*>(p + 32), 16));
    // ("BossDevil_Guitar", "CherubRock_Guita": without the track's own part, cut off or not.)
    if (const size_t part = name.rfind('_'); part != std::string::npos && part > 2) {
      const std::string rest = lowerCase(name.substr(part + 1));
      for (const char* word : {"guitar", "song", "rhythm", "preview", "crowd", "bass"}) if (std::string(word).compare(0, rest.size(), rest) == 0) { name.resize(part); break; }
    }
    std::string out;
    for (size_t i = 0; i < name.size(); ++i) {
      // ("BellyOfAShark": in front of the S as well.)
      if (i && std::isupper(uint8_t(name[i])) && (std::islower(uint8_t(name[i - 1])) || (i + 1 < name.size() && std::isupper(uint8_t(name[i - 1])) && std::islower(uint8_t(name[i + 1]))))) out += ' ';
      out += name[i];
    }
    return titled(out + ".");
  };
  RawSound s;
  s.codec = 'k', s.channels = 2;
  std::string title;
  if (std::memcmp(h, "494D463\x06", 8) == 0) {
    int64_t at = 0x10000, samples = 0;
    s.block = 0x10000, s.offset = at;
    char text[8];
    for (size_t i = 16; i + 28 <= sizeof h; i += 28) {
      const uint8_t* t = h + i;
      const int64_t place = le32(t + 4), turn = le32(t + 8), size = le32(t + 12), rate = le32(t + 16);
      float volume;
      const uint32_t bits = le32(t + 20);
      std::memcpy(&volume, &bits, 4);
      if (!place && !rate) break;
      const int sides = t[24];
      if (place != at || sides < 1 || sides > 2 || turn != (sides == 2 ? 0x10000 : 0x8000) || rate < 8000 || rate > 48000 || !(volume >= 0 && volume < 9.99f)) return false;
      if (sides == 2) s.rate = int(rate);
      samples = std::max(samples, size / 16 * 28 * (sides == 2 ? 1 : 2));
      std::snprintf(text, sizeof text, "%c%03d", sides == 2 ? 's' : 'm', int(volume * 100 + 0.5f));
      s.beside += text, at += turn * sides;
    }
    if (s.beside.empty() || s.rate < 8000 || (at - s.offset) % s.block) return false;
    s.period = (at - s.offset) / s.block;
    s.size = (file->size() - s.offset) / (at - s.offset) * (at - s.offset);
    s.count = samples;
    // (Its name stands in the sample of it, which has the same number.)
    const std::string number = lowerCase(plainName(entry.path));
    for (const Entry& e : disc.files()) {
      uint8_t p[kHead];
      if (extensionOf(e.path) != "isf" || lowerCase(plainName(e.path)) != number) continue;
      if (auto sample = disc.open(e); sample && sample->read(0, p, sizeof p) && headed(p)) title = called(p);
      break;
    }
  } else if (headed(h)) {
    uint8_t p[kHead];
    s.rate = int(be32(h + 16)), s.count = int64_t(be32(h + 12)) / 16 * 28, s.block = kTurn, s.skip = kHead, title = called(h);
    for (int64_t sides = 1; sides <= 16 && file->read(sides * kTurn, p, sizeof p) && headed(p) && be32(p + 12) == be32(h + 12) && be32(p + 16) == be32(h + 16); ++sides) {
      if (sides % 2) s.beside += "s100", s.period += 2;
    }
    if (s.beside.empty() || s.rate < 8000 || s.rate > 48000) return false;
    s.size = file->size() / (s.period * kTurn) * (s.period * kTurn);
  } else return false;
  const int64_t most = s.size / (s.period * s.block) * (s.block / 16) * 28;
  s.count = std::min(s.count, most);
  if (s.size <= 0 || s.count < s.rate) return false;
  const std::string path = lowerCase(entry.path);
  // (The menu's samples: in a folder of their own, or beside the songs.)
  const bool sample = path.find("previews/") == 0 || (path.find("music/") == 0 && extensionOf(path) == "isf");
  // (A song's own number, the checksum of its short name, is written in capitals everywhere.)
  if (title.empty() || lowerCase(title) == lowerCase(plainName(entry.path))) title = titled(entry.path);
  tracks.push_back(rawTrack(entry.path, s, title + (sample ? " (Sample)" : "")));
  tracks.back().about = sample ? "sounds/sample" : path.find("music/") != std::string::npos ? "music/song" : "";
  return true;
}

bool slowedSong(const Entry& entry) {
  const std::string path = lowerCase(entry.path);
  return path.rfind("music/125/", 0) == 0 || path.rfind("music/150/", 0) == 0 || path.rfind("music/200/", 0) == 0;
}

bool koeiStreams(Container& disc, const Entry& entry, std::vector<Track>& tracks) {
  const auto file = disc.open(entry);
  uint8_t first[16];
  if (!file || entry.size < 0x1000 || !file->read(0, first, sizeof first)) return false;
  const std::string name = plainName(entry.path);
  std::vector<Track> found;
  RawSound sound;
  bool once = false;
  const auto add = [&] { found.push_back(koeiTrack(entry.path, sound, name + " " + std::to_string(found.size() + 1), once)); };
  const bool link = le32(first) == 0x4B4E494C;  // "LINK" (Kessen III)
  if ((le32(first) == 0x33B59 || link) && le32(first + 8) == kKoeiHead) {
    // A table says where each is, in sectors, and how long. (Kessen III has two in a row for each: one of them may be empty.)
    const size_t count = std::min<size_t>(le32(first + 4), 20000) * (link ? 2 : 1);
    std::vector<uint8_t> table(count * 8);
    if (!file->read(16, table.data(), table.size())) return false;
    int misses = 0;
    for (size_t i = 0; i < count && found.size() < 2000; ++i) {
      if (!le32(&table[i * 8 + 4])) continue;
      if (koeiHead(*file, entry.size, int64_t(le32(&table[i * 8])) * kKoeiHead, sound, &once)) add();
      // (An archive of other things is left after a look at its first ones.)
      else if (++misses > 40 && found.empty()) return false;
    }
  } else {
    for (int64_t at = 0; found.size() < 2000 && koeiHead(*file, entry.size, at, sound, &once); at = koeiNext(sound)) add();
  }
  if (found.empty()) return false;
  tracks.insert(tracks.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
  return true;
}

bool koeiAt(Container& disc, const std::string& path, const std::vector<int64_t>& heads, std::vector<Track>& tracks) {
  const Entry* entry = disc.find(path);
  const auto file = entry ? disc.open(*entry) : nullptr;
  if (!file) return false;
  RawSound sound;
  bool once = false;
  int number = 0;
  for (const int64_t at : heads) {
    if (!koeiHead(*file, entry->size, at, sound, &once)) return false;
    tracks.push_back(koeiTrack(path, sound, plainName(path) + " " + std::to_string(++number), once));
  }
  return true;
}

void koeiLying(Container& disc, std::vector<PsFound>& found, std::vector<Track>& tracks) {
  std::map<std::string, std::vector<PsFound*>> files;
  for (PsFound& f : found) files[f.file].push_back(&f);
  for (auto& [path, pieces] : files) {
    const Entry* entry = disc.find(path);
    const auto file = entry ? disc.open(*entry) : nullptr;
    if (!file) continue;
    std::map<int64_t, RawSound> heads;
    // (The song that covers this place, if one is known.)
    const auto covered = [&](int64_t at) {
      auto next = heads.upper_bound(at);
      return next != heads.begin() && at < koeiNext((--next)->second);
    };
    // Close before the beginning of a piece first; where one was found so, also further back: a quiet beginning is no
    // part of the piece, and the parts of a song with quiet moments follow one another.
    for (const int far : {3, 1024}) {
      for (const PsFound* f : pieces) {
        if (scanStopped()) return;
        const int64_t middle = f->at.start + (f->at.end - f->at.start) / 2;
        for (int back = 0; back < far && !covered(middle); ++back) {
          const int64_t at = (f->at.start & ~(kKoeiHead - 1)) - back * kKoeiHead;
          RawSound sound;
          if (at < 0) break;
          if (!koeiHead(*file, entry->size, at, sound)) continue;
          // (And those that follow it, short ones too.)
          for (int64_t next = at; heads.size() < 2000 && !heads.count(next) && koeiHead(*file, entry->size, next, sound); next = koeiNext(sound)) heads[next] = sound;
          break;
        }
      }
      if (heads.empty()) break;
    }
    int number = 0;
    for (const auto& [at, sound] : heads) {
      RawSound again;
      bool once = false;
      koeiHead(*file, entry->size, at, again, &once);
      tracks.push_back(koeiTrack(path, sound, plainName(path) + " " + std::to_string(++number), once));
    }
    for (PsFound* f : pieces) if (covered(f->at.start + (f->at.end - f->at.start) / 2)) f->file.clear();
  }
  std::erase_if(found, [](const PsFound& f) { return f.file.empty(); });
}

bool ps2Named(Container& disc, std::vector<Track>& tracks, std::string* engine) {
  const char* name = hitman(disc, tracks) ? "io-interactive" : theftAuto(disc, tracks) ? "grand-theft-auto" : kingdomHearts(disc, tracks) ? "kingdom-hearts" : nullptr;
  if (name && engine) *engine = name;
  return name;
}

} // namespace gamemusic
