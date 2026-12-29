// Sierra's adventures: AGI (King's Quest 1 to 3, songs for the PCjr's three square voices) and SCI (from King's Quest 4
// on, songs for the sound card's chip with the instruments in patch 3). Both keep everything in volumes with a list
// beside them. And id's audio files (Wolfenstein 3D), whose songs are the chip's registers written one after the other.
#include "dos.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "../gamemusic/dos_songs.h"

namespace gamemusic {

namespace {

std::string bareName(const std::string& path) { return lowerCase(path.substr(path.find_last_of('/') + 1)); }

const Entry* beside(Container& container, const std::string& path, const std::string& name) { return container.find(path.substr(0, path.find_last_of('/') + 1) + name); }

std::vector<uint8_t> readAll(Container& container, const Entry* entry) {
  if (!entry || entry->size <= 0 || entry->size > (64 << 20)) return {};
  auto source = container.open(*entry);
  std::vector<uint8_t> bytes(size_t(source ? source->size() : 0));
  if (!source || !source->read(0, bytes.data(), bytes.size())) return {};
  return bytes;
}

std::vector<uint8_t> part(Source& source, int64_t at, int64_t size) {
  if (size <= 0 || !liesIn(at, uint64_t(size), source.size())) return {};
  std::vector<uint8_t> bytes(static_cast<size_t>(size));
  return source.read(at, bytes.data(), bytes.size()) ? bytes : std::vector<uint8_t>();
}

// --- Unpacking -------------------------------------------------------------------------------------------------------------

struct Bits {
  const std::vector<uint8_t>& in;
  size_t at = 0;
  uint32_t kept = 0;
  int count = 0;
  bool done = false;
  uint32_t low(int n) {  // the first bit is the lowest
    while (count < n) { if (at >= in.size()) { done = true; return 0; } kept |= uint32_t(in[at++]) << count, count += 8; }
    const uint32_t v = kept & ((1u << n) - 1);
    kept >>= n, count -= n;
    return v;
  }
  uint32_t high(int n) {  // ... the highest
    while (count < n) { if (at >= in.size()) { done = true; return 0; } kept = kept << 8 | in[at++], count += 8; }
    count -= n;
    return kept >> count & ((1u << n) - 1);
  }
};

// Plain LZW, codes from 9 to 12 bits. `early`: a code sooner to the next width; `top`: the widest.
std::vector<uint8_t> unLzw(const std::vector<uint8_t>& in, size_t want, bool highFirst, bool early, int top) {
  std::vector<uint8_t> out;
  struct Link { uint16_t before; uint8_t last; };
  std::vector<Link> links(4098);
  Bits bits{in};
  int width = 9, next = 258, old = -1;
  uint8_t first = 0;
  std::vector<uint8_t> stack;
  while (out.size() < want && !bits.done) {
    const int code = int(highFirst ? bits.high(width) : bits.low(width));
    if (bits.done || code == 257) break;
    if (code == 256) { width = 9, next = 258, old = -1; continue; }
    if (old < 0) {
      if (code > 255) return {};
      old = code, first = uint8_t(code), out.push_back(first);
      continue;
    }
    int c = code;
    stack.clear();
    if (code >= next) {
      if (code > next) return {};
      stack.push_back(first), c = old;
    }
    while (c > 255) stack.push_back(links[size_t(c)].last), c = links[size_t(c)].before;
    first = uint8_t(c);
    stack.push_back(first);
    for (size_t i = stack.size(); i-- > 0 && out.size() < want;) out.push_back(stack[i]);
    if (next < 4096 && (next < (1 << width) || width < top)) {
      links[size_t(next)] = {uint16_t(old), first};
      ++next;
      if (next + (early ? 1 : 0) >= (1 << width) && width < top) ++width;
    }
    old = code;
  }
  return out.size() == want ? out : std::vector<uint8_t>();
}

// SCI's first one: every code stands for the one before it and the letter that followed.
std::vector<uint8_t> unSciLzw(const std::vector<uint8_t>& in, size_t want) {
  std::vector<uint8_t> out;
  std::vector<std::pair<size_t, size_t>> tokens(4096);
  Bits bits{in};
  int width = 9, next = 258, last = 511;
  while (out.size() < want && !bits.done) {
    const int code = int(bits.low(width));
    if (bits.done || code == 257) break;
    if (code == 256) { width = 9, next = 258, last = 511; continue; }
    const size_t at = out.size();
    size_t length = 1;
    if (code > 255) {
      if (code >= next) return {};
      length = tokens[size_t(code)].second + 1;
      for (size_t i = 0; i < length && out.size() < want; ++i) out.push_back(tokens[size_t(code)].first + i < out.size() ? out[tokens[size_t(code)].first + i] : 0);
    } else {
      out.push_back(uint8_t(code));
    }
    if (next > last && width < 12) ++width, last = last * 2 + 1;
    if (next <= last) tokens[size_t(next++)] = {at, length};
  }
  return out.size() == want ? out : std::vector<uint8_t>();
}

std::vector<uint8_t> unHuffman(const std::vector<uint8_t>& in, size_t want) {
  if (in.size() < 4) return {};
  const size_t nodes = in[0];
  const int stop = in[1] | 0x100;
  if (in.size() < 2 + nodes * 2) return {};
  Bits bits{in, 2 + nodes * 2};
  std::vector<uint8_t> out;
  while (out.size() < want && !bits.done) {
    size_t node = 0;
    int c = -1;
    while (node < nodes && in[2 + node * 2 + 1]) {
      const uint8_t ways = in[2 + node * 2 + 1];
      size_t step;
      if (bits.high(1)) {
        step = ways & 15;
        if (!step) { c = int(bits.high(8)) | 0x100; break; }
      } else {
        step = ways >> 4;
      }
      if (bits.done || !step) return {};
      node += step;
    }
    if (c < 0) { if (node >= nodes) return {}; c = in[2 + node * 2]; }
    if (c == stop) break;
    out.push_back(uint8_t(c));
  }
  return out.size() == want ? out : std::vector<uint8_t>();
}

// PKWARE's Data Compression Library ("implode").
std::vector<uint8_t> unImplode(const std::vector<uint8_t>& in, size_t want) {
  struct Table { std::array<int, 14> count{}; std::vector<int> symbol; };
  const auto make = [](std::initializer_list<int> runs) {
    std::vector<int> lengths;
    for (int r : runs) for (int n = (r >> 4) + 1; n > 0; --n) lengths.push_back(r & 15);
    Table t;
    for (int l : lengths) ++t.count[size_t(l)];
    std::array<int, 15> from{};
    for (size_t i = 1; i < 14; ++i) from[i + 1] = from[i] + t.count[i];
    t.symbol.resize(lengths.size());
    for (size_t s = 0; s < lengths.size(); ++s) if (lengths[s]) t.symbol[size_t(from[size_t(lengths[s])]++)] = int(s);
    return t;
  };
  static const Table letters = make({11, 124, 8, 7, 28, 7, 188, 13, 76, 4, 10, 8, 12, 10, 12, 10, 8, 23, 8, 9, 7, 6, 7, 8, 7, 6, 55, 8, 23, 24, 12, 11, 7, 9, 11, 12, 6, 7, 22, 5, 7, 24, 6, 11, 9, 6, 7, 22, 7, 11, 38, 7, 9, 8, 25, 11, 8, 11, 9, 12, 8, 12,
      5, 38, 5, 38, 5, 11, 7, 5, 6, 21, 6, 10, 53, 8, 7, 24, 10, 27, 44, 253, 253, 253, 252, 252, 252, 13, 12, 45, 12, 45, 12, 61, 12, 45, 44, 173});
  static const Table lengths = make({2, 35, 36, 53, 38, 23});
  static const Table places = make({2, 20, 53, 230, 247, 151, 248});
  static const int base[16] = {3, 2, 4, 5, 6, 7, 8, 9, 10, 12, 16, 24, 40, 72, 136, 264}, extra[16] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8};
  if (in.size() < 3 || in[0] > 1 || in[1] < 4 || in[1] > 6) return {};
  Bits bits{in, 2};
  const auto decode = [&](const Table& t) {
    int code = 0, first = 0, index = 0;
    for (size_t l = 1; l < 14; ++l) {
      code |= int(bits.low(1)) ^ 1;
      const int n = t.count[l];
      if (code < first + n) return t.symbol[size_t(index + code - first)];
      index += n, first = (first + n) << 1, code <<= 1;
      if (bits.done) return -1;
    }
    return -1;
  };
  std::vector<uint8_t> out;
  while (out.size() < want && !bits.done) {
    if (bits.low(1)) {
      const int s = decode(lengths);
      if (s < 0) return {};
      const int length = base[s] + int(extra[s] ? bits.low(extra[s]) : 0);
      if (length == 519) break;
      const int shift = length == 2 ? 2 : in[1];
      const int p = decode(places);
      if (p < 0) return {};
      const size_t far = (size_t(p) << shift) + bits.low(shift) + 1;
      if (far > out.size()) return {};
      for (int i = 0; i < length && out.size() < want; ++i) out.push_back(out[out.size() - far]);
    } else {
      const int c = in[0] ? decode(letters) : int(bits.low(8));
      if (c < 0) return {};
      out.push_back(uint8_t(c));
    }
  }
  return out.size() == want ? out : std::vector<uint8_t>();
}

// --- AGI ---------------------------------------------------------------------------------------------------------------------

struct ToneNote { int ticks; uint16_t divider; uint8_t quiet; };
struct ToneSongData { std::vector<ToneNote> voice[4]; int notes = 0, ticks = 0, tones = 0, noise = 0; };  // (tones, noise: for how long they sound)

std::shared_ptr<ToneSongData> toneSong(const std::vector<uint8_t>& b) {
  if (b.size() < 16) return nullptr;
  auto song = std::make_shared<ToneSongData>();
  for (int v = 0; v < 4; ++v) {
    size_t at = le16(&b[size_t(v) * 2]);
    if (at < 8 || at >= b.size()) return nullptr;
    int ticks = 0;
    while (at + 5 <= b.size()) {
      const int length = le16(&b[at]);
      if (length == 0xFFFF) break;
      ToneNote n;
      n.ticks = length;
      n.divider = v < 3 ? uint16_t((b[at + 2] & 63) << 4 | (b[at + 3] & 15)) : uint16_t(b[at + 3] & 7);
      n.quiet = b[at + 4] & 15;
      if (n.quiet < 15 && (n.divider || v == 3) && length) ++song->notes, (v < 3 ? song->tones : song->noise) += length;
      ticks += length;
      song->voice[v].push_back(n);
      at += 5;
    }
    if (ticks > 60 * 60 * 20) return nullptr;
    song->ticks = std::max(song->ticks, ticks);
  }
  return song->notes ? song : nullptr;
}

// The PCjr's and Tandy's sound chip: three square voices and noise.
class ToneSong {
public:
  static constexpr int kRate = 44100;
  explicit ToneSong(std::shared_ptr<const ToneSongData> song) : song_(std::move(song)) { restart(); }
  void restart() {
    for (Voice& v : voices_) v = Voice();
    noise_ = 0x4000, level_ = 0;
  }
  void render(int16_t* out, int frames) { run(out, frames); }
  void skip(int64_t frames) { run(nullptr, frames); }

private:
  struct Voice { size_t next = 0; double left = 0, phase = 0, step = 0; float loud = 0; int kind = 0; };

  void run(int16_t* out, int64_t frames) {
    constexpr double tick = kRate / 60.0;
    for (int64_t i = 0; i < frames; ++i) {
      double sum = 0;
      for (int k = 0; k < 4; ++k) {
        Voice& v = voices_[k];
        const auto& notes = song_->voice[k];
        while (v.left <= 0) {
          if (v.next >= notes.size()) { v.loud = 0, v.left = 1e12; break; }
          const ToneNote& n = notes[v.next++];
          v.left += n.ticks * tick;
          v.loud = n.quiet == 15 ? 0.0f : float(std::pow(10.0, -n.quiet / 10.0));
          if (k < 3) v.step = n.divider > 5 ? 111860.8 / n.divider / kRate : 0;
          else v.kind = n.divider, noise_ = 0x4000;
        }
        v.left -= 1;
        if (k == 3) {
          const int speed = v.kind & 3;
          v.step = speed == 3 ? voices_[2].step * 2 : 111860.8 / (16 << speed) / kRate * 2 / 2;
        }
        if (v.loud <= 0 || v.step <= 0) continue;
        v.phase += v.step;
        if (k == 3) {
          while (v.phase >= 1) {
            v.phase -= 1;
            const int in = v.kind & 4 ? (noise_ ^ noise_ >> 1) & 1 : noise_ & 1;
            noise_ = noise_ >> 1 | in << 14;
          }
          sum += (noise_ & 1 ? 1 : -1) * v.loud * 0.7;
          continue;
        }
        v.phase -= std::floor(v.phase);
        // (Edges rounded over one sample, or high notes would whistle.)
        double s = v.phase < 0.5 ? 1 : -1;
        const auto edge = [&](double t) { return t < v.step ? (t / v.step) * 2 - (t / v.step) * (t / v.step) - 1 : t > 1 - v.step ? std::pow((t - 1) / v.step, 2) + 2 * (t - 1) / v.step + 1 : 0.0; };
        s += edge(v.phase) - edge(v.phase < 0.5 ? v.phase + 0.5 : v.phase - 0.5);
        sum += s * v.loud;
      }
      if (!out) continue;
      level_ += (sum - level_) * 0.0021;
      const double s = (sum - level_) * 5200;
      out[0] = out[1] = int16_t(std::clamp(s, -32768.0, 32767.0)), out += 2;
    }
  }

  std::shared_ptr<const ToneSongData> song_;
  Voice voices_[4];
  int noise_ = 0x4000;
  double level_ = 0;
};

struct AgiList { std::vector<uint8_t> places; std::string volume; bool third = false; };

bool agiList(Container& container, const Entry& entry, AgiList& list) {
  const std::string name = bareName(entry.path);
  if (name.size() < 5 || !hasSuffix(name, "dir") || entry.size > 8192) return false;
  if (name == "snddir") {
    list.places = readAll(container, &entry), list.volume = "vol.";
  } else {
    const std::string game = name.substr(0, name.size() - 3);
    if (game == "log" || game == "pic" || game == "view" || !beside(container, entry.path, game + "vol.0")) return false;
    const auto all = readAll(container, &entry);
    if (all.size() < 8) return false;
    const size_t from = le16(&all[6]);
    if (from >= all.size()) return false;
    list.places.assign(all.begin() + int64_t(from), all.end()), list.volume = game + "vol.", list.third = true;
  }
  return list.places.size() >= 3 && beside(container, entry.path, list.volume + "0");
}

std::shared_ptr<ToneSongData> agiSong(Container& container, const Entry& entry, const AgiList& list, int number) {
  if (number < 0 || size_t(number) * 3 + 3 > list.places.size()) return nullptr;
  const uint8_t* p = &list.places[size_t(number) * 3];
  if (p[0] == 0xFF && p[1] == 0xFF) return nullptr;
  const int64_t at = (p[0] & 15) << 16 | p[1] << 8 | p[2];
  const Entry* volume = beside(container, entry.path, list.volume + std::to_string(p[0] >> 4));
  auto source = volume ? container.open(*volume) : nullptr;
  uint8_t head[7];
  if (!source || !source->read(at, head, list.third ? 7 : 5) || head[0] != 0x12 || head[1] != 0x34) return nullptr;
  const int plain = le16(head + 3), packed = list.third ? le16(head + 5) : plain;
  auto bytes = part(*source, at + (list.third ? 7 : 5), packed);
  if (packed != plain) bytes = unLzw(bytes, size_t(plain), false, true, 11);
  return toneSong(bytes);
}

// --- SCI -----------------------------------------------------------------------------------------------------------------------

struct SciPlace { int type = 0, number = 0, volume = 0; int64_t at = 0; };
struct SciList { std::vector<SciPlace> places; int style = 0; };  // 0: numbers of 16 bits; 1: lists by type

SciList sciList(Container& container, const Entry& entry) {
  SciList list;
  const auto b = readAll(container, &entry);
  if (b.size() < 12) return list;
  const auto volume = [&](int n) {
    char name[16];
    std::snprintf(name, sizeof name, "resource.%03d", n);
    return beside(container, entry.path, name);
  };
  std::map<int, std::shared_ptr<Source>> open;
  const auto fits = [&](const SciPlace& p, int style) {
    auto& source = open[p.volume];
    if (!source) if (const Entry* e = volume(p.volume)) source = container.open(*e);
    uint8_t h[9];
    if (!source || !source->read(p.at, h, 9)) return false;
    return style == 0 ? le16(h) == (p.type << 11 | p.number) : (h[0] & 127) == p.type && le16(h + 1) == p.number;
  };
  if (b.size() % 6 == 0 && std::all_of(b.end() - 6, b.end(), [](uint8_t x) { return x == 0xFF; })) {
    int best = -1;
    for (const int shift : {26, 28}) {
      std::vector<SciPlace> places;
      int good = 0;
      for (size_t at = 0; at + 6 <= b.size() - 6; at += 6) {
        const int id = le16(&b[at]);
        const uint32_t where = le32(&b[at + 2]);
        const SciPlace p{id >> 11, id & 0x7FF, int(where >> shift), int64_t(where & ((1u << shift) - 1))};
        if (p.type != 4 && p.type != 9) continue;
        if (fits(p, 0)) ++good, places.push_back(p);
      }
      if (good > best) best = good, list.places = std::move(places);
    }
    return list;
  }
  // Which types there are and where the list of each begins.
  std::vector<std::pair<int, size_t>> types;
  size_t at = 0;
  for (; at + 3 <= b.size(); at += 3) {
    types.emplace_back(b[at], le16(&b[at + 1]));
    if (b[at] == 0xFF) break;
    if ((b[at] & 127) > 20 || types.back().second > b.size() || types.size() > 30) return list;
  }
  if (types.size() < 2 || types.back().first != 0xFF) return list;
  size_t each = 6;
  for (size_t i = 0; i + 1 < types.size(); ++i) if ((types[i + 1].second - types[i].second) % 6) each = 5;
  int best = 0;
  for (const size_t size : {each, size_t(11) - each}) {
    std::vector<SciPlace> places;
    for (size_t i = 0; i + 1 < types.size(); ++i) {
      const int type = types[i].first & 127;
      if (type != 4 && type != 9) continue;
      for (size_t p = types[i].second; p + size <= types[i + 1].second && p + size <= b.size(); p += size) {
        SciPlace q{type, le16(&b[p]), 0, 0};
        if (size == 6) q.volume = b[p + 5] >> 4, q.at = le32(&b[p + 2]) & 0x0FFFFFFF;
        else q.at = int64_t(b[p + 2] | b[p + 3] << 8 | b[p + 4] << 16) * 2;
        if (fits(q, 1)) places.push_back(q);
      }
    }
    if (int(places.size()) > best) best = int(places.size()), list.places = std::move(places), list.style = 1;
  }
  return list;
}

std::vector<std::vector<uint8_t>> sciBytes(Container& container, const Entry& entry, const SciList& list, int type, int number) {
  std::vector<std::vector<uint8_t>> ways;  // (one method number has meant two things: whichever gives something of use)
  for (const SciPlace& p : list.places) {
    if (p.type != type || p.number != number) continue;
    char name[16];
    std::snprintf(name, sizeof name, "resource.%03d", p.volume);
    const Entry* e = beside(container, entry.path, name);
    auto source = e ? container.open(*e) : nullptr;
    uint8_t h[9];
    if (!source || !source->read(p.at, h, 9)) continue;
    const int skip = list.style ? 1 : 0;
    const int plain = le16(h + skip + 4), method = le16(h + skip + 6);
    int packed = le16(h + skip + 2);  // (some count four bytes of the head with it: that many too much does no harm)
    const int64_t at = p.at + skip + 8;
    if (method == 0) packed = plain;
    auto raw = part(*source, at, std::min<int64_t>(packed, source->size() - at));
    if (raw.empty() || !plain) continue;
    const auto add = [&](std::vector<uint8_t> b) { if (!b.empty()) ways.push_back(std::move(b)); };
    const size_t want = size_t(plain);
    if (method == 0) add(std::move(raw));
    else if (method == 1) add(unSciLzw(raw, want)), add(unHuffman(raw, want));
    else if (method == 2) add(unHuffman(raw, want)), add(unLzw(raw, want, true, true, 12));
    else if (method >= 18 && method <= 20) add(unImplode(raw, want));
    if (!ways.empty()) break;
  }
  return ways;
}

// The instruments for the chip: 48 (or 96) of 28 bytes, later 190 and a list of the drums' keys.
std::shared_ptr<OplBank> sciBank(const std::vector<uint8_t>& b) {
  // (Unpacked by the wrong method it is noise: every value here has few bits.)
  if (b.size() < 1344) return nullptr;
  int odd = 0;
  for (size_t i = 0; i < 48; ++i) {
    static const uint8_t most[28] = {3, 15, 7, 15, 15, 1, 15, 15, 63, 1, 1, 1, 1, 3, 15, 255, 15, 15, 1, 15, 15, 63, 1, 1, 1, 255, 3, 3};
    for (size_t k = 0; k < 28; ++k) odd += b[i * 28 + k] > most[k];
  }
  if (odd > 60) return nullptr;
  auto bank = std::make_shared<OplBank>();
  const auto add = [&](size_t at, int number) {
    const uint8_t* q = &b[at];
    const auto regs = [&](const uint8_t* o, int wave) {
      return std::array<uint8_t, 5>{uint8_t((o[9] & 1) << 7 | (o[10] & 1) << 6 | (o[5] & 1) << 5 | (o[11] & 1) << 4 | (o[1] & 15)), uint8_t((o[0] & 3) << 6 | (o[8] & 63)),
          uint8_t((o[3] & 15) << 4 | (o[6] & 15)), uint8_t((o[4] & 15) << 4 | (o[7] & 15)), uint8_t(wave & 3)};
    };
    OplPatch p;
    p.pair[0].mod = regs(q, q[26]), p.pair[0].car = regs(q + 13, q[27]);
    p.pair[0].link = uint8_t((q[2] & 7) << 1 | (q[12] & 1 ? 0 : 1));
    bank->patches[number] = p;
  };
  const size_t size = b.size();
  if (size == 5382 || size == 5384) {
    for (int i = 0; i < 190; ++i) add(size_t(i) * 28, i);
    for (int key = 27; key < 89; ++key) {
      const auto found = bank->patches.find(key + 101);
      if (found == bank->patches.end()) continue;
      OplPatch p = found->second;
      p.fixed = b[5320 + size_t(key - 27)];
      bank->drums[key] = p;
    }
    for (int i = 128; i < 190; ++i) bank->patches.erase(i);
  } else if (size >= 1344) {
    for (int i = 0; i < 48; ++i) add(size_t(i) * 28, i);
    if (size >= 2690) for (int i = 0; i < 48; ++i) add(1346 + size_t(i) * 28, 48 + i);
    if (size >= 2690) for (int i = 96; i < 128; ++i) bank->patches[i] = bank->patches[i - 96];
    else for (int i = 48; i < 128; ++i) bank->patches[i] = bank->patches[i % 48];
  } else {
    return nullptr;
  }
  bank->stereo = false;
  return bank;
}

struct SciTick { int64_t tick; int order; NoteEvent event; };

// One stream of events. False when they are something else.
bool sciEvents(const uint8_t* p, const uint8_t* end, uint32_t wanted, std::vector<SciTick>& out, int64_t& last, int64_t& loop) {
  int64_t tick = 0;
  uint8_t status = 0;
  int order = int(out.size());
  while (p < end) {
    while (p < end && *p == 0xF8) tick += 240, ++p;
    if (p >= end) break;
    tick += *p++;
    if (p >= end) break;
    if (*p == 0xFC) { last = std::max(last, tick); return true; }
    if (*p & 128) status = *p++;
    if (status == 0xF0) { while (p < end && *p != 0xF7) ++p; if (p < end) ++p; continue; }
    if (!(status & 128) || status >= 0xF0 || p >= end) return false;
    const uint8_t kind = status >> 4, channel = status & 15, a = *p++;
    uint8_t c = 0;
    if (kind != 12 && kind != 13) { if (p >= end) return false; c = *p++; }
    if ((a | c) & 128) return false;
    if (tick > 60 * 60 * 20) return false;
    last = std::max(last, tick);
    if (channel == 15) {
      if (kind == 12 && a == 127) loop = tick;
      continue;
    }
    if (!(wanted >> channel & 1)) continue;
    if (kind == 8 || kind == 9 || kind == 12 || kind == 14 || (kind == 11 && (a == 1 || a == 7 || a == 10 || a == 64 || a == 78 || a == 123))) out.push_back({tick, order++, {0, kind, channel, a, c}});
  }
  last = std::max(last, tick);
  return true;
}

std::shared_ptr<NoteSong> sciSong(const std::vector<uint8_t>& b, const std::shared_ptr<OplBank>& bank) {
  if (b.size() < 20) return nullptr;
  bank->levels = OplBank::Levels::Sci1;
  std::vector<SciTick> ticks;
  int64_t last = 0, loop = -1;
  // The later kind: a list of versions for the sound devices, each with its channels.
  const auto later = [&] {
    size_t at = 0;
    int tries = 0;
    std::vector<std::pair<size_t, size_t>> channels;
    while (at < b.size() && b[at] != 0xFF && ++tries < 20) {
      const int type = b[at++];
      std::vector<std::pair<size_t, size_t>> own;
      while (at + 6 <= b.size() && b[at] != 0xFF) {
        const size_t from = le16(&b[at + 2]), size = le16(&b[at + 4]);
        if (type != 0xF0 && (from + size > b.size() || size < 3 || from < at)) return false;
        own.emplace_back(from, size);
        at += 6;
      }
      if (at >= b.size() || b[at] != 0xFF) return false;
      ++at;
      if (own.size() > 17) return false;
      if (type == 0) channels = own;
    }
    if (channels.empty() || at >= b.size()) return false;
    for (const auto& [from, size] : channels) {
      const uint8_t number = b[from];
      if (number == 0xFE) continue;  // (a recording)
      if (!sciEvents(&b[from] + 2, &b[from] + size, 0x7FFF, ticks, last, loop)) return false;
    }
    return !ticks.empty();
  };
  if (!later()) {
    bank->levels = OplBank::Levels::Sci0;
    // The first kind: which channels are for which device, then one stream. Its first games said it in a byte each.
    bool good = false;
    for (const int each : {2, 1}) {
      uint32_t wanted = 0;
      const size_t head = 1 + size_t(each) * 16;
      if (b.size() <= head + 2) continue;
      for (int c = 0; c < 15; ++c) {
        const int flags = b[size_t(1 + c * each + each - 1)];
        if (c != 9 && (each == 2 ? flags & 4 : flags & 1)) wanted |= 1u << c;
      }
      ticks.clear(), last = 0, loop = -1;
      if (!wanted || !sciEvents(&b[head], b.data() + b.size(), wanted, ticks, last, loop)) continue;
      good = std::any_of(ticks.begin(), ticks.end(), [](const SciTick& t) { return t.event.kind == 9; });
      if (good) break;
    }
    if (!good) return nullptr;
  }
  std::stable_sort(ticks.begin(), ticks.end(), [](const SciTick& x, const SciTick& y) { return x.tick != y.tick ? x.tick < y.tick : x.order < y.order; });
  auto song = std::make_shared<NoteSong>();
  song->kind = "SCI", song->bank = bank;
  constexpr double each = OplSong::kRate / 60.0;
  for (SciTick& t : ticks) {
    t.event.at = std::llround(double(t.tick) * each);
    if (t.event.kind == 9 && t.event.b) ++song->notes;
    song->events.push_back(t.event);
  }
  song->length = std::llround(double(last) * each);
  if (loop >= 0 && last - loop > 120) song->loopStart = std::llround(double(loop) * each), song->loopEnd = song->length;
  return song->notes ? song : nullptr;
}

std::shared_ptr<OplBank> sciInstruments(Container& container, const Entry& entry, const SciList& list) {
  std::shared_ptr<OplBank> bank;
  if (const Entry* loose = beside(container, entry.path, "patch.003")) {
    auto b = readAll(container, loose);
    if (b.size() > 2 && (b[0] & 127) == 9) b.erase(b.begin(), b.begin() + 2 + b[1]);
    bank = sciBank(b);
  }
  if (!bank) for (const auto& b : sciBytes(container, entry, list, 9, 3)) if ((bank = sciBank(b))) break;
  if (!bank) {  // (the first games keep them inside the driver)
    const auto b = readAll(container, beside(container, entry.path, "adl.drv"));
    if (b.size() == 5684 || b.size() == 5720 || b.size() == 5727) bank = sciBank({b.begin() + 0x45A, b.begin() + 0x45A + 1344});
  }
  return bank;
}

// --- id's audio files --------------------------------------------------------------------------------------------------------

std::shared_ptr<NoteSong> idSong(const std::vector<uint8_t>& b, double rate) {
  // (length, then register, value, and how long to wait)
  if (b.size() < 300) return nullptr;
  const size_t length = le16(b.data());
  if (length < 256 || length % 4 || length + 2 > b.size() || le32(&b[2]) & 0xFFFF) return nullptr;
  auto song = std::make_shared<NoteSong>();
  song->kind = "IMF";
  double at = 0;
  for (size_t p = 2; p + 4 <= 2 + length; p += 4) {
    if (b[p] > 0xF5) return nullptr;
    song->events.push_back({int64_t(std::llround(at)), 1, 0, b[p], b[p + 1]});
    if (b[p] >= 0xB0 && b[p] <= 0xB8 && (b[p + 1] & 0x20)) ++song->notes;
    at += le16(&b[p + 2]) / rate * OplSong::kRate;
  }
  song->length = std::llround(at);
  if (at > OplSong::kRate * 1200.0) return nullptr;
  if (song->length > 3 * OplSong::kRate) song->loopStart = 0, song->loopEnd = song->length;
  return song->notes >= 8 ? song : nullptr;
}

// Commander Keen 4 to 6: the songs are Huffman-coded, their places and the code's table lie in the program, itself packed with LZEXE.
std::vector<uint8_t> unLzexe(const std::vector<uint8_t>& b) {
  if (b.size() < 64 || (std::memcmp(&b[28], "LZ91", 4) != 0 && std::memcmp(&b[28], "LZ09", 4) != 0)) return b;
  const size_t info = size_t(le16(&b[8]) + le16(&b[22])) * 16;
  if (info + 16 > b.size() || size_t(le16(&b[info + 8])) * 16 > info) return {};
  size_t p = info - size_t(le16(&b[info + 8])) * 16;
  std::vector<uint8_t> out;
  bool over = false;
  const auto byte = [&]() -> int { if (p < b.size()) return b[p++]; over = true; return 0; };
  int held = byte();
  held |= byte() << 8;
  int left = 16;
  const auto bit = [&] { const int v = held & 1; held >>= 1; if (--left == 0) { held = byte(); held |= byte() << 8; left = 16; } return v; };
  while (!over && out.size() < (4u << 20)) {
    if (bit()) { out.push_back(uint8_t(byte())); continue; }
    int length, back;
    if (!bit()) {
      length = bit() << 1;
      length |= bit();
      length += 2, back = 256 - byte();
    } else {
      const int low = byte(), high = byte();
      back = 8192 - (low | (high & ~7) << 5), length = (high & 7) + 2;
      if (length == 2) {
        length = byte();
        if (length == 0) break;
        if (length == 1) continue;
        ++length;
      }
    }
    if (back <= 0 || size_t(back) > out.size()) return {};
    for (int i = 0; i < length; ++i) out.push_back(out[out.size() - size_t(back)]);
  }
  return out;
}

struct KeenSongs {
  std::vector<uint32_t> places;
  std::vector<uint8_t> table, data;
  std::vector<uint8_t> chunk(size_t i) const {
    if (i + 1 >= places.size() || places[i + 1] <= places[i] + 4 || places[i + 1] > data.size()) return {};
    const size_t want = le32(&data[places[i]]);
    std::vector<uint8_t> out;
    int node = 254;
    for (size_t p = places[i] + 4; p < places[i + 1] && want < 65536 && out.size() < want; ++p)
      for (int k = 0; k < 8 && out.size() < want; ++k) {
        const int v = le16(&table[size_t(node * 4 + (data[p] >> k & 1) * 2)]);
        if (v < 256) out.push_back(uint8_t(v)), node = 254;
        else node = v - 256;
      }
    return out.size() == want ? out : std::vector<uint8_t>();
  }
};

KeenSongs keenSongs(Container& container, const Entry& entry) {
  KeenSongs songs;
  songs.data = readAll(container, &entry);
  const std::string folder = entry.path.substr(0, entry.path.size() - bareName(entry.path).size());
  for (const Entry& e : container.files()) {
    if (!hasSuffix(e.path, ".exe") || e.size < 60000 || e.size > 1000000 || e.path.compare(0, folder.size(), folder) != 0) continue;
    const auto program = unLzexe(readAll(container, &e));
    songs.places.clear();
    for (size_t i = 4; i + 4 <= program.size(); ++i) {
      if (le32(&program[i]) != songs.data.size()) continue;
      size_t from = i;
      while (from >= 4 && le32(&program[from - 4]) <= le32(&program[from])) from -= 4;
      if (i - from >= 16) { for (size_t p = from; p <= i; p += 4) songs.places.push_back(le32(&program[p])); break; }
    }
    if (songs.places.empty()) continue;
    // The table: 255 forks of two, in which every number below 510 stands once.
    for (size_t i = 0; i + 1020 <= program.size(); ++i) {
      if (le16(&program[i + 1018]) > 509 || le16(&program[i + 1016]) > 509) continue;
      std::array<bool, 510> seen{};
      bool good = true;
      for (size_t k = 510; good && k-- > 0;) { const int v = le16(&program[i + k * 2]); good = v < 510 && !seen[size_t(v)]; if (good) seen[size_t(v)] = true; }
      if (!good) continue;
      songs.table.assign(program.begin() + int64_t(i), program.begin() + int64_t(i) + 1020);
      for (size_t c = 0; c + 1 < songs.places.size(); ++c) if (idSong(songs.chunk(c), 560)) return songs;
    }
  }
  songs.places.clear();
  return songs;
}

bool keenAudio(const std::string& name) { return name.size() == 9 && name.rfind("audio.ck", 0) == 0 && name[8] >= '4' && name[8] <= '6'; }

std::vector<uint8_t> idChunk(Container& container, const Entry& entry, int number) {
  const std::string name = bareName(entry.path);
  const auto places = readAll(container, &entry);
  if (number < 0 || size_t(number) * 4 + 8 > places.size()) return {};
  const Entry* data = beside(container, entry.path, "audiot" + name.substr(8));
  auto source = data ? container.open(*data) : nullptr;
  const int64_t from = le32(&places[size_t(number) * 4]), to = le32(&places[size_t(number) * 4 + 4]);
  return source && to > from ? part(*source, from, to - from) : std::vector<uint8_t>();
}

// (Wolfenstein and the games made from it ask 700 times a second for the next notes, Apogee's and the Keens 560 times.)
double idRate(const std::string& name) {
  for (const char* k : {".wl", ".sod", ".sd", ".bs", ".co7", ".dmo", ".obc"}) if (name.find(k) != std::string::npos) return 700;
  return 560;
}

std::shared_ptr<NoteSong> listedNotes(Container& container, const Entry& entry, int number) {
  const std::string name = bareName(entry.path);
  if (name == "resource.map") {
    const SciList list = sciList(container, entry);
    const auto bank = sciInstruments(container, entry, list);
    if (bank) for (const auto& b : sciBytes(container, entry, list, 4, number)) if (auto song = sciSong(b, bank)) return song;
  } else if (name.rfind("audiohed.", 0) == 0) {
    return idSong(idChunk(container, entry, number), idRate(name));
  } else if (keenAudio(name)) {
    return number < 0 ? nullptr : idSong(keenSongs(container, entry).chunk(size_t(number)), 560);
  }
  return nullptr;
}

} // namespace

bool dosList(const std::string& path) {
  const std::string name = bareName(path);
  return name == "resource.map" || name.rfind("audiohed.", 0) == 0 || keenAudio(name) || (hasSuffix(name, "dir") && name.find('.') == std::string::npos);
}

std::vector<DosSong> dosListed(Container& container, const Entry& entry, const std::function<bool()>& stop) {
  std::vector<DosSong> songs;
  const std::string name = bareName(entry.path);
  const auto add = [&](int number, const NoteSong& n) {
    DosSong s;
    s.file = entry.path, s.number = number, s.kind = n.kind, s.notes = n.notes, s.tune = dosTune(n), s.name = "Song " + std::to_string(number);
    const bool round = n.loopEnd > n.loopStart && n.loopStart >= 0;
    s.seconds = double(round ? n.loopEnd : n.length) / OplSong::kRate, s.loop = round ? double(n.loopStart) / OplSong::kRate : -1;
    songs.push_back(s);
  };
  if (name == "resource.map") {
    const SciList list = sciList(container, entry);
    const auto bank = sciInstruments(container, entry, list);
    std::set<int> seen;
    if (bank) for (const SciPlace& p : list.places) {
      if (stop && stop()) return songs;
      if (p.type != 4 || !seen.insert(p.number).second) continue;
      for (const auto& b : sciBytes(container, entry, list, 4, p.number)) if (auto song = sciSong(b, bank)) { add(p.number, *song); break; }
    }
  } else if (name.rfind("audiohed.", 0) == 0) {
    for (int64_t i = 0; i < std::min<int64_t>(entry.size / 4, 2000); ++i) if (auto song = idSong(idChunk(container, entry, int(i)), idRate(name))) add(int(i), *song);
  } else if (keenAudio(name)) {
    const KeenSongs keen = keenSongs(container, entry);
    for (size_t i = 0; i + 1 < keen.places.size(); ++i) if (auto song = idSong(keen.chunk(i), 560)) add(int(i), *song);
  } else if (AgiList list; agiList(container, entry, list)) {
    for (size_t i = 0; i * 3 + 3 <= list.places.size() && i < 256; ++i) {
      if (stop && stop()) return songs;
      const auto song = agiSong(container, entry, list, int(i));
      if (!song) continue;
      DosSong s;
      s.file = entry.path, s.number = int(i), s.kind = "AGI", s.notes = song->notes, s.noise = song->tones < song->noise / 4, s.seconds = song->ticks / 60.0, s.name = "Song " + std::to_string(i);
      songs.push_back(s);
    }
  }
  return songs;
}

std::unique_ptr<PackPlayer> openDosListed(Container& container, const Entry& entry, int number, bool forever, bool quick) {
  if (AgiList list; agiList(container, entry, list)) {
    const auto song = agiSong(container, entry, list, number);
    return song ? std::make_unique<SongPlayer<ToneSong>>(std::make_unique<ToneSong>(song), song->ticks / 60.0, -1, forever) : nullptr;
  }
  const auto song = listedNotes(container, entry, number);
  if (!song) return nullptr;
  const bool round = song->loopEnd > song->loopStart && song->loopStart >= 0;
  return std::make_unique<SongPlayer<OplSong>>(std::make_unique<OplSong>(song, song->bank, quick), double(round ? song->loopEnd : song->length) / OplSong::kRate,
      round ? double(song->loopStart) / OplSong::kRate : -1, forever);
}

} // namespace gamemusic
