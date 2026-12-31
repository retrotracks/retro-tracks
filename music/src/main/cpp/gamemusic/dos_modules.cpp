// Tracker modules (ProTracker's MOD and its kin with more channels, Scream Tracker's S3M), read and played.
#include "dos_songs.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <set>

#include "internal.h"

namespace gamemusic {

namespace {

int big16(const uint8_t* p) { return p[0] << 8 | p[1]; }

// How many channels a MOD's mark stands for; 0: no such mark.
int modChannels(const uint8_t* m) {
  static const struct { const char* mark; int channels; } marks[] = {{"M.K.", 4}, {"M!K!", 4}, {"M&K!", 4}, {"N.T.", 4}, {"FLT4", 4}, {"4CHN", 4}, {"6CHN", 6}, {"8CHN", 8}, {"FLT8", 8}, {"CD81", 8}, {"OKTA", 8}, {"OCTA", 8}};
  for (const auto& k : marks) if (std::memcmp(m, k.mark, 4) == 0) return k.channels;
  if (m[2] == 'C' && m[3] == 'H' && m[0] >= '1' && m[0] <= '3' && m[1] >= '0' && m[1] <= '9') return (m[0] - '0') * 10 + m[1] - '0';
  if (m[1] == 'C' && m[2] == 'H' && m[3] == 'N' && m[0] >= '1' && m[0] <= '9') return m[0] - '0';
  return 0;
}

struct ModHead { int channels = 0, patterns = 0, length = 0; size_t samples = 0; };

bool modHead(const uint8_t* b, size_t size, ModHead& h) {
  if (size < 1084 + 1024) return false;
  h.channels = modChannels(b + 1080);
  h.length = b[950];
  if (!h.channels || h.channels > 32 || h.length == 0 || h.length > 128) return false;
  int most = 0;
  for (int i = 0; i < 128; ++i) if (b[952 + i] < 128) most = std::max(most, int(b[952 + i])); else if (i < h.length) return false;
  h.patterns = most + 1;
  bool any = false;
  for (int i = 0; i < 31; ++i) {
    const uint8_t* s = b + 20 + i * 30;
    if (s[24] > 15 || s[25] > 64) return false;
    h.samples += size_t(big16(s + 22)) * 2;
    any = any || big16(s + 22) > 1;
  }
  return any;
}

constexpr int kPeriods[12] = {1712, 1616, 1525, 1440, 1357, 1281, 1209, 1141, 1077, 1017, 961, 907};

int noteOf(int period) {  // 1 = C of octave 0
  if (period <= 0) return 0;
  const double n = 12 * std::log2(1712.0 / period);
  return std::clamp(int(std::lround(n)) + 1, 1, 119);
}

} // namespace

size_t modSize(const uint8_t* b, size_t size) {
  ModHead h;
  if (!modHead(b, size, h)) return 0;
  const size_t whole = 1084 + size_t(h.patterns) * size_t(h.channels) * 256 + h.samples;
  // (Many end a little short.)
  return whole <= size ? whole : 1084 + size_t(h.patterns) * size_t(h.channels) * 256 + h.samples / 2 <= size ? size : 0;
}

std::shared_ptr<Module> modModule(const uint8_t* b, size_t size) {
  ModHead h;
  if (!modHead(b, size, h)) return nullptr;
  auto m = std::make_shared<Module>();
  m->kind = "MOD", m->channels = h.channels, m->amiga = h.channels == 4;
  for (int i = 0; i < 20 && b[i] >= 32 && b[i] < 127; ++i) m->title += char(b[i]);
  for (int i = 0; i < h.length; ++i) m->order.push_back(b[952 + i]);
  const uint8_t* p = b + 1084;
  for (int i = 0; i < h.patterns; ++i) {
    std::vector<ModuleCell> cells(size_t(64 * h.channels));
    for (ModuleCell& c : cells) {
      if (p + 4 > b + size) return nullptr;
      c.instrument = uint8_t((p[0] & 0xF0) | p[2] >> 4);
      c.note = uint8_t(noteOf((p[0] & 15) << 8 | p[1]));
      c.effect = p[2] & 15, c.value = p[3];
      if (c.instrument > 31) return nullptr;
      p += 4;
    }
    m->patterns.push_back(std::move(cells));
  }
  m->samples.emplace_back();
  for (int i = 0; i < 31; ++i) {
    const uint8_t* s = b + 20 + i * 30;
    ModuleSample q;
    const size_t length = std::min<size_t>(size_t(big16(s + 22)) * 2, size_t(b + size - p));
    q.volume = std::min<int>(s[25], 64);
    const int fine = (s[24] & 8) ? int(s[24] & 7) - 8 : s[24] & 7;
    q.middle = 8363 * std::pow(2.0, fine / 96.0);
    q.data.resize(length);
    for (size_t k = 0; k < length; ++k) q.data[k] = float(int8_t(p[k])) / 128.0f;
    if (length >= 2) q.data[0] = q.data[1] = 0;
    p += length;
    int64_t from = int64_t(big16(s + 26)) * 2;
    const int64_t span = int64_t(big16(s + 28)) * 2;
    if (span > 2 && from + span > int64_t(length)) from = big16(s + 26);  // (old ones say it in bytes)
    if (span > 2 && from < int64_t(length)) q.loopStart = from, q.loopEnd = std::min<int64_t>(from + span, int64_t(length));
    m->samples.push_back(std::move(q));
  }
  for (int i = 0; i < h.channels; ++i) m->pan.push_back((i & 3) == 0 || (i & 3) == 3 ? 0.3f : 0.7f);
  return m;
}

size_t s3mSize(const uint8_t* b, size_t size) {
  if (size < 0x70 || std::memcmp(b + 0x2C, "SCRM", 4) != 0 || b[0x1D] != 16) return 0;
  const size_t orders = le16(b + 0x20), tones = le16(b + 0x22), patterns = le16(b + 0x24);
  if (!orders || orders > 256 || tones > 255 || patterns > 255 || 0x60 + orders + (tones + patterns) * 2 > size) return 0;
  size_t most = 0x60 + orders + (tones + patterns) * 2;
  const uint8_t* t = b + 0x60 + orders;
  for (size_t i = 0; i < tones; ++i) {
    const size_t at = size_t(le16(t + i * 2)) * 16;
    if (!at) continue;
    if (at + 0x50 > size) return 0;
    most = std::max(most, at + 0x50);
    if (b[at] != 1) continue;
    const size_t data = (size_t(b[at + 13]) << 16 | le16(b + at + 14)) * 16;
    size_t length = le32(b + at + 16);
    if (b[at + 31] & 4) length *= 2;
    if (b[at + 31] & 2) length *= 2;
    if (data && data < size) most = std::max(most, std::min(size, data + length));
  }
  for (size_t i = 0; i < patterns; ++i) {
    const size_t at = size_t(le16(t + (tones + i) * 2)) * 16;
    if (at && at + 2 <= size) most = std::max(most, std::min(size, at + le16(b + at)));
  }
  return most;
}

std::shared_ptr<Module> s3mModule(const uint8_t* b, size_t size) {
  if (!s3mSize(b, size)) return nullptr;
  auto m = std::make_shared<Module>();
  m->kind = "S3M", m->screamer = true, m->channels = 32;
  for (int i = 0; i < 28 && b[i] >= 32 && b[i] < 127; ++i) m->title += char(b[i]);
  const size_t orders = le16(b + 0x20), tones = le16(b + 0x22), patterns = le16(b + 0x24);
  m->fastSlides = le16(b + 0x28) == 0x1300 || (le16(b + 0x26) & 64);
  const bool plain = le16(b + 0x2A) == 1;  // signed samples
  m->global = std::min<int>(b[0x30], 64), m->speed = b[0x31] ? b[0x31] : 6, m->tempo = b[0x32] > 32 ? b[0x32] : 125;
  const bool stereo = b[0x33] & 128;
  for (int i = 0; i < 32; ++i) {
    const int c = b[0x40 + i];
    m->pan.push_back(!stereo || c >= 16 ? 0.5f : c < 8 ? 0.25f : 0.75f);
  }
  if (b[0x35] == 0xFC) {
    const uint8_t* pans = b + 0x60 + orders + (tones + patterns) * 2;
    for (int i = 0; i < 32 && pans + i < b + size; ++i) if (pans[i] & 32) m->pan[size_t(i)] = float(pans[i] & 15) / 15.0f;
  }
  for (size_t i = 0; i < orders; ++i) m->order.push_back(b[0x60 + i]);
  const uint8_t* t = b + 0x60 + orders;
  m->samples.emplace_back();
  for (size_t i = 0; i < tones; ++i) {
    ModuleSample q;
    const size_t at = size_t(le16(t + i * 2)) * 16;
    if (at && b[at] == 1) {
      const uint8_t* h = b + at;
      const size_t data = (size_t(h[13]) << 16 | le16(h + 14)) * 16, length = le32(h + 16);
      const bool wide = h[31] & 4;
      if (data < size && length < (16u << 20)) {
        const size_t have = std::min<size_t>(length, (size - data) / (wide ? 2 : 1));
        q.data.resize(have);
        for (size_t k = 0; k < have; ++k) {
          if (wide) q.data[k] = float(plain ? int16_t(le16(b + data + k * 2)) : int(le16(b + data + k * 2)) - 32768) / 32768.0f;
          else q.data[k] = float(plain ? int8_t(b[data + k]) : int(b[data + k]) - 128) / 128.0f;
        }
        const int64_t from = le32(h + 20), to = le32(h + 24);
        if ((h[31] & 1) && from < to && from < int64_t(have)) q.loopStart = from, q.loopEnd = std::min<int64_t>(to, int64_t(have));
      }
      q.volume = std::min<int>(h[28], 64);
      q.middle = le32(h + 32) ? le32(h + 32) : 8363;
    }
    m->samples.push_back(std::move(q));
  }
  for (size_t i = 0; i < patterns; ++i) {
    std::vector<ModuleCell> cells(64 * 32);
    const size_t at = size_t(le16(t + (tones + i) * 2)) * 16;
    if (at && at + 2 < size) {
      const uint8_t *p = b + at + 2, *end = b + size;
      for (int row = 0; row < 64 && p < end;) {
        const uint8_t what = *p++;
        if (!what) { ++row; continue; }
        ModuleCell& c = cells[size_t(row * 32 + (what & 31))];
        if ((what & 32) && p + 2 <= end) {
          const uint8_t n = *p++;
          c.instrument = *p++;
          c.note = n == 255 ? 0 : n == 254 ? 254 : uint8_t(std::min(119, (n >> 4) * 12 + (n & 15) + 1));
        }
        if ((what & 64) && p < end) c.volume = *p++;
        if ((what & 128) && p + 2 <= end) c.effect = *p++, c.value = *p++;
      }
    }
    m->patterns.push_back(std::move(cells));
  }
  return m;
}

// Epic MegaGames' modules (MASI). The older form is a Scream Tracker module in other clothes; the newer one is built of
// chunks. Both number their effects in their own way: turned into Scream Tracker's here.
static void psmEffect(ModuleCell& c, bool chunks, int effect, int v) {
  const auto set = [&](char letter, int value) { c.effect = uint8_t(letter - 64), c.value = uint8_t(value); };
  const auto glide = [&](int x) { return chunks ? (x < 4 ? x | 0xF0 : x >> 2) : x; };
  if (!chunks) {  // (the older numbers, as the newer ones)
    static const std::map<int, int> as = {{0x0A, 0x0B}, {0x0B, 0x0C}, {0x0C, 0x0D}, {0x0D, 0x0E}, {0x0E, 0x0F}, {0x10, 0x10}, {0x11, 0x12}, {0x14, 0x15}, {0x15, 0x16}, {0x16, 0x17}, {0x17, 0x18}, {0x1E, 0x1F}, {0x1F, 0x20},
      {0x28, 0x29}, {0x29, 0x2A}, {0x2A, 0x2B}, {0x2B, 0x2C}, {0x32, 0x33}, {0x33, 0x34}, {0x34, 0x35}, {0x35, 0x36}, {0x3C, 0x3D}, {0x3D, 0x3E}, {0x46, 0x47}, {0x47, 0x48}, {0x48, 0x49}};
    if (effect > 4) { const auto found = as.find(effect); effect = found == as.end() ? 0 : found->second; }
  }
  switch (effect) {
    case 0x01: set('D', (chunks ? (v & 0x1E) << 3 : v << 4) | 0x0F); break;
    case 0x02: set('D', (chunks ? v << 3 : v << 4) & 0xF0); break;
    case 0x03: set('D', (chunks ? v >> 1 : v) | 0xF0); break;
    case 0x04: set('D', !chunks ? v & 15 : v < 2 ? v | 0xF0 : (v >> 1) & 15); break;
    case 0x0B: set('F', glide(v) | 0xF0); break;
    case 0x0C: set('F', glide(v)); break;
    case 0x0D: set('E', glide(v) | 0xF0); break;
    case 0x0E: set('E', glide(v)); break;
    case 0x0F: set('G', chunks ? v >> 2 : v); break;
    case 0x10: set('L', chunks ? v & 0xF0 : v << 4); break;
    case 0x12: set('L', chunks ? (v >> 4) & 15 : v & 15); break;
    case 0x15: set('H', v); break;
    case 0x16: set('S', 0x30 | (v & 15)); break;
    case 0x17: set('K', chunks ? v | 0xF0 : v << 4); break;
    case 0x18: set('K', chunks ? v : v & 15); break;
    case 0x1F: set('R', v); break;
    case 0x20: set('S', 0x40 | (v & 15)); break;
    case 0x29: set('O', v); break;
    case 0x2A: set('Q', v & 15); break;
    case 0x2B: set('S', 0xC0 | (v & 15)); break;
    case 0x2C: set('S', 0xD0 | (v & 15)); break;
    case 0x33: set('B', chunks ? v / 2 : v); break;
    case 0x34: set('C', v); break;
    case 0x35: set('S', 0xB0 | (v & 15)); break;
    case 0x36: set('S', 0xE0 | (v & 15)); break;
    case 0x3D: set('A', v); break;
    case 0x3E: set('T', v); break;
    case 0x47: set('J', v); break;
    case 0x49: set('S', 0x80 | (v & 15)); break;
  }
}

size_t psmSize(const uint8_t* b, size_t size) {
  if (size < 64 || std::memcmp(b, "PSM", 3) != 0) return 0;
  if (b[3] == ' ') return std::memcmp(b + 8, "FILE", 4) == 0 && le32(b + 4) > 64 && size_t(le32(b + 4)) + 12 <= size + 64 ? std::min<size_t>(size, size_t(le32(b + 4)) + 12) : 0;
  if (b[3] != 0xFE || size < 146 || b[63] != 0x1A) return 0;
  const size_t tones = le16(b + 76), at = le32(b + 94);
  if (!le16(b + 74) || !tones || tones > 255 || at + tones * 64 > size) return 0;
  size_t end = at + tones * 64;
  for (size_t i = 0; i < tones; ++i) end = std::max(end, size_t(le32(b + at + i * 64 + 37)) + size_t(le32(b + at + i * 64 + 48)));
  return end <= size + 64 ? std::min(end, size) : 0;
}

static void psmRows(std::vector<ModuleCell>& cells, int channels, bool chunks, const uint8_t* p, const uint8_t* end, int row) {
  while (p < end) {
    const uint8_t what = *p++;
    int channel = what & 31;
    if (chunks) { if (p >= end) return; channel = *p++; }
    else if (!what) return;
    ModuleCell none, &c = channel < channels ? cells[size_t(row * (channels + 1) + channel)] : none;
    const auto take = [&]() { return p < end ? int(*p++) : 0; };
    if (what & 0x80) {
      const int n = take();
      if (chunks) c.note = n == 255 ? 254 : uint8_t(std::min(119, (n >> 4) * 12 + (n & 15) + 1));
      else c.note = uint8_t(std::min(119, n + 36 - 12)), c.instrument = uint8_t(take());
    }
    if (chunks && (what & 0x40)) c.instrument = uint8_t(take() + 1);
    if (what & (chunks ? 0x20 : 0x40)) { const int v = take(); c.volume = uint8_t(chunks ? (std::min(v, 127) + 1) / 2 : std::min(v, 64)); }
    if (what & (chunks ? 0x10 : 0x20)) {
      const int effect = take();
      int v = take();
      if (effect == (chunks ? 0x29 : 0x28)) v = take(), take();  // (three bytes long: the middle one)
      if (chunks && effect == 0x33) take();
      psmEffect(c, chunks, effect, v);
    }
  }
}

std::shared_ptr<Module> psmModule(const uint8_t* b, size_t size) {
  if (!psmSize(b, size)) return nullptr;
  auto m = std::make_shared<Module>();
  m->kind = "PSM", m->screamer = true;
  m->samples.emplace_back();
  const auto text = [&](const uint8_t* p, size_t most) { std::string s; for (size_t i = 0; i < most && p + i < b + size && p[i] >= 32 && p[i] < 127; ++i) s += char(p[i]); return s; };
  // (One channel more than it has: patterns shorter than 64 rows end with a break there.)
  const auto pattern = [&](int channels, int rows) {
    std::vector<ModuleCell> cells(size_t(64 * (channels + 1)));
    if (rows > 0 && rows < 64) cells[size_t((rows - 1) * (channels + 1) + channels)].effect = 3;
    return cells;
  };
  const auto sound = [&](size_t number, const uint8_t* data, size_t length, int flags, int64_t from, int64_t to, int volume, double middle, bool wide, bool plain) {
    if (number > 255) return;
    if (m->samples.size() <= number) m->samples.resize(number + 1);
    ModuleSample& q = m->samples[number];
    q.volume = std::min(volume, 64), q.middle = middle > 100 ? middle : 8363;
    if (data >= b + size) return;
    const size_t have = std::min(length, size_t(b + size - data) / (wide ? 2 : 1));
    q.data.resize(have);
    int sum = 0;
    for (size_t k = 0; k < have; ++k) {  // (each value is the step from the one before)
      if (wide) sum = plain ? le16(data + k * 2) - 32768 : int16_t(sum + le16(data + k * 2)), q.data[k] = float(sum) / 32768.0f;
      else sum = plain ? data[k] - 128 : int8_t(sum + data[k]), q.data[k] = float(sum) / 128.0f;
    }
    if (flags && from < to && from < int64_t(have)) q.loopStart = from, q.loopEnd = std::min<int64_t>(to, int64_t(have));
  };

  if (b[3] != ' ') {
    m->title = text(b + 4, 59);
    if (m->title == "User") m->title.clear();  // (what the tracker writes when nobody named it)
    m->speed = b[67] ? b[67] : 6, m->tempo = b[68] > 32 ? b[68] : 125;
    const size_t orders = le16(b + 70), patterns = le16(b + 74), tones = le16(b + 76), order = le32(b + 82), pan = le32(b + 86), at = le32(b + 90), list = le32(b + 94);
    const int channels = std::min(32, std::max<int>(1, le16(b + 78)));
    m->channels = channels + 1;
    if (order + orders > size || pan + size_t(channels) > size) return nullptr;
    for (size_t i = 0; i < orders; ++i) m->order.push_back(b[order + i]);
    for (int i = 0; i < channels; ++i) m->pan.push_back(float(15 - (b[pan + size_t(i)] & 15)) / 15.0f);
    m->pan.push_back(0.5f);
    size_t p = at;
    for (size_t i = 0; i < patterns && p + 4 <= size; ++i) {
      const size_t whole = (size_t(le16(b + p)) + 15) & ~size_t(15);
      const int rows = b[p + 2];
      auto cells = pattern(channels, rows);
      const uint8_t *q = b + p + 4, *end = b + std::min(size, p + std::max<size_t>(whole, 4));
      for (int row = 0; row < std::min(rows, 64) && q < end; ++row) {
        const uint8_t* to = q;  // (a row ends with a nought: found by reading over its cells)
        while (to < end && *to) {
          const uint8_t what = *to++;
          to += (what & 0x80 ? 2 : 0) + (what & 0x40 ? 1 : 0);
          if (what & 0x20) to += to < end && *to == 0x28 ? 4 : 2;
        }
        psmRows(cells, channels, false, q, std::min(to, end), row);
        q = to + 1;
      }
      m->patterns.push_back(std::move(cells));
      p += std::max<size_t>(whole, 4);
    }
    for (size_t i = 0; i < tones; ++i) {
      const uint8_t* h = b + list + i * 64;
      const int flags = h[47], fine = h[60];
      const bool wide = flags & 4;
      const double middle = le16(h + 62) * std::pow(2.0, ((fine >> 4) - 7) / 12.0 + ((fine & 15) >= 8 ? (fine & 15) - 16 : fine & 15) / 96.0);
      sound(le16(h + 45), b + std::min<size_t>(size, le32(h + 37)), le32(h + 48) / (wide ? 2 : 1), flags & 0x80, le32(h + 52), le32(h + 56), h[61], middle, wide, flags & 8);
    }
    return m->order.empty() || m->patterns.empty() ? nullptr : m;
  }

  // The newer form.
  struct Piece { std::string id; const uint8_t* data; size_t size; };
  const auto pieces = [&](const uint8_t* p, const uint8_t* end) {
    std::vector<Piece> list;
    while (p + 8 <= end) {
      const size_t n = std::min<size_t>(le32(p + 4), size_t(end - p - 8));
      list.push_back({std::string(reinterpret_cast<const char*>(p), 4), p + 8, n});
      p += 8 + n;
    }
    return list;
  };
  const auto all = pieces(b + 12, b + size);
  int channels = 4;
  for (const Piece& s : all) if (s.id == "SONG" && s.size > 11) channels = std::max(channels, std::min<int>(s.data[10], 32));
  m->channels = channels + 1, m->pan.assign(size_t(channels) + 1, 0.5f);
  std::map<std::string, int> numbers;
  bool first = true;
  for (const Piece& s : all) {
    if (s.id == "TITL") m->title = text(s.data, s.size);
    if (s.id != "PBOD" || s.size < 12) continue;
    const size_t skip = std::memcmp(s.data + 4, "PATT", 4) == 0 ? 8 : 4;
    const std::string name(reinterpret_cast<const char*>(s.data + 4), skip);
    const uint8_t *p = s.data + 4 + skip, *end = s.data + s.size;
    const int rows = le16(p);
    p += 2;
    auto cells = pattern(channels, rows);
    for (int row = 0; row < std::min(rows, 64) && p + 2 <= end; ++row) {
      const size_t n = std::max<size_t>(2, le16(p));
      psmRows(cells, channels, true, p + 2, std::min(end, p + n), row);
      p += n;
    }
    numbers.emplace(name, int(m->patterns.size()));
    m->patterns.push_back(std::move(cells));
  }
  for (const Piece& s : all) {
    if (s.id == "SONG" && s.size > 11) {
      if (!first) m->order.push_back(255);
      for (const Piece& t : pieces(s.data + 11, s.data + s.size)) {
        if (t.id != "OPLH" || t.size < 3) continue;
        const uint8_t *p = t.data + 2, *end = t.data + t.size;
        int step = 0, begins = -1;
        for (; p < end && *p; ++step) {
          const uint8_t what = *p++;
          if (what == 1) {
            const size_t n = p + 8 <= end && std::memcmp(p, "PATT", 4) == 0 ? 8 : 4;
            if (p + n > end) break;
            if (begins < 0) begins = step;
            const auto found = numbers.find(std::string(reinterpret_cast<const char*>(p), n));
            m->order.push_back(found == numbers.end() ? 254 : found->second);
            p += n;
          } else if (what == 4) {
            if (p + 2 <= end && begins >= 0 && le16(p) >= begins && first) m->restart = le16(p) - begins;
            p += 2;
          } else if (what == 7 || what == 8) {
            if (p < end && first && *p) { if (what == 7) m->speed = *p; else m->tempo = *p; }
            ++p;
          } else if (what == 0x0D) {
            if (p + 3 <= end && first && p[0] < channels && p[2] == 0) m->pan[p[0]] = float(p[1] ^ 128) / 255.0f;
            p += 3;
          } else {
            p += what == 2 ? 4 : what == 3 || what == 5 ? 2 : what == 6 ? 1 : what == 0x0C ? 6 : what == 0x0E ? 2 : 1 << 20;
          }
        }
      }
      first = false;
    } else if (s.id == "DSMP" && s.size >= 96) {
      const uint8_t* h = s.data;
      sound(size_t(le16(h + 52)) + 1, h + 96, std::min<size_t>(le32(h + 54), s.size - 96), h[0] & 0x80, le32(h + 58), le32(h + 62) == 0xFFFFFFFFu ? le32(h + 54) : le32(h + 62), (h[68] + 1) / 2, le16(h + 73), false, false);
    }
  }
  return m->order.empty() || m->patterns.empty() ? nullptr : m;
}

// The DSMI library's modules: a head, for every place of the order the track of each channel, the samples' heads, then the
// tracks (a row, a command and a value each time) and the samples' data in the order of their numbers.
static bool amfRead(const uint8_t* b, size_t size, size_t& whole, Module* m) {
  if (size < 80 || std::memcmp(b, "AMF", 3) != 0 || b[3] < 10 || b[3] > 14) return false;
  const int version = b[3], tones = b[36], places = b[37], tracks = le16(b + 38), channels = b[40];
  if (!tones || !places || !tracks || channels < 1 || channels > 32) return false;
  size_t at = 41 + (version >= 13 ? 32 : 16);
  const uint8_t* pans = b + 41;
  int tempo = 125, speed = 6;
  if (version >= 13) tempo = b[at] ? b[at] : 125, speed = b[at + 1] ? b[at + 1] : 6, at += 2;
  const size_t order = at, step = size_t(channels) * 2 + (version >= 14 ? 2 : 0);
  at += step * size_t(places);
  const size_t heads = at;
  at += size_t(tones) * 65;
  const size_t map = at;
  at += size_t(tracks) * 2;
  if (at > size) return false;
  int most = 0;
  for (int i = 0; i < tracks; ++i) most = std::max(most, int(le16(b + map + size_t(i) * 2)));
  std::vector<std::pair<size_t, size_t>> events(size_t(most) + 1);
  for (int i = 1; i <= most; ++i) {
    if (at + 3 > size) return false;
    const size_t count = size_t(le16(b + at));
    if (at + 3 + count * 3 > size) return false;
    events[size_t(i)] = {at + 3, count};
    at += 3 + count * 3;
  }
  std::map<uint32_t, uint32_t> lengths;
  for (int i = 0; i < tones; ++i) {
    const uint8_t* h = b + heads + size_t(i) * 65;
    if (h[0] > 1) return false;
    if (h[0] == 1) lengths[le32(h + 46)] = std::max(lengths[le32(h + 46)], le32(h + 50));
  }
  std::map<uint32_t, size_t> data;
  for (const auto& [number, length] : lengths) {
    data[number] = at;
    if (length > (16u << 20)) return false;
    at += length;
  }
  if (at > size + 4096) return false;  // (some end a little early)
  whole = std::min(at, size);
  if (!m) return true;
  m->kind = "AMF", m->screamer = true, m->channels = channels + 1, m->speed = speed, m->tempo = tempo;
  for (int i = 4; i < 36 && b[i] >= 32 && b[i] < 127; ++i) m->title += char(b[i]);
  for (int i = 0; i < channels; ++i) m->pan.push_back(version >= 13 ? std::clamp((int8_t(pans[i]) + 64) / 128.0f, 0.0f, 1.0f) : (i & 3) == 0 || (i & 3) == 3 ? 0.25f : 0.75f);
  m->pan.push_back(0.5f);
  m->samples.emplace_back();
  for (int i = 0; i < tones; ++i) {
    const uint8_t* h = b + heads + size_t(i) * 65;
    ModuleSample q;
    if (h[0] == 1) {
      const size_t from = data[le32(h + 46)], have = std::min<size_t>(le32(h + 50), from < size ? size - from : 0);
      q.data.resize(have);
      for (size_t k = 0; k < have; ++k) q.data[k] = float(int(b[from + k]) - 128) / 128.0f;
      const int64_t start = le32(h + 57), end = std::min<int64_t>(le32(h + 61), int64_t(have));
      if (start + 2 < end) q.loopStart = start, q.loopEnd = end;
    }
    q.volume = std::min<int>(h[56], 64);
    q.middle = le16(h + 54) ? le16(h + 54) : 8363;
    m->samples.push_back(std::move(q));
  }
  for (int i = 0; i < places; ++i) {
    const uint8_t* p = b + order + size_t(i) * step;
    const int rows = version >= 14 ? std::clamp(int(le16(p)), 1, 64) : 64;
    if (version >= 14) p += 2;
    std::vector<ModuleCell> cells(size_t(64 * m->channels));
    for (int c = 0; c < channels; ++c) {
      const int track = le16(p + c * 2);
      if (!track || track > tracks) continue;
      const auto [from, count] = events[size_t(le16(b + map + size_t(track - 1) * 2))];
      int last = 0;
      for (size_t e = 0; e < count; ++e) {
        const uint8_t* q = b + from + e * 3;
        const int row = q[0], what = q[1], v = q[2], by = int8_t(q[2]);
        if (row >= rows) break;
        ModuleCell& cell = cells[size_t(row * m->channels + c)];
        const auto set = [&](char letter, int value) { cell.effect = uint8_t(letter - 64), cell.value = uint8_t(value); };
        const auto slide = [&](char letter) { set(letter, by < 0 ? std::min(-by, 15) : std::min(by, 15) << 4); };
        if (what < 0x7F) {
          cell.note = uint8_t(std::clamp(what - 11, 1, 119));
          if (!cell.instrument) cell.instrument = uint8_t(last);
          if (v <= 64) cell.volume = uint8_t(v);
        } else if (what == 0x7F) {
          if (row + by >= 0 && row + by < rows) cell = cells[size_t((row + by) * m->channels + c)];
        } else {
          switch (what & 127) {
            case 0x00: cell.instrument = uint8_t(last = v + 1); break;
            case 0x01: set('A', v); break;
            case 0x02: slide('D'); break;
            case 0x03: cell.volume = uint8_t(std::min(v, 64)); break;
            case 0x04: set(by < 0 ? 'F' : 'E', std::min(std::abs(by), 0xDF)); break;
            case 0x06: set('G', v); break;
            case 0x07: set('I', v); break;
            case 0x08: set('J', v); break;
            case 0x09: set('H', v); break;
            case 0x0A: slide('L'); break;
            case 0x0B: slide('K'); break;
            case 0x0C: set('C', v / 10 << 4 | v % 10); break;
            case 0x0D: set('B', v); break;
            case 0x0F: set('Q', v & 15); break;
            case 0x10: set('O', v); break;
            case 0x11: set('D', by < 0 ? 0xF0 | std::min(-by, 15) : std::min(by, 15) << 4 | 15); break;
            case 0x12: set(by < 0 ? 'F' : 'E', 0xF0 | std::min(std::abs(by), 15)); break;
            case 0x13: set('S', 0xD0 | (v & 15)); break;
            case 0x14: set('S', 0xC0 | (v & 15)); break;
            case 0x15: set('T', v); break;
            case 0x16: set(by < 0 ? 'F' : 'E', 0xE0 | std::min(std::abs(by), 15)); break;
            case 0x17: set('X', std::clamp(by + 64, 0, 128)); break;
          }
        }
      }
    }
    if (rows < 64) cells[size_t((rows - 1) * m->channels + channels)].effect = 3;
    m->patterns.push_back(std::move(cells));
    m->order.push_back(i);
  }
  return true;
}

size_t amfSize(const uint8_t* b, size_t size) { size_t whole = 0; return amfRead(b, size, whole, nullptr) ? whole : 0; }
std::shared_ptr<Module> amfModule(const uint8_t* b, size_t size) {
  auto m = std::make_shared<Module>();
  size_t whole = 0;
  return amfRead(b, size, whole, m.get()) ? m : nullptr;
}

// Scream Tracker 2: 31 samples' heads, 128 places, patterns of four channels, then the samples.
size_t stmSize(const uint8_t* b, size_t size) {
  if (size < 1168 + 1024 || b[28] != 0x1A || b[29] != 2 || b[30] != 2 || (std::memcmp(b + 20, "!Scream!", 8) != 0 && std::memcmp(b + 20, "BMOD2STM", 8) != 0)) return 0;
  const size_t patterns = b[33];
  if (!patterns || 1168 + patterns * 1024 > size) return 0;
  size_t most = 1168 + patterns * 1024;
  for (int i = 0; i < 31; ++i) {
    const uint8_t* h = b + 48 + i * 32;
    const size_t from = size_t(le16(h + 14)) * 16, length = size_t(le16(h + 16));
    if (from && length && h[22]) most = std::max(most, std::min(size, from + length));
  }
  return most;
}

std::shared_ptr<Module> stmModule(const uint8_t* b, size_t size) {
  if (!stmSize(b, size)) return nullptr;
  auto m = std::make_shared<Module>();
  m->kind = "STM", m->screamer = true, m->channels = 4, m->pan = {0.25f, 0.75f, 0.75f, 0.25f};
  for (int i = 0; i < 20 && b[i] >= 32 && b[i] < 127; ++i) m->title += char(b[i]);
  m->speed = b[32] >> 4 ? b[32] >> 4 : 6;
  m->global = b[34] && b[34] <= 64 ? b[34] : 64;
  m->samples.emplace_back();
  for (int i = 0; i < 31; ++i) {
    const uint8_t* h = b + 48 + i * 32;
    ModuleSample q;
    const size_t from = size_t(le16(h + 14)) * 16, length = size_t(le16(h + 16));
    if (from && from < size && length > 1) {
      q.data.resize(std::min(length, size - from));
      for (size_t k = 0; k < q.data.size(); ++k) q.data[k] = float(int8_t(b[from + k])) / 128.0f;
      const int start = le16(h + 18), end = le16(h + 20);
      if (end != 0xFFFF && start + 2 < end && size_t(start) < q.data.size()) q.loopStart = start, q.loopEnd = std::min<int64_t>(end, int64_t(q.data.size()));
    }
    q.volume = std::min<int>(h[22], 64), q.middle = le16(h + 24) ? le16(h + 24) : 8363;
    m->samples.push_back(std::move(q));
  }
  const int patterns = b[33];
  for (int i = 0; i < 128 && b[1040 + i] < 99; ++i) m->order.push_back(b[1040 + i]);
  for (int i = 0; i < patterns; ++i) {
    std::vector<ModuleCell> cells(64 * 4);
    const uint8_t* p = b + 1168 + i * 1024;
    for (ModuleCell& c : cells) {
      const int note = p[0], volume = (p[1] & 7) | (p[2] & 0xF0) >> 1;
      c.note = note == 254 ? 254 : note < 0x60 && (note & 15) < 12 ? uint8_t((note >> 4) * 12 + (note & 15) + 25) : 0;
      c.instrument = p[1] >> 3;
      if (volume <= 64 && (note < 251 || p[1] || p[2] & 0xF0)) c.volume = uint8_t(volume);
      c.effect = p[2] & 15, c.value = p[3];
      if (c.effect == 1) c.value = uint8_t(p[3] >> 4);
      if (c.effect > 10 || (c.effect == 1 && !c.value)) c.effect = 0;
      p += 4;
    }
    m->patterns.push_back(std::move(cells));
  }
  return m->order.empty() ? nullptr : m;
}

namespace {

// One of these samples: where it lies, how loud it is, its round (a beginning in bytes, a length in words).
ModuleSample amigaSample(const uint8_t* data, size_t length, int volume, int fine, int64_t from, int64_t span) {
  ModuleSample q;
  q.volume = std::min(volume, 64);
  q.middle = 8363 * std::pow(2.0, ((fine & 8) ? (fine & 7) - 8 : fine & 7) / 96.0);
  q.data.resize(length);
  for (size_t k = 0; k < length; ++k) q.data[k] = float(int8_t(data[k])) / 128.0f;
  if (length >= 2) q.data[0] = q.data[1] = 0;
  if (span > 2 && from < int64_t(length)) q.loopStart = from, q.loopEnd = std::min<int64_t>(from + span, int64_t(length));
  return q;
}

struct SfxHead { int samples = 0, patterns = 0, length = 0; size_t lists = 0; };

bool sfxHead(const uint8_t* b, size_t size, SfxHead& h) {
  if (size < 660 + 1024) return false;
  h.samples = std::memcmp(b + 60, "SONG", 4) == 0 ? 15 : std::memcmp(b + 124, "SO31", 4) == 0 ? 31 : 0;
  if (!h.samples) return false;
  h.lists = size_t(h.samples) * 4 + 20 + size_t(h.samples) * 30;
  if (h.lists + 130 > size) return false;
  h.length = b[h.lists];
  if (!h.length || h.length > 128) return false;
  for (int i = 0; i < h.length; ++i) { if (b[h.lists + 2 + size_t(i)] > 127) return false; h.patterns = std::max(h.patterns, b[h.lists + 2 + size_t(i)] + 1); }
  const int delay = big16(b + h.samples * 4 + 4);
  return delay >= 2000 && delay < 60000 && h.lists + 130 + size_t(h.patterns) * 1024 < size;
}

struct OldHead { int patterns = 0, length = 0; size_t samples = 0; bool first = false; };  // first: the very first tracker's effects

bool oldHead(const uint8_t* b, size_t size, OldHead& h) {
  if (size < 600 + 1024) return false;
  h.length = b[470];
  if (!h.length || h.length > 128) return false;
  for (int i = 0; i < 20; ++i) if (b[i] && (b[i] < 32 || b[i] > 126)) return false;
  int named = 0;
  for (int i = 0; i < 15; ++i) {
    const uint8_t* s = b + 20 + i * 30;
    if (s[24] || s[25] > 64) return false;
    for (int k = 0; k < 22; ++k) if (s[k] && s[k] < 32) return false;
    const size_t length = size_t(big16(s + 22)) * 2;
    if (length > 65534 || (length && size_t(big16(s + 26)) > length)) return false;
    h.samples += length, named += length > 2;
  }
  if (!named) return false;
  for (int i = 0; i < 128; ++i) { if (b[472 + i] > 63) return false; h.patterns = std::max(h.patterns, b[472 + i] + 1); }
  const size_t whole = 600 + size_t(h.patterns) * 1024;
  if (whole > size || whole + h.samples > size + 1024 + h.samples / 4 || whole + h.samples + 4096 < size) return false;
  int notes = 0;
  bool later = false, bent = false;
  for (const uint8_t* p = b + 600; p < b + whole; p += 4) {
    const int period = (p[0] & 15) << 8 | p[1];
    if (p[0] > 15 || (period && (period < 100 || period > 1712))) return false;
    notes += period != 0;
    const int e = p[2] & 15;
    later = later || e > 2 || (e == 0 && p[3]), bent = bent || e;
  }
  h.first = bent && !later;
  return notes >= 8;
}

} // namespace

size_t sfxSize(const uint8_t* b, size_t size) {
  SfxHead h;
  if (!sfxHead(b, size, h)) return 0;
  size_t whole = h.lists + 130 + size_t(h.patterns) * 1024;
  for (int i = 0; i < h.samples; ++i) {
    const size_t n = size_t(big16(b + i * 4)) << 16 | size_t(big16(b + i * 4 + 2));
    if (n > (1u << 20)) return 0;
    whole += n;
  }
  return whole <= size + 2048 ? std::min(whole, size) : 0;
}

// SoundFX: four voices as in ProTracker, a speed set by the timer, and effects with numbers of their own.
std::shared_ptr<Module> sfxModule(const uint8_t* b, size_t size) {
  SfxHead h;
  if (!sfxSize(b, size) || !sfxHead(b, size, h)) return nullptr;
  auto m = std::make_shared<Module>();
  m->kind = "SFX", m->amiga = true, m->pan = {0.3f, 0.7f, 0.7f, 0.3f};
  m->tempo = std::clamp(int(std::lround(14565.0 * 122 / big16(b + h.samples * 4 + 4))), 32, 255);
  for (int i = 0; i < h.length; ++i) m->order.push_back(b[h.lists + 2 + size_t(i)]);
  const uint8_t* p = b + h.lists + 130;
  std::vector<int> volume(32);
  for (int i = 0; i < h.samples; ++i) volume[size_t(i + 1)] = std::min<int>(b[h.samples * 4 + 20 + i * 30 + 25], 64);
  for (int i = 0; i < h.patterns; ++i) {
    std::vector<ModuleCell> cells(256);
    int last[4] = {};
    for (size_t k = 0; k < cells.size(); ++k, p += 4) {
      ModuleCell& c = cells[k];
      const int said = big16(p), v = p[3];
      if (said >= 0xFF00) { if (said == 0xFFFE) c.note = 254; continue; }
      c.instrument = uint8_t(p[2] >> 4 | (h.samples > 15 ? p[0] & 0x10 : 0));
      c.note = uint8_t(noteOf(said & 0xFFF));
      if (c.instrument) last[k & 3] = c.instrument;
      switch (p[2] & 15) {
        case 1: c.effect = 0, c.value = uint8_t(v); break;
        case 2: c.effect = v >> 4 ? 2 : 1, c.value = uint8_t(v >> 4 ? v >> 4 : v & 15); break;
        case 5: c.effect = 12, c.value = uint8_t(std::min(64, volume[size_t(last[k & 3])] + v)); break;
        case 6: c.effect = 12, c.value = uint8_t(std::max(0, volume[size_t(last[k & 3])] - v)); break;
      }
    }
    m->patterns.push_back(std::move(cells));
  }
  m->samples.emplace_back();
  for (int i = 0; i < h.samples; ++i) {
    const uint8_t* s = b + h.samples * 4 + 20 + i * 30;
    const size_t whole = size_t(big16(b + i * 4)) << 16 | size_t(big16(b + i * 4 + 2)), left = p < b + size ? size_t(b + size - p) : 0;
    m->samples.push_back(amigaSample(p, std::min({size_t(big16(s + 22)) * 2, whole, left}), s[25], s[24] & 15, big16(s + 26), int64_t(big16(s + 28)) * 2));
    p += std::min(whole, left);
  }
  return m;
}

size_t oldModSize(const uint8_t* b, size_t size) {
  OldHead h;
  return oldHead(b, size, h) ? size : 0;
}

std::shared_ptr<Module> oldModule(const uint8_t* b, size_t size) {
  OldHead h;
  if (!oldHead(b, size, h)) return nullptr;
  auto m = std::make_shared<Module>();
  m->kind = "MOD", m->amiga = true, m->pan = {0.3f, 0.7f, 0.7f, 0.3f};
  for (int i = 0; i < 20 && b[i] >= 32; ++i) m->title += char(b[i]);
  // (The first tracker kept its speed where later ones have a place to go back to; 120 was the usual one.)
  if (h.first && b[471] > 20 && b[471] < 220 && b[471] != 120) m->tempo = std::clamp(int(std::lround(709379.0 / ((240 - b[471]) * 122) * 2.5)), 32, 255);
  for (int i = 0; i < h.length; ++i) m->order.push_back(b[472 + i]);
  const uint8_t* p = b + 600;
  for (int i = 0; i < h.patterns; ++i) {
    std::vector<ModuleCell> cells(256);
    for (ModuleCell& c : cells) {
      c.instrument = p[2] >> 4, c.note = uint8_t(noteOf((p[0] & 15) << 8 | p[1])), c.effect = p[2] & 15, c.value = p[3];
      if (h.first && c.effect == 1) c.effect = 0;
      else if (h.first && c.effect == 2) c.effect = p[3] >> 4 ? 2 : 1, c.value = uint8_t(p[3] >> 4 ? p[3] >> 4 : p[3] & 15);
      p += 4;
    }
    m->patterns.push_back(std::move(cells));
  }
  m->samples.emplace_back();
  for (int i = 0; i < 15; ++i) {
    const uint8_t* s = b + 20 + i * 30;
    const size_t whole = size_t(big16(s + 22)) * 2, left = p < b + size ? size_t(b + size - p) : 0;
    m->samples.push_back(amigaSample(p, std::min(whole, left), s[25], 0, big16(s + 26), int64_t(big16(s + 28)) * 2));
    p += std::min(whole, left);
  }
  return m;
}

size_t moduleSize(const uint8_t* b, size_t size) {
  if (const size_t n = modSize(b, size)) return n;
  if (const size_t n = s3mSize(b, size)) return n;
  if (const size_t n = amfSize(b, size)) return n;
  if (const size_t n = stmSize(b, size)) return n;
  if (const size_t n = sfxSize(b, size)) return n;
  if (const size_t n = medSize(b, size)) return n;
  if (const size_t n = psmSize(b, size)) return n;
  return oldModSize(b, size);
}

std::shared_ptr<Module> moduleOf(const uint8_t* b, size_t size) { return medSize(b, size) ? medModule(b, size) : sfxSize(b, size) ? sfxModule(b, size) : modSize(b, size) ? modModule(b, size) : s3mSize(b, size) ? s3mModule(b, size) : amfSize(b, size) ? amfModule(b, size) : stmSize(b, size) ? stmModule(b, size) : psmSize(b, size) ? psmModule(b, size) : oldModule(b, size); }

// The player ----------------------------------------------------------------------------------------------------------

struct ModulePlayer::State {
  struct Channel {
    const ModuleSample* sample = nullptr;
    double at = 0, step = 0;
    double period = 0, target = 0, shown = 0;  // in ProTracker's units times 4
    int volume = 0, heard = 0;
    float pan = 0.5f, left = 0, right = 0;
    int instrument = 0;
    ModuleCell cell;
    int slide = 0, glide = 0, porta = 0, vibratoSpeed = 0, vibratoDepth = 0, vibratoAt = 0, tremoloSpeed = 0, tremoloDepth = 0, tremoloAt = 0;
    int offset = 0, arpeggio = 0, retrigger = 0, memory = 0, vibratoShape = 0, tremoloShape = 0, tremor = 0, tremorAt = 0;
    int loopRow = 0, loopCount = 0, note = 0;
    // OctaMED: how long the note still stays, how fast it fades, and where a synthesized sound is in its lists.
    int hold = -1, fade = 0, decayNow = 0;
    const ModuleSynth* synth = nullptr;
    int vAt = 0, vCount = 0, vSpeed = 1, vWait = 0, vChange = 0, vNow = 64, wAt = 0, wCount = 0, wSpeed = 1, wWait = 0, wChange = 0, bend = 0;
    int shakeDepth = 0, shakeSpeed = 0, shakeAt = 0, shakeWave = -1, chordFrom = -1, chordAt = 0, bow = -1, bowAt = 0;
    bool bowOnce = false;
  };

  std::shared_ptr<const Module> m;
  std::vector<Channel> ch;
  int order = 0, row = 0, tick = 0, speed = 6, global = 64, delay = 0;
  double tempo = 125;
  int nextOrder = -1, nextRow = -1, loopTo = -1;
  double left = 0;  // samples until the next tick
  double gain = 0.5;
  bool ended = false, stopping = false;

  explicit State(std::shared_ptr<const Module> module) : m(std::move(module)) { start(); }

  void start() {
    ch.assign(size_t(m->channels), {});
    for (size_t i = 0; i < ch.size(); ++i) ch[i].pan = i < m->pan.size() ? m->pan[i] : 0.5f;
    order = m->first, row = tick = 0, speed = m->speed, tempo = m->tempo, global = m->global, delay = 0;
    nextOrder = nextRow = loopTo = -1;
    left = 0, ended = stopping = false;
    int used = 0;
    if (m->screamer) {
      std::vector<bool> has(size_t(m->channels));
      for (const auto& p : m->patterns) for (size_t i = 0; i < p.size(); ++i) if (p[i].note && p[i].note != 254) has[i % size_t(m->channels)] = true;
      used = int(std::count(has.begin(), has.end(), true));
    } else {
      used = m->channels;
    }
    gain = 0.62 * m->level / std::sqrt(std::max(4, used) / 4.0);
    settle();
  }

  // An order that stands for no pattern is passed over; at the end it begins again.
  void settle() {
    for (size_t tries = 0; tries <= m->order.size() + 1; ++tries) {
      if (order >= int(m->order.size()) || (m->screamer && m->order[size_t(order)] == 255)) {
        const int to = m->first == 0 && size_t(m->restart) < m->order.size() ? m->restart : 0;
        if (order == to || (order == 0 && !to)) { ended = true; return; }
        order = to;
        continue;
      }
      const int p = m->order[size_t(order)];
      if ((m->screamer && p == 254) || p >= int(m->patterns.size())) { ++order; continue; }
      return;
    }
    ended = true;
  }

  double periodOf(int note, const ModuleSample& s) const {
    // (note 1 = C of octave 0; the sample's rate is that of the C of octave 4 in Scream Tracker, of period 428 in MOD.)
    const int n = note - 1;
    if (m->screamer) return 16.0 * 1712 * std::pow(2.0, -n / 12.0) * 8363.0 / s.middle;
    return 4.0 * kPeriods[n % 12] / double(1 << (n / 12)) * 8363.0 / s.middle;
  }

  double hertz(double period) const { return period <= 0 ? 0 : (m->screamer ? 14317056.0 : 3546894.6 * 4) / period; }

  void strike(Channel& c, int note, bool keep = false) {
    if (!c.sample) return;
    c.note = note;
    c.target = periodOf(note, *c.sample);
    if (keep && c.period > 0) return;
    c.period = c.target, c.at = 0;
    if (c.vibratoShape < 4) c.vibratoAt = 0;
    if (c.tremoloShape < 4) c.tremoloAt = 0;
  }

  static double wave(int shape, int at) {
    at &= 63;
    switch (shape & 3) {
      case 0: return std::sin(at * 3.14159265358979 / 32);
      case 1: return 1 - at / 32.0;
      default: return at < 32 ? 1 : -1;
    }
  }

  void slideVolume(Channel& c, int v) {
    if (v >> 4) c.volume = std::min(64, c.volume + (v >> 4));
    else c.volume = std::max(0, c.volume - (v & 15));
  }

  void rowStarts() {
    const auto& pattern = m->patterns[size_t(m->order[size_t(order)])];
    for (size_t i = 0; i < ch.size(); ++i) {
      Channel& c = ch[i];
      c.cell = pattern[size_t(row) * ch.size() + i];
      const ModuleCell& q = c.cell;
      if (m->med) { medStart(c); continue; }
      const bool gliding = m->screamer ? q.effect == 7 || q.effect == 12 : q.effect == 3 || q.effect == 5;
      const bool late = !m->screamer ? q.effect == 14 && q.value >> 4 == 13 && (q.value & 15) : q.effect == 19 && q.value >> 4 == 13 && (q.value & 15);
      if (late) continue;
      begin(c, gliding);
    }
    if (m->med) return;
    if (m->screamer) for (size_t i = 0; i < ch.size(); ++i) screamStart(ch[i]);
    else for (size_t i = 0; i < ch.size(); ++i) proStart(ch[i]);
  }

  void begin(Channel& c, bool gliding) {
    const ModuleCell& q = c.cell;
    if (q.instrument && q.instrument < m->samples.size()) {
      c.instrument = q.instrument;
      c.sample = &m->samples[q.instrument];
      c.volume = c.sample->volume;
    }
    if (q.note == 254) c.volume = 0, c.sample = nullptr;
    else if (q.note && c.instrument) {
      c.sample = &m->samples[size_t(c.instrument)];
      strike(c, q.note, gliding);
    }
    if (q.volume != 255) c.volume = std::min<int>(q.volume, 64);
    c.shown = c.period, c.heard = c.volume;
  }

  void jump(int o, int r) {
    if (o >= 0) nextOrder = o;
    if (r >= 0) nextRow = r;
  }

  void proStart(Channel& c) {
    const int v = c.cell.value, x = v >> 4, y = v & 15;
    switch (c.cell.effect) {
      case 3: if (v) c.porta = v; break;
      case 4: if (x) c.vibratoSpeed = x; if (y) c.vibratoDepth = y; break;
      case 7: if (x) c.tremoloSpeed = x; if (y) c.tremoloDepth = y; break;
      case 8: if (m->channels > 4) c.pan = float(v) / 255.0f; break;
      case 9:
        if (v) c.offset = v;
        if (c.cell.note && c.sample) c.at = std::min<double>(c.offset * 256.0, double(c.sample->data.size()));
        break;
      case 11: jump(v, nextRow < 0 ? 0 : -1); break;
      case 12: c.volume = std::min(64, v); break;
      case 13: jump(nextOrder < 0 ? order + 1 : -1, std::min(63, x * 10 + y)); break;
      case 14:
        switch (x) {
          case 1: c.period = std::max(113.0 * 4, c.period - y * 4); break;
          case 2: c.period = std::min(856.0 * 4 * 2, c.period + y * 4); break;
          case 4: c.vibratoShape = y; break;
          case 6: rowLoop(c, y); break;
          case 7: c.tremoloShape = y; break;
          case 10: c.volume = std::min(64, c.volume + y); break;
          case 11: c.volume = std::max(0, c.volume - y); break;
          case 14: if (!delay) delay = y; break;
        }
        break;
      case 15: if (v >= 32) tempo = v; else if (v) speed = v; break;
    }
    c.shown = c.period, c.heard = c.volume;
  }

  void rowLoop(Channel& c, int count) {
    if (!count) { c.loopRow = row; return; }
    if (c.loopCount == 0) c.loopCount = count;
    else if (--c.loopCount == 0) return;
    loopTo = c.loopRow;
  }

  void proTick(Channel& c) {
    const int v = c.cell.value, x = v >> 4, y = v & 15;
    c.shown = c.period, c.heard = c.volume;
    const auto glide = [&] {
      if (c.period < c.target) c.period = std::min(c.target, c.period + c.porta * 4);
      else if (c.period > c.target) c.period = std::max(c.target, c.period - c.porta * 4);
      c.shown = c.period;
    };
    const auto shake = [&] {
      c.vibratoAt += c.vibratoSpeed;
      c.shown = c.period + wave(c.vibratoShape, c.vibratoAt) * c.vibratoDepth * 255 / 128 * 4;
    };
    switch (c.cell.effect) {
      case 0: if (v && c.period > 0) c.shown = c.period * std::pow(2.0, -(tick % 3 == 1 ? x : tick % 3 == 2 ? y : 0) / 12.0); break;
      case 1: c.period = std::max(113.0 * 4 / 2, c.period - v * 4), c.shown = c.period; break;
      case 2: c.period = std::min(1712.0 * 4, c.period + v * 4), c.shown = c.period; break;
      case 3: glide(); break;
      case 4: shake(); break;
      case 5: glide(), slideVolume(c, v), c.heard = c.volume; break;
      case 6: shake(), slideVolume(c, v), c.heard = c.volume; break;
      case 7: c.tremoloAt += c.tremoloSpeed, c.heard = std::clamp(c.volume + int(wave(c.tremoloShape, c.tremoloAt) * c.tremoloDepth * 4), 0, 64); break;
      case 10: slideVolume(c, v), c.heard = c.volume; break;
      case 14:
        if (x == 9 && y && tick % y == 0) c.at = 0;
        else if (x == 12 && tick == y) c.volume = c.heard = 0;
        else if (x == 13 && tick == y) begin(c, false);
        break;
    }
  }

  // Scream Tracker: effects are letters (1 = A), and most with no value go on with the last one.
  void screamStart(Channel& c) {
    int v = c.cell.value;
    const int e = c.cell.effect;
    if (v) c.memory = v;
    else if (e == 4 || e == 5 || e == 6 || e == 9 || e == 10 || e == 11 || e == 12 || e == 17 || e == 18 || e == 19) v = c.memory;
    const int x = v >> 4, y = v & 15;
    switch (e) {
      case 1: if (c.cell.value) speed = c.cell.value; break;
      case 2: jump(c.cell.value, nextRow < 0 ? 0 : -1); break;
      case 3: jump(nextOrder < 0 ? order + 1 : -1, std::min(63, (c.cell.value >> 4) * 10 + (c.cell.value & 15))); break;
      case 4: case 11: case 12:
        c.slide = v;
        if (y == 15 && x) c.volume = std::min(64, c.volume + x);
        else if (x == 15 && y) c.volume = std::max(0, c.volume - y);
        else if (m->fastSlides) slideVolume(c, v);
        if (e == 12 && c.porta == 0) c.porta = c.memory;
        break;
      case 5: c.glide = v; if (x == 15) c.period += y * 4; else if (x == 14) c.period += y; break;
      case 6: c.glide = v; if (x == 15) c.period -= y * 4; else if (x == 14) c.period -= y; break;
      case 7: if (c.cell.value) c.porta = c.cell.value; break;
      case 8: case 21: if (c.cell.value >> 4) c.vibratoSpeed = c.cell.value >> 4; if (c.cell.value & 15) c.vibratoDepth = c.cell.value & 15; break;
      case 9: c.tremor = v; break;
      case 10: c.arpeggio = v; break;
      case 15:
        if (c.cell.value) c.offset = c.cell.value;
        if (c.cell.note && c.cell.note != 254 && c.sample) c.at = std::min<double>(c.offset * 256.0, double(c.sample->data.size()));
        break;
      case 17: c.retrigger = v; break;
      case 18: if (c.cell.value >> 4) c.tremoloSpeed = c.cell.value >> 4; if (c.cell.value & 15) c.tremoloDepth = c.cell.value & 15; break;
      case 19:
        if (x == 3) c.vibratoShape = y;
        else if (x == 4) c.tremoloShape = y;
        else if (x == 8) c.pan = float(y) / 15.0f;
        else if (x == 11) rowLoop(c, y);
        else if (x == 14 && !delay) delay = y;
        break;
      case 20: if (c.cell.value >= 32) tempo = c.cell.value; break;
      case 22: global = std::min<int>(c.cell.value, 64); break;
      case 24: if (c.cell.value <= 128) c.pan = float(c.cell.value) / 128.0f; break;
    }
    c.period = std::max(c.period, 0.0);
    c.shown = c.period, c.heard = c.volume;
  }

  void screamTick(Channel& c) {
    const int e = c.cell.effect;
    c.shown = c.period, c.heard = c.volume;
    const auto glide = [&] {
      if (c.period < c.target) c.period = std::min(c.target, c.period + c.porta * 4);
      else if (c.period > c.target) c.period = std::max(c.target, c.period - c.porta * 4);
      c.shown = c.period;
    };
    const auto shake = [&](double part) {
      c.vibratoAt += c.vibratoSpeed;
      c.shown = c.period + wave(c.vibratoShape, c.vibratoAt) * c.vibratoDepth * 2 * part;
    };
    const auto volume = [&] {
      const int x = c.slide >> 4, y = c.slide & 15;
      if (!(x == 15 && y) && !(y == 15 && x)) c.volume = std::clamp(c.volume + (y ? -y : x), 0, 64);
      c.heard = c.volume;
    };
    switch (e) {
      case 4: volume(); break;
      case 5: if (c.glide < 0xE0) c.period += c.glide * 4; c.shown = c.period; break;
      case 6: if (c.glide < 0xE0) c.period = std::max(1.0, c.period - c.glide * 4); c.shown = c.period; break;
      case 7: glide(); break;
      case 8: shake(4); break;
      case 9: {
        const int on = (c.tremor >> 4) + 1, off = (c.tremor & 15) + 1;
        c.tremorAt = (c.tremorAt + 1) % (on + off);
        if (c.tremorAt >= on) c.heard = 0;
        break;
      }
      case 10: if (c.period > 0) c.shown = c.period * std::pow(2.0, -(tick % 3 == 1 ? c.arpeggio >> 4 : tick % 3 == 2 ? c.arpeggio & 15 : 0) / 12.0); break;
      case 11: shake(4), volume(); break;
      case 12: glide(), volume(); break;
      case 17:
        if (const int every = c.retrigger & 15; every && tick % every == 0) {
          c.at = 0;
          static const int add[16] = {0, -1, -2, -4, -8, -16, 0, 0, 0, 1, 2, 4, 8, 16, 0, 0};
          const int x = c.retrigger >> 4;
          c.volume = std::clamp(x == 6 ? c.volume * 2 / 3 : x == 7 ? c.volume / 2 : x == 14 ? c.volume * 3 / 2 : x == 15 ? c.volume * 2 : c.volume + add[x], 0, 64);
          c.heard = c.volume;
        }
        break;
      case 18: c.tremoloAt += c.tremoloSpeed, c.heard = std::clamp(c.volume + int(wave(c.tremoloShape, c.tremoloAt) * c.tremoloDepth * 4), 0, 64); break;
      case 19:
        if (c.cell.value >> 4 == 12 && tick == (c.cell.value & 15)) c.volume = c.heard = 0;
        else if (c.cell.value >> 4 == 13 && tick == (c.cell.value & 15)) begin(c, false);
        break;
      case 21: shake(1); break;
    }
  }

  // OctaMED: a row's beginning.
  void medBegin(Channel& c, bool gliding) {
    const ModuleSample* before = c.sample;
    begin(c, gliding);
    const ModuleSample* own = c.instrument && size_t(c.instrument) < m->samples.size() ? &m->samples[size_t(c.instrument)] : nullptr;
    if (!own || !c.sample) { if (!c.sample) c.synth = nullptr; return; }
    if (c.cell.note && !gliding) {
      c.hold = own->hold ? own->hold : -1, c.fade = 0;
      c.synth = own->synth.get();
      if (c.synth) {
        c.vAt = c.vCount = c.vWait = c.vChange = c.wAt = c.wCount = c.wWait = c.wChange = c.bend = 0, c.vNow = 64;
        c.vSpeed = c.synth->volumeSpeed, c.wSpeed = c.synth->waveSpeed;
        c.shakeDepth = c.shakeSpeed = c.shakeAt = 0, c.shakeWave = c.chordFrom = c.bow = -1;
        c.sample = &c.synth->waves[0];
      }
    } else if (c.cell.instrument) {
      if (c.hold >= 0) c.hold = own->hold;
      if (c.synth && before) c.sample = before;
    }
  }

  void medStart(Channel& c) {
    ModuleCell& q = c.cell;
    int e = q.effect, v = q.value;
    // Its later commands are ProTracker's under other numbers.
    switch (e) {
      case 0x11: e = 14, v = 0x10 | (v & 15); break;
      case 0x12: e = 14, v = 0x20 | (v & 15); break;
      case 0x14: e = 4; break;
      case 0x16: e = 14, v = 0x60 | (v & 15); break;
      case 0x18: e = 14, v = 0xC0 | (v & 15); break;
      case 0x19: e = 19; break;
      case 0x1A: e = 14, v = 0xA0 | (v & 15); break;
      case 0x1B: e = 14, v = 0xB0 | (v & 15); break;
      case 0x1D: e = 15, v = 0; break;
      case 0x1E: e = 14, v = 0xE0 | (v & 15); break;
      case 0x1F: e = 14, v = v >> 4 ? 0xD0 | v >> 4 : 0x90 | (v & 15); break;
      case 15: if (v == 0xF1) e = 14, v = 0x93; else if (v == 0xF2) e = 14, v = 0xD3; else if (v == 0xF3) e = 14, v = 0x92; break;
    }
    q.effect = uint8_t(e), q.value = uint8_t(v);
    const int x = v >> 4, y = v & 15;
    if (e == 14 && x == 13 && y) { c.shown = c.period, c.heard = c.volume; return; }
    medBegin(c, e == 3 || e == 5);
    switch (e) {
      case 1: case 2: case 13: case 10: if (m->everyTick) medSlide(c); break;
      case 3: if (v) c.porta = v; break;
      case 4: if (x) c.vibratoSpeed = x; if (y) c.vibratoDepth = y; break;
      case 8: c.fade = 0, c.hold = y ? y : -1; if (c.instrument) c.decayNow = x; break;
      case 9: if (v & 31) speed = v & 31; break;
      case 11: jump(v, nextRow < 0 ? 0 : -1); break;
      case 12: if (v <= 64) c.volume = v; break;
      case 19: if (q.note && c.sample && !c.synth) c.at = std::min<double>(v * 256.0, double(c.sample->data.size())); break;
      case 14:
        switch (x) {
          case 1: c.period = std::max(113.0 * 4, c.period - y * 4); break;
          case 2: c.period = std::min(856.0 * 4 * 2, c.period + y * 4); break;
          case 6: rowLoop(c, y); break;
          case 10: c.volume = std::min(64, c.volume + y); break;
          case 11: c.volume = std::max(0, c.volume - y); break;
          case 14: if (!delay) delay = y; break;
        }
        break;
      case 15:
        if (v == 0) jump(nextOrder < 0 ? order + 1 : -1, 0);
        else if (v <= 0xF0) { if (m->ticksOf) tempo = std::max(8.0, m->ticksOf(v)); }
        else if (v == 0xFE) stopping = true;
        else if (v == 0xFF) c.volume = 0, c.sample = nullptr, c.synth = nullptr;
        break;
    }
    if (q.note && !(e == 8)) c.decayNow = c.instrument && size_t(c.instrument) < m->samples.size() ? m->samples[size_t(c.instrument)].decay : 0;
    c.shown = c.period, c.heard = c.volume;
  }

  void medSlide(Channel& c) {
    const int v = c.cell.value;
    if (c.cell.effect == 1) c.period = std::max(113.0 * 4, c.period - v * 4);
    else if (c.cell.effect == 2) c.period = std::min(1712.0 * 8, c.period + v * 4);
    else slideVolume(c, v);
  }

  void medTick(Channel& c) {
    const int v = c.cell.value, x = v >> 4, y = v & 15;
    c.shown = c.period, c.heard = c.volume;
    const auto glide = [&] {
      if (c.period < c.target) c.period = std::min(c.target, c.period + c.porta * 4);
      else if (c.period > c.target) c.period = std::max(c.target, c.period - c.porta * 4);
      c.shown = c.period;
    };
    const auto shake = [&] {
      c.vibratoAt += c.vibratoSpeed;
      c.shown = c.period + wave(0, c.vibratoAt) * c.vibratoDepth * 255 / 128 * 4 * 2;
    };
    switch (c.cell.effect) {
      case 0: if (v && c.period > 0) c.shown = c.period * std::pow(2.0, -(tick % 3 == 1 ? x : tick % 3 == 2 ? y : 0) / 12.0); break;
      case 1: case 2: case 10: case 13: medSlide(c), c.shown = c.period, c.heard = c.volume; break;
      case 3: glide(); break;
      case 4: shake(); break;
      case 5: glide(), slideVolume(c, v), c.heard = c.volume; break;
      case 6: shake(), slideVolume(c, v), c.heard = c.volume; break;
      case 14:
        if (x == 9 && y && tick % y == 0) c.at = 0;
        else if (x == 12 && tick == y) c.volume = c.heard = 0;
        else if (x == 13 && tick == y) medBegin(c, false), c.shown = c.period, c.heard = c.volume;
        break;
    }
  }

  // At every step: a note that has stayed long enough fades, and a synthesized sound goes on in its lists.
  void medAfter(Channel& c) {
    if (c.hold > 0 && --c.hold == 0) {
      c.hold = -1;
      if (c.synth) { if (c.decayNow) c.vAt = c.decayNow, c.vWait = c.vCount = c.vChange = 0; else c.vNow = 0, c.vAt = 1000; }
      else c.fade = c.decayNow ? c.decayNow : 64;
    }
    if (c.fade) c.volume = std::max(0, c.volume - c.fade), c.heard = std::min(c.heard, c.volume);
    if (!c.synth) return;
    const ModuleSynth& y = *c.synth;
    const auto at = [](const std::vector<uint8_t>& list, int i) { return i >= 0 && size_t(i) < list.size() ? int(list[size_t(i)]) : 0xFF; };
    if (--c.vCount <= 0) {
      c.vCount = c.vSpeed;
      c.vNow = std::clamp(c.vNow + c.vChange, 0, 64);
      if (c.bow >= 0 && size_t(c.bow) < y.waves.size() && !y.waves[size_t(c.bow)].data.empty()) {
        const auto& d = y.waves[size_t(c.bow)].data;
        c.vNow = std::clamp(int((d[size_t(c.bowAt) % d.size()] * 128 + 128) / 4), 0, 64);
        if (++c.bowAt >= std::min<int>(128, int(d.size()))) { c.bowAt = 0; if (c.bowOnce) c.bow = -1; }
      }
      if (!(c.vWait > 0 && --c.vWait > 0)) for (int tries = 0; tries < 140; ++tries) {
        const int q = at(y.volume, c.vAt);
        if (q < 0x80) { c.vNow = std::min(q, 64), ++c.vAt; break; }
        const int n = at(y.volume, c.vAt + 1);
        if (q == 0xF0) c.vSpeed = std::max(1, n), c.vCount = c.vSpeed, c.vAt += 2;
        else if (q == 0xF1) { c.vWait = n, c.vAt += 2; break; }
        else if (q == 0xF2) c.vChange = -n, c.vAt += 2;
        else if (q == 0xF3) c.vChange = n, c.vAt += 2;
        else if (q == 0xF4 || q == 0xF5) c.bow = n, c.bowAt = 0, c.bowOnce = q == 0xF4, c.vAt += 2;
        else if (q == 0xF6) c.bow = -1, ++c.vAt;
        else if (q == 0xFA) c.wAt = n, c.wWait = 0, c.vAt += 2;
        else if (q == 0xFE) c.vAt = n;
        else break;
      }
    }
    if (--c.wCount <= 0) {
      c.wCount = c.wSpeed;
      if (!(c.wWait > 0 && --c.wWait > 0)) for (int tries = 0; tries < 140; ++tries) {
        const int q = at(y.wave, c.wAt);
        if (q < 0x80) {
          if (size_t(q) < y.waves.size()) {
            c.sample = &y.waves[size_t(q)];
            if (c.sample->loopEnd > 0) c.at = std::fmod(c.at, double(c.sample->loopEnd));
          }
          ++c.wAt;
          break;
        }
        const int n = at(y.wave, c.wAt + 1);
        if (q == 0xF0) c.wSpeed = std::max(1, n), c.wCount = c.wSpeed, c.wAt += 2;
        else if (q == 0xF1) { c.wWait = n, c.wAt += 2; break; }
        else if (q == 0xF2) c.wChange = n, c.wAt += 2;
        else if (q == 0xF3) c.wChange = -n, c.wAt += 2;
        else if (q == 0xF4) c.shakeDepth = n, c.wAt += 2;
        else if (q == 0xF5) c.shakeSpeed = n, c.wAt += 2;
        else if (q == 0xF6) c.bend = 0, ++c.wAt;
        else if (q == 0xF7) c.shakeWave = n, c.wAt += 2;
        else if (q == 0xFA) c.vAt = n, c.vWait = 0, c.wAt += 2;
        else if (q == 0xFC) { c.chordFrom = c.chordAt = ++c.wAt; while (at(y.wave, c.wAt) < 0x80) ++c.wAt; }
        else if (q == 0xFD) ++c.wAt;
        else if (q == 0xFE) c.wAt = n;
        else break;
      }
    }
    // Its own chord, vibrato and slide.
    if (c.chordFrom >= 0) {
      int n = at(y.wave, c.chordAt);
      if (n >= 0x80) c.chordAt = c.chordFrom, n = at(y.wave, c.chordAt);
      if (n < 0x80) c.shown *= std::pow(2.0, -n / 12.0), ++c.chordAt;
    }
    c.bend += c.wChange;
    if (c.shakeDepth) {
      const size_t place = size_t(c.shakeAt >> 4 & 31);
      double s = wave(0, int(place) * 2);
      if (c.shakeWave >= 0 && size_t(c.shakeWave) < y.waves.size() && !y.waves[size_t(c.shakeWave)].data.empty()) { const auto& d = y.waves[size_t(c.shakeWave)].data; s = d[place % d.size()]; }
      c.shown += s * 127 * c.shakeDepth / 256 * 4;
      c.shakeAt += c.shakeSpeed;
    }
    c.shown = std::max(100.0 * 4, c.shown + c.bend * 4);
    c.heard = c.heard * c.vNow / 64;
  }

  int rows() const {
    const auto& p = m->patterns[size_t(m->order[size_t(order)])];
    return m->med ? int(p.size() / ch.size()) : 64;
  }

  void step() {
    if (ended) return;
    if (tick == 0) rowStarts();
    else for (Channel& c : ch) m->med ? medTick(c) : m->screamer ? screamTick(c) : proTick(c);
    if (m->med) for (Channel& c : ch) medAfter(c);
    if (stopping) { ended = true; return; }
    for (Channel& c : ch) {
      c.step = hertz(c.shown) / kRate;
      const float loud = float(c.heard) / 64.0f * float(global) / 64.0f * float(gain);
      c.left = loud * std::sqrt(1 - c.pan), c.right = loud * std::sqrt(c.pan);
      if (const size_t k = size_t(&c - ch.data()); k < m->loud.size()) c.left *= m->loud[k], c.right *= m->loud[k];
    }
    left += 2.5 * kRate / tempo;
    if (++tick < speed * (1 + delay)) return;
    tick = 0, delay = 0;
    if (nextOrder >= 0 || nextRow >= 0) {
      order = nextOrder >= 0 ? nextOrder : order + 1, row = std::max(0, nextRow);
      for (Channel& c : ch) c.loopRow = 0;
      nextOrder = nextRow = loopTo = -1;
      settle();
    } else if (loopTo >= 0) {
      row = loopTo, loopTo = -1;
    } else if (++row >= rows()) {
      row = 0, ++order;
      for (Channel& c : ch) c.loopRow = 0;
      settle();
    }
  }

  void mix(int16_t* out, int frames) {
    std::vector<float> sum(out ? size_t(frames) * 2 : 0);
    for (Channel& c : ch) {
      if (!c.sample || c.sample->data.empty() || c.step <= 0) continue;
      const auto& d = c.sample->data;
      const bool round = c.sample->loopEnd > c.sample->loopStart;
      const double end = round ? double(c.sample->loopEnd) : double(d.size()), span = round ? end - double(c.sample->loopStart) : 0;
      if (!out || (c.left <= 0 && c.right <= 0)) {
        c.at += c.step * frames;
        if (round && c.at >= end) c.at = double(c.sample->loopStart) + std::fmod(c.at - end, span);
        else if (!round && c.at >= end) c.at = end;
        continue;
      }
      for (int i = 0; i < frames; ++i) {
        if (c.at >= end) {
          if (!round) { c.at = end; break; }
          c.at = double(c.sample->loopStart) + std::fmod(c.at - end, span);
        }
        const size_t k = size_t(c.at);
        const float a = d[k];
        const float b = double(k + 1) < end ? d[k + 1] : round ? d[size_t(c.sample->loopStart)] : 0.0f;
        const float s = a + (b - a) * float(c.at - double(k));
        sum[size_t(i) * 2] += s * c.left, sum[size_t(i) * 2 + 1] += s * c.right;
        c.at += c.step;
      }
    }
    if (out) for (size_t i = 0; i < sum.size(); ++i) out[i] = int16_t(std::clamp(sum[i] * 32767.0f, -32768.0f, 32767.0f));
  }

  void run(int16_t* out, int64_t frames) {
    while (frames > 0) {
      while (left < 1) {
        if (ended) { left = 1e9; for (Channel& c : ch) c.sample = nullptr; break; }
        step();
      }
      const int n = int(std::min<int64_t>({frames, int64_t(left), 4096}));
      mix(out, n);
      if (out) out += n * 2;
      left -= n, frames -= n;
    }
  }
};

ModulePlayer::ModulePlayer(std::shared_ptr<const Module> module) : s_(std::make_unique<State>(std::move(module))) {}
ModulePlayer::~ModulePlayer() = default;
void ModulePlayer::restart() { s_->start(); }
void ModulePlayer::render(int16_t* stereo, int frames) { s_->run(stereo, frames); }
void ModulePlayer::skip(int64_t frames) { s_->run(nullptr, frames); }

// How long it is and where it goes back to: played once without sound, until a place comes a second time.
static bool sounds(const Module& m, int order) {
  const int p = order >= 0 && size_t(order) < m.order.size() ? m.order[size_t(order)] : -1;
  if (p < 0 || size_t(p) >= m.patterns.size()) return false;
  return std::any_of(m.patterns[size_t(p)].begin(), m.patterns[size_t(p)].end(), [](const ModuleCell& c) { return c.note && c.note != 254; });
}

void ModulePlayer::measure(const std::shared_ptr<Module>& m) { std::set<int> visited; walk(m, visited); }

std::vector<int> ModulePlayer::starts(const std::shared_ptr<Module>& m) {
  std::vector<int> found;
  std::set<int> visited;
  auto own = std::make_shared<Module>(*m);
  for (int at = 0; size_t(at) < m->order.size() && found.size() < 40; ++at) {
    if (visited.count(at) || (at && !sounds(*m, at))) continue;
    own->first = at, own->notes = 0;
    walk(own, visited);
    if (at == 0 || own->seconds > 1) found.push_back(at);
  }
  return found;
}

void ModulePlayer::walk(const std::shared_ptr<Module>& m, std::set<int>& visited) {
  State s(m);
  std::map<std::pair<int, int>, double> seen;
  double at = 0;
  std::set<int> own;
  while (!s.ended && at < 20 * 60) {
    if (s.tick == 0) {
      bool looping = false;
      for (const auto& c : s.ch) looping = looping || c.loopCount;
      if (own.insert(s.order).second && sounds(*m, s.order)) for (const ModuleCell& c : m->patterns[size_t(m->order[size_t(s.order)])]) m->notes += c.note && c.note != 254;
      const auto [place, first] = seen.emplace(std::make_pair(s.order, s.row), at);
      if (!first && !looping) { m->loop = place->second; break; }
    }
    at += 2.5 / (m->med ? s.tempo : std::max(32.0, s.tempo));
    s.step();
  }
  m->seconds = at;
  visited.insert(own.begin(), own.end());
}

} // namespace gamemusic
