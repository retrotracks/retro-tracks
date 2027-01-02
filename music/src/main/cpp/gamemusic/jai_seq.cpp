// Retro Tracks: GameCube songs kept as notes, in Nintendo's first JAudio (see jai_seq.h). Retro Tracks's own code.
#include "jai_seq.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <unordered_map>

namespace gamemusic {

namespace {

uint16_t be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
float bef(const uint8_t* p) {
  const uint32_t v = be32(p);
  float f;
  std::memcpy(&f, &v, 4);
  return std::isfinite(f) ? f : 0.0f;
}

bool readAll(Source& source, std::vector<uint8_t>& out, int64_t most) {
  const int64_t size = source.size();
  if (size <= 0 || size > most) return false;
  out.resize(size_t(size));
  return source.read(0, out.data(), out.size());
}

// One point of an envelope: go to `value` over `time` steps (mode 0x0D-0x0F: loop, hold, stop).
struct JEnvPoint {
  int mode = 0, time = 0;
  double value = 0;
};

struct JWave {
  int type = 0, key = 60, group = -1, system = -1;
  double rate = 32000;
  uint32_t at = 0, size = 0;
  bool loops = false;
  int64_t loopStart = 0, loopEnd = 0, frames = 0;
  std::shared_ptr<std::vector<int16_t>> pcm;
  bool tried = false;
};

struct JWsys {
  int id = 0, listed = 0;
  std::vector<std::string> files;
  std::vector<int64_t> needs;  // how long each wave file must be to hold its waves
  std::vector<std::vector<JWave>> groups;
  std::unordered_map<int, std::pair<int, int>> sounds;  // sound id -> group, wave
};

struct JVelRegion {
  int high = 127, wsys = 0, wave = 0;
  double volume = 1, pitch = 1;
};

struct JKeyRegion {
  int high = 127;
  double volume = 1, pitch = 1;
  std::vector<JVelRegion> velocities;
};

struct JInstrument {
  bool drums = false;
  double volume = 1, pitch = 1, pace = 1;  // pace: how fast its envelopes run
  std::vector<JKeyRegion> keys;  // drums: one per key, by key
  std::vector<JEnvPoint> attack, release;
};

struct JBank {
  int id = 0, listed = 0, wsys = 0;
  std::vector<std::shared_ptr<JInstrument>> instruments;
};

struct JSong {
  std::string name, file;  // file: a song of its own (".bms"), by its path from the set-up's folder
  uint32_t at = 0, size = 0;
  bool sounds = false;
};

} // namespace

class JaiArchive {
public:
  JaiBeside beside;
  std::vector<JBank> banks;
  std::vector<JWsys> systems;
  std::vector<JSong> songs;
  std::string seqFile;
  bool later = false;  // the later library's commands (its set-up is a ".baa")
  std::shared_ptr<Source> seqs;
  std::mutex lock;

  bool open(Source& setup) {
    std::vector<uint8_t> d;
    return readAll(setup, d, 64 << 20) && parse(d);
  }

  bool parse(const std::vector<uint8_t>& d) {
    if (d.size() < 16) return false;
    if (std::memcmp(d.data(), "AA_<", 4) == 0) return parseBaa(d);
    size_t at = 0;
    int wsysListed = 0, bankListed = 0;
    while (at + 4 <= d.size()) {
      const uint32_t type = be32(&d[at]);
      at += 4;
      if (type == 0) break;
      if (type == 2 || type == 3) {
        while (at + 4 <= d.size()) {
          const uint32_t off = be32(&d[at]);
          if (off == 0) { at += 4; break; }
          if (at + 12 > d.size()) return false;
          const uint32_t size = be32(&d[at + 4]), id = be32(&d[at + 8]);
          at += 12;
          if (uint64_t(off) + size > d.size()) continue;
          if (type == 2) bank(d, off, size, id, bankListed++);
          else wsys(d, off, size, wsysListed++);
        }
      } else if (type == 1 || (type >= 4 && type <= 7)) {
        if (at + 12 > d.size()) return false;
        const uint32_t off = be32(&d[at]), size = be32(&d[at + 4]);
        at += 12;
        if (type == 4 && uint64_t(off) + size <= d.size()) barc(d, off, size);
      } else {
        break;  // (a kind this reader does not know: what came before is kept)
      }
    }
    // (No song list: the songs are files of their own beside it, as in The Wind Waker.)
    return !banks.empty() && !systems.empty();
  }

  // The later layout ("AA_<" ... ">_AA"): tagged pieces, the songs kept as files of their own beside it.
  bool parseBaa(const std::vector<uint8_t>& d) {
    later = true;
    size_t at = 4;
    int wsysListed = 0, bankListed = 0;
    auto sized = [&](uint32_t off) -> uint32_t {
      if (uint64_t(off) + 8 > d.size()) return 0;
      const uint32_t size = be32(&d[off + 4]);
      return uint64_t(off) + size <= d.size() ? size : uint32_t(d.size() - off);
    };
    while (at + 4 <= d.size()) {
      const uint8_t* tag = &d[at];
      if (std::memcmp(tag, ">_AA", 4) == 0) break;
      if (at + 16 > d.size()) return false;
      if (std::memcmp(tag, "ws  ", 4) == 0) {
        const uint32_t off = be32(&d[at + 8]);
        if (const uint32_t size = sized(off)) wsys(d, off, size, wsysListed);
        ++wsysListed;
        at += 16;
      } else if (std::memcmp(tag, "bnk ", 4) == 0) {
        const uint32_t which = be32(&d[at + 4]), off = be32(&d[at + 8]);
        if (const uint32_t size = sized(off)) bank(d, off, size, which, bankListed);
        ++bankListed;
        at += 12;
      } else if (std::memcmp(tag, "bms ", 4) == 0) {
        at += 16;
      } else if (std::memcmp(tag, "bst ", 4) == 0 || std::memcmp(tag, "bstn", 4) == 0 || std::memcmp(tag, "bsc ", 4) == 0 ||
                 std::memcmp(tag, "bfca", 4) == 0 || std::memcmp(tag, "bsft", 4) == 0 || std::memcmp(tag, "bmap", 4) == 0) {
        at += 12;
      } else {
        break;  // (a piece this reader does not know: what came before is kept)
      }
    }
    return !banks.empty() && !systems.empty();
  }

  std::shared_ptr<JInstrument> instrument(int bankNumber, int program, int& wsysOut) {
    const JBank* b = nullptr;
    for (const JBank& x : banks) if (x.id == bankNumber) { b = &x; break; }
    if (!b) for (const JBank& x : banks) if (x.listed == bankNumber) { b = &x; break; }
    if (!b || program < 0 || size_t(program) >= b->instruments.size()) return nullptr;
    wsysOut = b->wsys;
    return b->instruments[size_t(program)];
  }

  // The wave a velocity region names, decoded on first use. (`listed`: the wave system the bank names by its place
  // in the list, which settles it when two share a number, as in Twilight Princess.)
  JWave* wave(int wsysId, int listed, int sound) {
    auto in = [&](JWsys& w) -> JWave* {
      const auto it = w.sounds.find(sound);
      if (it == w.sounds.end()) return nullptr;
      auto& group = w.groups[size_t(it->second.first)];
      return size_t(it->second.second) < group.size() ? &group[size_t(it->second.second)] : nullptr;
    };
    JWsys* own = nullptr;
    int sharing = 0;
    for (JWsys& w : systems) {
      if (w.listed == listed) own = &w;
      if (w.id == wsysId) ++sharing;
    }
    JWave* v = nullptr;
    if (sharing > 1 && own && own->id == wsysId) v = in(*own);
    for (JWsys& w : systems) if (!v && w.id == wsysId) v = in(w);
    if (!v && own) v = in(*own);
    for (JWsys& w : systems) if (!v && w.listed == wsysId) v = in(w);
    if (!v) return nullptr;
    std::lock_guard<std::mutex> hold(lock);
    if (!v->tried) {
      v->tried = true;
      decode(*v);
    }
    return v->pcm ? v : nullptr;
  }

  bool notes(int index, std::vector<uint8_t>& out) {
    if (index < 0 || size_t(index) >= songs.size()) return false;
    std::lock_guard<std::mutex> hold(lock);
    const JSong& s = songs[size_t(index)];
    if (!s.file.empty()) {
      const auto file = beside ? beside(s.file) : nullptr;
      if (!file || file->size() < 4 || file->size() > (8 << 20)) return false;
      out.resize(size_t(file->size()));
      return file->read(0, out.data(), out.size());
    }
    if (!seqs && beside) seqs = beside("Seqs/" + seqFile);
    if (!seqs) return false;
    if (s.size == 0 || int64_t(s.at) + s.size > seqs->size()) return false;
    out.resize(s.size);
    return seqs->read(s.at, out.data(), out.size());
  }

private:
  std::map<std::string, std::shared_ptr<Source>> awFiles;

  static double pace(double v) { return v > 0.01 && v < 100 ? v : 1; }

  static std::vector<JEnvPoint> envelope(const std::vector<uint8_t>& d, size_t base, size_t size, uint32_t off, bool zero = false) {
    std::vector<JEnvPoint> out;
    if ((off == 0 && !zero) || off >= size) return out;
    for (size_t at = base + off; at + 6 <= base + size && out.size() < 32; at += 6) {
      JEnvPoint p;
      p.mode = be16(&d[at]), p.time = be16(&d[at + 2]), p.value = int16_t(be16(&d[at + 4])) / 32767.0;
      out.push_back(p);
      if (p.mode >= 0x0D) break;
    }
    return out;
  }

  static void velocities(const std::vector<uint8_t>& d, size_t base, size_t size, size_t countAt, size_t listAt, JKeyRegion& k) {
    if (countAt + 4 > base + size) return;
    const uint32_t count = std::min<uint32_t>(be32(&d[countAt]), 128);
    for (uint32_t i = 0; i < count && listAt + i * 4 + 4 <= base + size; ++i) {
      const size_t vo = be32(&d[listAt + i * 4]);
      if (vo == 0 || vo + 16 > size) continue;
      const uint8_t* v = &d[base + vo];
      JVelRegion r;
      r.high = v[0], r.wsys = be16(v + 4), r.wave = be16(v + 6), r.volume = bef(v + 8), r.pitch = bef(v + 12);
      if (r.volume <= 0 || r.volume > 8) r.volume = 1;
      if (r.pitch <= 0 || r.pitch > 16) r.pitch = 1;
      k.velocities.push_back(r);
    }
  }

  // The later banks: tagged pieces (envelopes, oscillators, instruments, drum maps) and a list by program number.
  void bank2(const std::vector<uint8_t>& d, uint32_t base, uint32_t size, uint32_t listId, int listed) {
    size_t envt = 0, envtSize = 0, osct = 0, list = 0;
    for (size_t at = base + 0x20; at + 8 <= base + size;) {
      const uint32_t n = be32(&d[at + 4]);
      if (at + 8 + n > base + size) break;
      if (std::memcmp(&d[at], "ENVT", 4) == 0) envt = at + 8, envtSize = n;
      else if (std::memcmp(&d[at], "OSCT", 4) == 0) osct = at + 8;
      else if (std::memcmp(&d[at], "LIST", 4) == 0) list = at + 8;
      at = (at + 8 + n + 3) & ~size_t(3);
    }
    if (!list) return;
    const size_t end = size_t(base) + size;
    auto u32 = [&](size_t at) { return at + 4 <= end ? be32(&d[at]) : 0u; };
    // (A velocity region: the highest velocity, the wave system and wave, its loudness and tuning.)
    auto vels = [&](size_t at, JKeyRegion& k) -> size_t {
      const uint32_t count = std::min<uint32_t>(u32(at), 128);
      at += 4;
      for (uint32_t i = 0; i < count && at + 16 <= end; ++i, at += 16) {
        JVelRegion r;
        r.high = d[at], r.wsys = be16(&d[at + 4]), r.wave = be16(&d[at + 6]), r.volume = bef(&d[at + 8]), r.pitch = bef(&d[at + 12]);
        if (r.volume <= 0 || r.volume > 8) r.volume = 1;
        if (r.pitch <= 0 || r.pitch > 16) r.pitch = 1;
        k.velocities.push_back(r);
      }
      return at;
    };
    JBank b;
    b.id = int(be32(&d[base + 8])), b.listed = listed, b.wsys = int(listId);
    const uint32_t programs = std::min<uint32_t>(u32(list), 1024);
    b.instruments.resize(programs);
    for (uint32_t i = 0; i < programs; ++i) {
      const size_t off = u32(list + 4 + size_t(i) * 4);
      if (off == 0 || off + 16 > size) continue;
      size_t p = base + off;
      auto inst = std::make_shared<JInstrument>();
      if (std::memcmp(&d[p], "Inst", 4) == 0) {
        const uint32_t oscs = std::min<uint32_t>(u32(p + 4), 8);
        if (oscs > 0 && osct && envt) {
          for (uint32_t k = 0; k < oscs && inst->attack.empty() && inst->release.empty(); ++k) {
            const uint32_t which = u32(p + 8 + size_t(k) * 4);
            const size_t o = osct + 4 + size_t(which) * 0x1C;
            if (which >= u32(osct) || o + 0x1C > end || d[o + 4] != 0) continue;
            inst->pace = pace(bef(&d[o + 8]));
            inst->attack = envelope(d, envt, envtSize, u32(o + 0x0C), true);
            inst->release = envelope(d, envt, envtSize, u32(o + 0x10), true);
          }
        }
        p += 8 + size_t(oscs) * 4;
        const uint32_t effects = std::min<uint32_t>(u32(p), 16);
        p += 4 + size_t(effects) * 4;
        const uint32_t keys = std::min<uint32_t>(u32(p), 128);
        p += 4;
        for (uint32_t k = 0; k < keys && p + 8 <= end; ++k) {
          JKeyRegion region;
          region.high = d[p];
          p = vels(p + 4, region);
          inst->keys.push_back(std::move(region));
        }
        if (p + 8 <= end) inst->volume = bef(&d[p]), inst->pitch = bef(&d[p + 4]);
      } else if (std::memcmp(&d[p], "Perc", 4) == 0) {
        inst->drums = true;
        inst->keys.resize(128);
        const uint32_t keys = std::min<uint32_t>(u32(p + 4), 128);
        for (uint32_t k = 0; k < keys; ++k) {
          const size_t pm = u32(p + 8 + size_t(k) * 4);
          if (pm == 0 || pm + 0x18 > size || std::memcmp(&d[base + pm], "Pmap", 4) != 0) continue;
          const size_t q = base + pm;
          JKeyRegion& region = inst->keys[k];
          region.volume = bef(&d[q + 4]), region.pitch = bef(&d[q + 8]);
          if (region.volume <= 0 || region.volume > 8) region.volume = 1;
          if (region.pitch <= 0 || region.pitch > 16) region.pitch = 1;
          const uint32_t effects = std::min<uint32_t>(u32(q + 0x10), 16);
          vels(q + 0x14 + size_t(effects) * 4, region);
        }
      } else {
        continue;
      }
      if (inst->volume <= 0 || inst->volume > 8) inst->volume = 1;
      if (inst->pitch <= 0 || inst->pitch > 16) inst->pitch = 1;
      b.instruments[i] = std::move(inst);
    }
    banks.push_back(std::move(b));
  }

  void bank(const std::vector<uint8_t>& d, uint32_t base, uint32_t size, uint32_t listId, int listed) {
    if (size >= 0x28 && std::memcmp(&d[base], "IBNK", 4) == 0 && std::memcmp(&d[base + 0x20], "BANK", 4) != 0) return bank2(d, base, size, listId, listed);
    if (size < 0x24 + 245 * 4 || std::memcmp(&d[base], "IBNK", 4) != 0) return;
    JBank b;
    b.id = int(be32(&d[base + 8])), b.listed = listed, b.wsys = int(listId);
    b.instruments.resize(245);
    const size_t list = base + 0x24;
    for (size_t i = 0; i < 245; ++i) {
      const size_t off = be32(&d[list + i * 4]);
      if (off == 0 || off + 0x30 > size) continue;
      const uint8_t* p = &d[base + off];
      auto inst = std::make_shared<JInstrument>();
      if (std::memcmp(p, "INST", 4) == 0) {
        inst->pitch = bef(p + 8), inst->volume = bef(p + 12);
        for (size_t k = 0; k < 2 && inst->attack.empty() && inst->release.empty(); ++k) {
          const size_t osc = be32(p + 0x10 + k * 4);
          if (!osc || osc + 0x18 > size || d[base + osc] != 0) continue;
          inst->pace = pace(bef(&d[base + osc + 4]));
          inst->attack = envelope(d, base, size, be32(&d[base + osc + 8]));
          inst->release = envelope(d, base, size, be32(&d[base + osc + 12]));
        }
        const uint32_t count = std::min<uint32_t>(be32(p + 0x28), 128);
        for (uint32_t k = 0; k < count && off + 0x2C + k * 4 + 4 <= size; ++k) {
          const size_t ko = be32(p + 0x2C + k * 4);
          if (ko == 0 || ko + 8 > size) continue;
          JKeyRegion region;
          region.high = d[base + ko];
          velocities(d, base, size, base + ko + 4, base + ko + 8, region);
          inst->keys.push_back(std::move(region));
        }
      } else if (std::memcmp(p, "PER2", 4) == 0 || std::memcmp(p, "PERC", 4) == 0) {
        const bool two = p[3] == '2';
        const size_t first = two ? 0x88 : 4, count = two ? 100 : 127;
        inst->drums = true;
        inst->keys.resize(128);
        for (size_t k = 0; k < count && off + first + k * 4 + 4 <= size; ++k) {
          const size_t ko = be32(p + first + k * 4);
          if (ko == 0 || ko + 0x18 > size) continue;
          JKeyRegion& region = inst->keys[k];
          region.pitch = bef(&d[base + ko]), region.volume = bef(&d[base + ko + 4]);
          velocities(d, base, size, base + ko + 0x10, base + ko + 0x14, region);
        }
      } else {
        continue;
      }
      if (inst->volume <= 0 || inst->volume > 8) inst->volume = 1;
      if (inst->pitch <= 0 || inst->pitch > 16) inst->pitch = 1;
      b.instruments[i] = std::move(inst);
    }
    banks.push_back(std::move(b));
  }

  void wsys(const std::vector<uint8_t>& d, uint32_t base, uint32_t size, int listed) {
    if (size < 0x18 || std::memcmp(&d[base], "WSYS", 4) != 0) return;
    JWsys w;
    w.id = int(be32(&d[base + 8])), w.listed = listed;
    const size_t winf = be32(&d[base + 0x10]), wbct = be32(&d[base + 0x14]);
    if (winf + 8 > size || wbct + 0x10 > size) return;
    const uint32_t groups = std::min<uint32_t>(be32(&d[base + winf + 4]), 4096);
    size_t all = 0;  // (a damaged file could name the same waves thousands of times)
    for (uint32_t g = 0; g < groups && winf + 8 + g * 4 + 4 <= size; ++g) {
      const size_t go = be32(&d[base + winf + 8 + g * 4]);
      std::vector<JWave> waves;
      std::string file;
      if (go && go + 0x74 <= size) {
        const char* name = reinterpret_cast<const char*>(&d[base + go]);
        file.assign(name, strnlen(name, 0x70));
        const uint32_t count = std::min<uint32_t>(be32(&d[base + go + 0x70]), 65536);
        for (uint32_t i = 0; i < count && go + 0x74 + size_t(i) * 4 + 4 <= size && ++all < 300000; ++i) {
          const size_t wo = be32(&d[base + go + 0x74 + i * 4]);
          JWave v;
          if (wo && wo + 0x2C <= size) {
            const uint8_t* p = &d[base + wo];
            v.type = p[1], v.key = p[2], v.rate = bef(p + 4), v.at = be32(p + 8), v.size = be32(p + 12);
            v.loops = be32(p + 16) == 0xFFFFFFFFu, v.loopStart = be32(p + 20), v.loopEnd = be32(p + 24), v.frames = be32(p + 28);
            v.group = int(g), v.system = int(systems.size());
            if (v.rate < 1000 || v.rate > 96000) v.rate = 32000;
          }
          waves.push_back(v);
        }
      }
      int64_t need = 0;
      for (const JWave& v : waves) need = std::max<int64_t>(need, int64_t(v.at) + v.size);
      w.files.push_back(file);
      w.needs.push_back(need);
      w.groups.push_back(std::move(waves));
    }
    // Which sound id each wave answers to: the k-th record that names group j is wave k of group j.
    const uint32_t scenes = std::min<uint32_t>(be32(&d[base + wbct + 8]), 4096);
    std::vector<int> taken(w.groups.size(), 0);
    for (uint32_t s = 0; s < scenes && wbct + 0x0C + s * 4 + 4 <= size; ++s) {
      const size_t so = be32(&d[base + wbct + 0x0C + s * 4]);
      if (!so || so + 0x10 > size) continue;
      const size_t cdf = be32(&d[base + so + 0x0C]);
      if (!cdf || cdf + 8 > size) continue;
      const uint32_t records = std::min<uint32_t>(be32(&d[base + cdf + 4]), 65536);
      for (uint32_t r = 0; r < records && cdf + 8 + r * 4 + 4 <= size; ++r) {
        const size_t ro = be32(&d[base + cdf + 8 + r * 4]);
        if (!ro || ro + 4 > size) continue;
        const int group = be16(&d[base + ro]), sound = be16(&d[base + ro + 2]);
        if (size_t(group) >= w.groups.size()) continue;
        w.sounds.emplace(sound, std::make_pair(group, taken[size_t(group)]++));
      }
    }
    systems.push_back(std::move(w));
  }

  void barc(const std::vector<uint8_t>& d, uint32_t base, uint32_t size) {
    if (size < 0x20 || std::memcmp(&d[base], "BARC", 4) != 0) return;
    const uint32_t count = std::min<uint32_t>(be32(&d[base + 0x0C]), 4096);
    const char* name = reinterpret_cast<const char*>(&d[base + 0x10]);
    seqFile.assign(name, strnlen(name, 16));
    for (uint32_t i = 0; i < count && 0x20 + (i + 1) * 32 <= size; ++i) {
      const uint8_t* e = &d[base + 0x20 + i * 32];
      JSong s;
      s.name.assign(reinterpret_cast<const char*>(e), strnlen(reinterpret_cast<const char*>(e), 14));
      s.at = be32(e + 24), s.size = be32(e + 28);
      // (The game's sound effects, run as a song of their own: "se.scom", "SE_seq".)
      std::string low;
      for (char c : s.name) low += char(c >= 'A' && c <= 'Z' ? c + 32 : c);
      s.sounds = low == "se" || low.rfind("se.", 0) == 0 || low.rfind("se_", 0) == 0 || low.rfind("jaise", 0) == 0;
      songs.push_back(std::move(s));
    }
  }

  // (A disc may keep an old copy beside the real one, as Four Swords does in "Banks/": the copy long enough for
  // every wave is the one.)
  std::shared_ptr<Source> awFile(const std::string& name, int64_t need) {
    const std::string key = name + "#" + std::to_string(need);
    if (const auto it = awFiles.find(key); it != awFiles.end()) return it->second;
    std::shared_ptr<Source> f, shorter;
    if (beside) {
      for (const char* folder : {"Waves/", "Banks/", ""}) {
        auto c = beside(folder + name);
        if (!c) continue;
        if (c->size() >= need) { f = c; break; }
        if (!shorter) shorter = c;
      }
    }
    return awFiles[key] = f ? f : shorter;
  }

  void decode(JWave& v) {
    if (v.group < 0 || v.system < 0 || size_t(v.system) >= systems.size()) return;
    const JWsys& owner = systems[size_t(v.system)];
    if (size_t(v.group) >= owner.files.size()) return;
    const auto file = awFile(owner.files[size_t(v.group)], owner.needs[size_t(v.group)]);
    // (The console's sound memory holds 16 MB.)
    if (!file || v.size == 0 || v.size > (16u << 20) || int64_t(v.at) + v.size > file->size()) return;
    std::vector<uint8_t> raw(v.size);
    if (!file->read(v.at, raw.data(), raw.size())) return;
    auto pcm = std::make_shared<std::vector<int16_t>>();
    static const int16_t coef[16][2] = {{0, 0}, {0x800, 0}, {0, 0x800}, {0x400, 0x400}, {0x1000, -0x800}, {0xE00, -0x600},
                                        {0xC00, -0x400}, {0x1200, -0xA00}, {0x1068, -0x8C8}, {0x12C0, -0x8FC}, {0x1400, -0xC00},
                                        {0x800, -0x800}, {0x400, -0x400}, {-0x400, 0x400}, {-0x400, 0}, {-0x800, 0}};
    if (v.type == 0 || v.type == 1) {
      const size_t frame = v.type == 0 ? 9 : 5;
      int h0 = 0, h1 = 0;
      pcm->reserve(raw.size() / frame * 16);
      for (size_t f = 0; f + frame <= raw.size(); f += frame) {
        const int scale = 1 << (raw[f] >> 4), index = raw[f] & 15;
        for (int i = 0; i < 16; ++i) {
          int n;
          if (frame == 9) {
            const int b = raw[f + 1 + i / 2];
            n = (i & 1) ? (b & 15) : (b >> 4);
            if (n >= 8) n -= 16;
            n <<= 11;
          } else {
            const int b = raw[f + 1 + i / 4];
            n = (b >> (6 - (i & 3) * 2)) & 3;
            if (n >= 2) n -= 4;
            n <<= 13;
          }
          int s = (scale * n + h0 * coef[index][0] + h1 * coef[index][1]) >> 11;
          s = std::clamp(s, -32768, 32767);
          h1 = h0, h0 = s;
          pcm->push_back(int16_t(s));
        }
      }
    } else if (v.type == 2) {
      for (size_t i = 0; i + 2 <= raw.size(); i += 2) pcm->push_back(int16_t(be16(&raw[i])));
    } else if (v.type == 3) {
      for (size_t i = 0; i + 4 <= raw.size(); i += 4) pcm->push_back(int16_t((int16_t(be16(&raw[i])) + int16_t(be16(&raw[i + 2]))) / 2));
    } else {
      return;
    }
    if (v.frames > 0 && size_t(v.frames) < pcm->size()) pcm->resize(size_t(v.frames));
    if (pcm->empty()) return;
    v.frames = int64_t(pcm->size());
    if (v.loops && (v.loopEnd <= v.loopStart || v.loopEnd > v.frames)) v.loopEnd = v.frames;
    if (v.loops && v.loopStart >= v.loopEnd) v.loops = false;
    v.pcm = std::move(pcm);
  }
};

std::shared_ptr<JaiArchive> openJaiArchive(std::shared_ptr<Source> setup, JaiBeside beside) {
  if (!setup) return nullptr;
  auto archive = std::make_shared<JaiArchive>();
  archive->beside = std::move(beside);
  if (!archive->open(*setup)) return nullptr;
  return archive;
}

std::shared_ptr<JaiArchive> findJaiArchive(std::shared_ptr<Source> program, JaiBeside beside) {
  std::vector<uint8_t> d;
  if (!program || !readAll(*program, d, 48 << 20) || d.size() < 0x1000) return nullptr;
  // The set-up has no mark of its own, but its first bank has: the set-up begins where a number shortly after it,
  // read as the bank's distance from there, says.
  size_t bank = 0;
  for (size_t i = 0; i + 4 <= d.size() && !bank; i += 4) if (std::memcmp(&d[i], "IBNK", 4) == 0) bank = i;
  if (!bank) return nullptr;
  int tried = 0;
  for (size_t q = 0; q + 4 <= bank && tried < 100; q += 4) {
    const uint32_t v = be32(&d[q]);
    if (v == 0 || v > bank || (bank - v) % 4 || q < bank - v || q >= bank - v + 8192) continue;
    const size_t start = bank - v;
    const uint32_t type = be32(&d[start]);
    if (type < 1 || type > 7) continue;
    ++tried;
    auto archive = std::make_shared<JaiArchive>();
    archive->beside = beside;
    if (archive->parse(std::vector<uint8_t>(d.begin() + std::ptrdiff_t(start), d.end()))) return archive;
  }
  return nullptr;
}

void addJaiSongFile(JaiArchive& archive, const std::string& path) {
  JSong s;
  s.file = path;
  const size_t slash = path.rfind('/') == std::string::npos ? 0 : path.rfind('/') + 1, dot = path.rfind('.');
  s.name = path.substr(slash, dot != std::string::npos && dot > slash ? dot - slash : std::string::npos);
  std::string low;
  for (char c : s.name) low += char(c >= 'A' && c <= 'Z' ? c + 32 : c);
  s.sounds = low == "se" || low.rfind("se_", 0) == 0;
  s.size = 1;
  archive.songs.push_back(std::move(s));
}

bool jaiHasSongs(const JaiArchive& archive) { return !archive.songs.empty(); }

std::vector<JaiSequence> jaiSequences(JaiArchive& archive) {
  std::vector<JaiSequence> out;
  for (size_t i = 0; i < archive.songs.size(); ++i) {
    const JSong& s = archive.songs[i];
    // (Two names for the same notes: the first is kept.)
    bool again = false;
    for (size_t j = 0; j < i && !again && s.file.empty(); ++j) again = archive.songs[j].at == s.at && archive.songs[j].size == s.size;
    if (again || (s.file.empty() && s.size < 16)) continue;
    out.push_back({int(i), s.name, s.sounds});
  }
  return out;
}

// ---- the player ----------------------------------------------------------------------------------------------------

namespace {

constexpr int kVoices = 64;
constexpr int kTracks = 64;
constexpr double kEnvStep = 0.002;  // seconds per step of an envelope, and loudness squared: Twilight Princess holds two songs both as notes and recorded, and they agree best like this

// The console's own tones, asked for by programs 240 and up: a square, a saw, a narrow square, a sine, a triangle.
// Sixty-four steps are one wave; middle C sounds an octave higher than its name (The Legend of Zelda's tune in the
// Collector's Edition is written with the NES game's notes and then set an octave lower as a whole).
constexpr double kToneRate = 2 * 16736.016;
std::shared_ptr<std::vector<int16_t>> tone(int kind) {
  static std::mutex lock;
  static std::map<int, std::shared_ptr<std::vector<int16_t>>> made;
  std::lock_guard<std::mutex> hold(lock);
  auto& w = made[kind];
  if (w) return w;
  if (kind != 0 && kind != 1 && kind != 3 && kind != 4 && kind != 7) return nullptr;
  auto x = std::make_shared<std::vector<int16_t>>(64);
  for (int i = 0; i < 64; ++i) {
    double v = 0;
    if (kind == 0) v = i < 32 ? 0.5 : -0.5;
    else if (kind == 1) v = (i - 32) / 64.0;
    else if (kind == 3) v = i < 16 ? 0.5 : -0.5;
    else if (kind == 4) v = std::sin(i / 32.0 * 3.14159265358979);
    else v = i < 16 ? i / 16.0 : i < 48 ? (32 - i) / 16.0 : (i - 64) / 16.0;
    (*x)[size_t(i)] = int16_t(std::lround(v * 32767));
  }
  return w = x;
}

struct JRamp {
  double now = 0, goal = 0;
  int left = 0;
  void set(double v, int ticks) { goal = v, left = ticks; if (ticks <= 0) now = v, left = 0; }
  void step() { if (left > 0) now += (goal - now) / left, --left; }
};

struct JVoice {
  bool on = false, releasing = false;
  std::shared_ptr<std::vector<int16_t>> pcm;
  bool loops = false;
  double position = 0, base = 0, step = 0, loopStart = 0, loopEnd = 0, end = 0;
  double gain = 0, left = 0, right = 0;
  int track = -1, slot = -1;
  const std::vector<JEnvPoint>* env = nullptr;
  const std::vector<JEnvPoint>* release = nullptr;
  size_t envAt = 0;
  double level = 0, target = 0, delta = 0, pace = 1;
  int64_t segmentLeft = 0;  // (an envelope's way to its next point goes in short straight pieces)
  int64_t wayLength = 0, wayDone = 0;
  double wayFrom = 0, wayTo = 0;
  int wayMode = 0;
  int ticks = 0;  // how many more it is held, when it brought its length along
  uint32_t age = 0;
};

struct JTrack {
  bool active = false;
  uint32_t pc = 0;
  int64_t wait = 0;
  int held = 0;  // which of its notes are down
  int waitVoice = -1;  // a note without a length: the track waits until it has died away
  uint32_t waitAge = 0;
  std::vector<uint32_t> stack;
  std::vector<std::pair<uint32_t, int>> loops;
  int bank = 0, program = 0, bendRange = 2, transpose = 0, parent = -1;
  bool idle = false;      // it only waits and goes round
  double acted = 0;       // when it last did something that can be heard
  JRamp volume{1, 1, 0}, pan{0.5, 0.5, 0}, bend{0, 0, 0};
  std::array<int, 8> slots{};
  std::array<int, 16> children{};
  std::array<int32_t, 128> regs{};
  std::array<int, 16> ports{};
  JTrack() { slots.fill(-1), children.fill(-1); }
};

} // namespace

struct JaiSeqPlayer::State {
  std::shared_ptr<JaiArchive> archive;
  int index = 0;
  bool ok = false, finished = false, measuring = false;
  std::vector<uint8_t> d;
  std::array<JTrack, kTracks> tracks;
  std::array<JVoice, kVoices> voices;
  double tempo = 120, pulse = 48, tickClock = 0, songTime = 0;  // songTime: samples, counted by ticks
  int64_t produced = 0, stopAt = -1, fadeFrom = -1, fadeSamples = 0, ticks = 0;
  uint32_t age = 0;
  struct Round { double from = -1, to = -1; };
  std::array<Round, kTracks> rounds;
  std::unordered_map<uint64_t, double> seen;
  double lastSound = 0, lastHeld = 0;  // when the last note began, and when one was last let go

  void reset() {
    tracks = {};
    voices = {};
    tempo = 120, pulse = 48, tickClock = 0, songTime = 0, produced = 0, ticks = 0, finished = false;
    rounds = {};
    seen.clear();
    lastSound = lastHeld = 0;
    tracks[0].active = true;
  }

  double samplesPerTick() const {
    const double perSecond = std::max(1.0, tempo * pulse / 60.0);
    return std::max(8.0, double(kRate) / perSecond);
  }

  int u8(uint32_t at) const { return at < d.size() ? d[at] : 0; }
  int u16(uint32_t at) const { return u8(at) << 8 | u8(at + 1); }
  uint32_t u24(uint32_t at) const { return uint32_t(u8(at)) << 16 | uint32_t(u8(at + 1)) << 8 | uint32_t(u8(at + 2)); }

  // How far from its goal an envelope still is when `left` (1 to 0) of the time is left: straight, or one of three curves.
  static double curve(int mode, double left) {
    switch (mode) {
      case 1: return left * left;
      case 2: return std::sqrt(left);
      case 3: return std::min(1.0, 1.3 * (std::exp(4.9 * (left - 1)) - std::exp(-4.9)));
      default: return left;
    }
  }

  void envelopeNext(JVoice& v) {
    for (;;) {
      if (v.wayDone < v.wayLength) {
        const int64_t n = std::min<int64_t>(32, v.wayLength - v.wayDone);
        v.wayDone += n;
        v.target = v.wayTo + (v.wayFrom - v.wayTo) * curve(v.wayMode, 1 - double(v.wayDone) / double(v.wayLength));
        v.segmentLeft = n, v.delta = (v.target - v.level) / double(n);
        return;
      }
      if (!v.env || v.envAt >= v.env->size()) break;
      const JEnvPoint& p = (*v.env)[v.envAt];
      if (p.mode >= 0x0D) {
        if (p.mode == 0x0F && v.releasing) v.on = false;
        v.delta = 0, v.segmentLeft = -1;  // hold where it is
        return;
      }
      ++v.envAt;
      const int64_t samples = int64_t(p.time * kEnvStep / v.pace * kRate);
      if (samples <= 0) { v.level = p.value; continue; }
      v.wayFrom = v.level, v.wayTo = p.value, v.wayMode = p.mode, v.wayLength = samples, v.wayDone = 0;
    }
    // (The envelope ran out.)
    v.delta = 0, v.segmentLeft = -1;
    if (v.releasing) v.on = false;
  }

  void releaseVoice(JVoice& v) {
    if (!v.on || v.releasing) return;
    v.releasing = true;
    v.slot = -1;
    v.wayLength = v.wayDone = 0;
    if (v.release && !v.release->empty()) {
      v.env = v.release, v.envAt = 0;
      envelopeNext(v);
    } else {
      v.env = nullptr, v.target = 0, v.segmentLeft = int64_t(0.05 * kRate), v.delta = -v.level / double(v.segmentLeft);
    }
  }

  int noteOn(int ti, int slot, int key, int velocity) {
    JTrack& t = tracks[size_t(ti)];
    slot &= 7;
    for (int up = ti, guard = 0; up >= 0 && guard < 16; up = tracks[size_t(up)].parent, ++guard) key += tracks[size_t(up)].transpose;
    key = std::clamp(key, 0, 127);
    t.acted = lastSound = songTime, t.idle = false, t.held |= 1 << slot;
    if (t.slots[size_t(slot)] >= 0) releaseVoice(voices[size_t(t.slots[size_t(slot)])]);
    t.slots[size_t(slot)] = -1;
    if (measuring) return -1;
    int wsys = 0;
    const auto inst = archive->instrument(t.bank, t.program, wsys);
    const auto wave0 = !inst && t.program >= 240 ? tone(t.program - 240) : nullptr;
    if (!inst && !wave0) return -1;
    const JKeyRegion* region = nullptr;
    const JVelRegion* vel = nullptr;
    JWave* wave = nullptr;
    if (!inst) {
    } else if (inst->drums) {
      if (size_t(key) < inst->keys.size() && !inst->keys[size_t(key)].velocities.empty()) region = &inst->keys[size_t(key)];
    } else {
      for (const JKeyRegion& k : inst->keys) if (key <= k.high) { region = &k; break; }
      if (!region && !inst->keys.empty()) region = &inst->keys.back();
    }
    if (inst) {
      if (!region || region->velocities.empty()) return -1;
      for (const JVelRegion& r : region->velocities) if (velocity <= r.high) { vel = &r; break; }
      if (!vel) vel = &region->velocities.back();
      wave = archive->wave(vel->wsys, wsys, vel->wave);
      if (!wave) return -1;
    }
    // A free voice, else the one that has been releasing longest, else the oldest.
    int pick = -1;
    for (int i = 0; i < kVoices && pick < 0; ++i) if (!voices[size_t(i)].on) pick = i;
    if (pick < 0) {
      uint32_t oldest = UINT32_MAX;
      for (int i = 0; i < kVoices; ++i) {
        const JVoice& v = voices[size_t(i)];
        const uint32_t a = v.releasing ? v.age : v.age + 0x40000000u;
        if (a < oldest) oldest = a, pick = i;
      }
    }
    JVoice& v = voices[size_t(pick)];
    v = JVoice{};
    v.on = true;
    v.track = ti, v.slot = slot, v.age = ++age, v.level = 1;
    const double strength = (velocity / 127.0) * (velocity / 127.0);
    if (!inst) {
      v.pcm = wave0, v.loops = true, v.loopEnd = v.end = 64, v.segmentLeft = -1;
      v.base = kToneRate / kRate * std::pow(2.0, (key - 60) / 12.0), v.gain = strength;
      t.slots[size_t(slot)] = pick;
      place(v);
      return pick;
    }
    v.pcm = wave->pcm;
    v.loops = wave->loops;
    v.loopStart = double(wave->loopStart), v.loopEnd = double(wave->loopEnd), v.end = double(wave->frames);
    const double semitones = inst->drums ? 0.0 : double(key - wave->key);
    v.base = wave->rate / kRate * std::pow(2.0, semitones / 12.0) * inst->pitch * region->pitch * vel->pitch;
    v.gain = strength * inst->volume * region->volume * vel->volume;
    v.release = &inst->release, v.pace = inst->pace;
    if (!inst->attack.empty()) {
      v.level = 0, v.env = &inst->attack;
      envelopeNext(v);
    } else {
      v.segmentLeft = -1;
    }
    t.slots[size_t(slot)] = pick;
    place(v);
    return pick;
  }

  void place(JVoice& v) {
    const JTrack& t = tracks[size_t(v.track)];
    // (A track's loudness and bend count for the tracks it opened too.)
    double semitones = t.bend.now * t.bendRange, volume = std::clamp(t.volume.now, 0.0, 2.0);
    for (int up = t.parent, guard = 0; up >= 0 && guard < 16; up = tracks[size_t(up)].parent, ++guard) {
      const JTrack& a = tracks[size_t(up)];
      semitones += a.bend.now * a.bendRange, volume *= std::clamp(a.volume.now, 0.0, 2.0);
    }
    v.step = std::min(4096.0, v.base * std::pow(2.0, semitones / 12.0));
    const double pan = std::clamp(t.pan.now, 0.0, 1.0);
    volume *= volume;
    v.left = v.gain * volume * std::cos(pan * 1.5707963), v.right = v.gain * volume * std::sin(pan * 1.5707963);
  }

  void noteOff(int ti, int slot) {
    JTrack& t = tracks[size_t(ti)];
    const int v = t.slots[size_t(slot & 7)];
    if (v >= 0) releaseVoice(voices[size_t(v)]);
    t.slots[size_t(slot & 7)] = -1;
    if (t.held >> (slot & 7) & 1) t.held &= ~(1 << (slot & 7)), lastHeld = std::max(lastHeld, songTime);
  }

  void wentBack(int ti, uint32_t to) {
    Round& r = rounds[size_t(ti)];
    JTrack& t = tracks[size_t(ti)];
    if (!measuring) {
      // (Once round without a sound or a new track: it is only there to keep the song open.)
      const auto been = seen.emplace(uint64_t(ti) << 32 | to, songTime);
      if (!been.second) {
        if (songTime > been.first->second && t.acted < been.first->second) t.idle = true;
        been.first->second = songTime;
      }
      return;
    }
    const auto it = seen.find(uint64_t(ti) << 32 | to);
    if (it != seen.end() && songTime > it->second && t.acted < it->second) t.idle = true;
    if (r.to >= 0) return;
    r.from = it == seen.end() ? 0 : it->second, r.to = songTime;
    if (r.to <= r.from) r = Round{};
  }

  void perf(JTrack& t, int type, double value, int duration) {
    if (type == 0) t.volume.set(value, duration);
    else if (type == 1) t.bend.set(value, duration);
    else if (type == 3) t.pan.set(value, duration);
  }

  // Registers: 3 is what conditions look at; 0 to 2 set it as they are written.
  void setReg(JTrack& t, int reg, int32_t value) {
    if (reg < 0 || reg >= 128) return;
    t.regs[size_t(reg)] = value;
    if (reg <= 2) t.regs[3] = value;
    if (!archive->later) {
      if (reg == 0x20) t.bank = value & 255;
      else if (reg == 0x21) t.program = value & 255;
      else if (reg == 0x07) t.bendRange = std::clamp<int>(value, 0, 24);
    } else if (reg == 0x62) {
      if (value > 0) pulse = value;
    } else if (reg == 0x63) {
      t.transpose = std::clamp<int>(value, -60, 60);
    } else if (reg == 0x64) {
      t.bendRange = std::clamp<int>(value, 0, 24);
    } else if (reg == 0x67) {
      t.bank = (value >> 8) & 255, t.program = value & 255;
    } else if (reg == 0x68) {
      t.bank = value & 255;
    } else if (reg == 0x69) {
      t.program = value & 255;
    }
  }
  int32_t reg(const JTrack& t, int r) const { return r >= 0 && r < 128 ? t.regs[size_t(r)] : 0; }

  void calc(JTrack& t, int what, int r, int32_t value) {
    const int32_t old = reg(t, r);
    switch (what) {
      case 0: setReg(t, r, value); break;
      case 1: setReg(t, r, int16_t(old + value)); break;
      case 2: setReg(t, r, int16_t(old * value)); break;
      case 3: t.regs[3] = int16_t(old - value); break;
      default: break;
    }
  }

  bool holds(const JTrack& t, int condition) const {
    const int32_t v = t.regs[3];
    switch (condition & 15) {
      case 0: return true;
      case 1: return v == 0;
      case 2: return v != 0;
      case 3: return v == 1;
      case 4: return v < 0;
      case 5: return v >= 0;
      default: return false;
    }
  }

  void closeTrack(int ti, int depth = 0) {
    JTrack& t = tracks[size_t(ti)];
    for (int s = 0; s < 8; ++s) if (t.slots[size_t(s)] >= 0 || t.held >> s & 1) noteOff(ti, s);
    t.active = false;
    for (int& c : t.children) {
      if (c > 0 && c != ti && depth < 16 && tracks[size_t(c)].parent == ti) closeTrack(c, depth + 1);
      c = -1;
    }
  }

  void openTrack(int ti, int id, uint32_t to) {
    JTrack& t = tracks[size_t(ti)];
    id &= 15;
    if (to >= d.size()) return;
    // (The same track opened again, as a song that goes round may do: it starts over in its place.)
    int slot = t.children[size_t(id)];
    if (slot > 0) closeTrack(slot);
    for (int i = 1; i < kTracks && slot < 0; ++i) if (!tracks[size_t(i)].active && !claimed(i)) slot = i;
    if (slot <= 0 || slot == ti) return;
    JTrack& c = tracks[size_t(slot)];
    c = JTrack{};
    c.active = true, c.pc = to, c.bank = t.bank, c.program = t.program, c.parent = ti, c.acted = songTime;
    t.children[size_t(id)] = slot, t.acted = songTime, t.idle = false;
  }
  bool claimed(int slot) const {
    for (const JTrack& t : tracks) if (t.active) for (int c : t.children) if (c == slot) return true;
    return false;
  }

  bool go(int ti, uint32_t to, uint32_t at) {
    if (to >= d.size()) return false;
    if (to <= at) wentBack(ti, to);
    tracks[size_t(ti)].pc = to;
    return true;
  }

  void run(int ti) {
    JTrack& t = tracks[size_t(ti)];
    const bool later = archive->later;
    for (int guard = 0; guard < 4096 && t.active && t.wait <= 0 && t.waitVoice < 0; ++guard) {
      if (t.pc >= d.size()) { t.active = false; return; }
      if (measuring) seen.emplace(uint64_t(ti) << 32 | t.pc, songTime);
      const uint32_t at = t.pc;
      const int op = u8(at);
      if (op < 0x80) {
        const int flags = u8(at + 1), velocity = u8(at + 2);
        const int key = flags & 0x80 ? reg(t, op) & 127 : op, strength = velocity & 0x80 ? reg(t, velocity & 127) & 127 : velocity;
        if (flags & 7) {
          noteOn(ti, flags, key, strength);
          t.pc += 3;
          continue;
        }
        // (A note that brings its length along: the track goes on when it is over.)
        uint32_t p = at + 4;
        int64_t length = 0;
        for (int i = 0; i < (flags >> 3 & 3); ++i) length = length << 8 | u8(p++);
        t.pc = p;
        const int held = noteOn(ti, 0, key, strength);
        t.held &= ~1;
        if (length > 0) {
          t.wait = length, lastHeld = std::max(lastHeld, songTime + double(length) * samplesPerTick());
          if (held >= 0) voices[size_t(held)].ticks = int(std::max<int64_t>(1, length * (u8(at + 3) ? std::min(u8(at + 3), 100) : 100) / 100));
          t.slots[0] = -1;
        } else if (held >= 0) {
          t.waitVoice = held, t.waitAge = voices[size_t(held)].age, t.slots[0] = -1;
        } else {
          t.wait = 1;
        }
        continue;
      }
      if (op >= 0x81 && op <= 0x87) { noteOff(ti, op & 7), t.pc += 1; continue; }
      if (op == 0x80) { t.wait = u8(at + 1), t.pc += 2; continue; }
      if (op == 0x88) { t.wait = u16(at + 1), t.pc += 3; continue; }
      if (!(later ? laterCommand(ti, t, at, op) : firstCommand(ti, t, at, op))) t.active = false;  // (a command this player does not know: the track stops rather than play noise)
    }
  }

  // Commands both libraries share: tracks, calls and jumps.
  bool flow(int ti, JTrack& t, uint32_t at, int op) {
    switch (op) {
      case 0xC1: t.pc += 5, openTrack(ti, u8(at + 1), u24(at + 2)); return true;
      case 0xC2: {
        const int c = t.children[size_t(u8(at + 1) & 15)];
        if (c > 0) closeTrack(c), t.children[size_t(u8(at + 1) & 15)] = -1;
        t.pc += 2;
        return true;
      }
      case 0xC3: case 0xC4: case 0xC7: case 0xC8: {
        const bool cond = op == 0xC4 || op == 0xC8, call = op <= 0xC4;
        const int when = cond ? u8(at + 1) : 0;
        uint32_t to = u24(at + (cond ? 2 : 1)), next = at + (cond ? 5 : 4);
        if (!archive->later && cond && (when & 0x80)) {
          // (The place stands in a list, chosen by a register.)
          const uint32_t list = u24(at + 3);
          next = at + 6, to = u24(list + uint32_t(std::clamp<int32_t>(reg(t, u8(at + 2)), 0, 255)) * 3);
        }
        if (!holds(t, when) || to >= d.size()) { t.pc = next; return true; }
        if (!call) return go(ti, to, at);
        if (t.stack.size() < 16) t.stack.push_back(next), t.pc = to;
        else t.pc = next;
        return true;
      }
      case 0xC5: case 0xC6:
        if (op == 0xC6 && !holds(t, u8(at + 1))) { t.pc += 2; return true; }
        if (t.stack.empty()) { if (op == 0xC5) return false; t.pc += 2; return true; }
        t.pc = t.stack.back(), t.stack.pop_back();
        return true;
      case 0xFF: t.active = false; return true;
      default: return false;
    }
  }

  int portOf(const JTrack& t, int number) const { return t.ports[size_t(number & 15)]; }

  bool firstCommand(int ti, JTrack& t, uint32_t at, int op) {
    if (op >= 0xC1 && op <= 0xC8) return flow(ti, t, at, op);
    switch (op) {
      case 0x94: case 0x96: case 0x97: case 0x98: case 0x9A: case 0x9B: case 0x9C: case 0x9E: case 0x9F: {
        const int type = u8(at + 1);
        uint32_t p = at + 2;
        double value = 0;
        switch (op & 0x0C) {
          case 0x04: value = u8(p) / 255.0, p += 1; break;
          case 0x08: value = int8_t(u8(p)) / 127.0, p += 1; break;
          default: value = int16_t(u16(p)) / 32767.0, p += 2; break;
        }
        int duration = 0;
        if ((op & 3) == 2) duration = u8(p), p += 1;
        else if ((op & 3) == 3) duration = u16(p), p += 2;
        perf(t, type, value, duration);
        t.pc = p;
        return true;
      }
      case 0xA0: case 0xA1: case 0xA2: case 0xA3: calc(t, op & 3, u8(at + 1), reg(t, u8(at + 2))), t.pc += 3; return true;
      case 0xA4: case 0xA5: case 0xA6: case 0xA7: calc(t, op & 3, u8(at + 1), u8(at + 2)), t.pc += 3; return true;
      case 0xAC: case 0xAD: case 0xAE: case 0xAF: calc(t, op & 3, u8(at + 1), int16_t(u16(at + 2))), t.pc += 4; return true;
      case 0xA9: case 0xAA: t.pc += 5; return true;
      case 0xCB: setReg(t, u8(at + 2), portOf(t, u8(at + 1))), t.pc += 3; return true;
      case 0xCC: t.ports[size_t(u8(at + 1) & 15)] = reg(t, u8(at + 2)), t.pc += 3; return true;
      case 0xCD: case 0xCE: t.regs[3] = 0, t.pc += 2; return true;
      case 0xCF: t.wait = std::clamp<int32_t>(reg(t, u8(at + 1)), 0, 65535), t.pc += 2; return true;
      case 0xD1:
        if (t.parent >= 0) tracks[size_t(t.parent)].ports[size_t(u8(at + 1) & 15)] = reg(t, u8(at + 2));
        t.pc += 3;
        return true;
      case 0xD2:
        if (const int c = t.children[size_t(u8(at + 1) >> 4)]; c > 0) tracks[size_t(c)].ports[size_t(u8(at + 1) & 15)] = reg(t, u8(at + 2));
        t.pc += 3;
        return true;
      case 0xD9: t.transpose = int8_t(u8(at + 1)), t.pc += 2; return true;
      case 0xE2: t.bank = u8(at + 1), t.pc += 2; return true;
      case 0xFD: pulse = std::max(1, u16(at + 1)), t.pc += 3; return true;
      case 0xFE: tempo = std::max(1, u16(at + 1)), t.pc += 3; return true;
      case 0xFF: t.active = false; return true;
      case 0xF0: t.pc += 2; return true;  // (not a wait here: Luigi's Mansion's bars come out even without it)
      case 0xFB: return text(t, at);
      case 0xB1: {
        const int x = u8(at + 1);
        t.pc += 2 + (x == 0x40 ? 2 : x == 0x80 ? 4 : 0);
        return true;
      }
      case 0xD8: t.pc += 11; return true;
      case 0xD4: t.pc += 3; return true;
      case 0xDF: case 0xE4: t.pc += op == 0xDF ? 5 : 4; return true;
      case 0xD5: case 0xD7: case 0xDD: case 0xEF: t.pc += 4; return true;
      case 0xE0: case 0xE6: case 0xE7: case 0xF9: t.pc += 3; return true;
      case 0xD6: case 0xDA: case 0xDB: case 0xDC: case 0xDE: case 0xF1: case 0xF3: case 0xF4: t.pc += 2; return true;
      case 0xE1: case 0xE3: case 0xFA: t.pc += 1; return true;
      default: return false;
    }
  }

  bool longWait(JTrack& t, uint32_t at) {
    uint32_t p = at + 1, v = 0;
    for (int i = 0; i < 4; ++i) { const int b = u8(p++); v = v << 7 | uint32_t(b & 0x7F); if (!(b & 0x80)) break; }
    t.wait = v, t.pc = p;
    return true;
  }
  // A note for the people who wrote the song, each "%" in it followed by a register.
  bool text(JTrack& t, uint32_t at) {
    uint32_t p = at + 1, values = 0;
    while (p < d.size() && d[p]) values += d[p++] == '%';
    t.pc = p + 1 + values;
    return true;
  }

  bool laterCommand(int ti, JTrack& t, uint32_t at, int op) {
    if (op >= 0xC1 && op <= 0xC8) return flow(ti, t, at, op);
    switch (op) {
      // (The next command takes some of its numbers from registers: bit 7 the first one, bit 6 the second.)
      case 0x90: case 0x91: case 0x93: {
        const int mask = u8(at + 1), next = u8(at + 2);
        if (next == 0xC1 && mask == 0x40) { t.pc += 5, openTrack(ti, u8(at + 3), uint32_t(reg(t, u8(at + 4)))); return true; }
        if (next == 0xF1 && mask == 0x80) { t.wait = std::clamp<int32_t>(reg(t, u8(at + 3)), 0, 65535), t.pc += 4; return true; }
        if (next == 0xB3 && mask == 0x20) { t.pc += 8; return true; }  // (something by chance or by the game: left as it is)
        return false;
      }
      case 0xB8: perf(t, u8(at + 1), int8_t(u8(at + 2)) / 127.0, 0), t.pc += 3; return true;
      case 0xB9: perf(t, u8(at + 1), int16_t(u16(at + 2)) / 32767.0, 0), t.pc += 4; return true;
      case 0xBA: perf(t, u8(at + 1), int8_t(u8(at + 2)) / 127.0, u16(at + 3)), t.pc += 5; return true;
      case 0xBB: perf(t, u8(at + 1), int16_t(u16(at + 2)) / 32767.0, u16(at + 4)), t.pc += 6; return true;
      case 0xC9: case 0xCA: {
        const uint32_t to = u24(u24(at + 2) + uint32_t(std::clamp<int32_t>(reg(t, u8(at + 1)), 0, 255)) * 3);
        if (to == 0 || to >= d.size()) { t.pc += 5; return true; }
        if (op == 0xC9) return go(ti, to, at);
        if (t.stack.size() < 16) t.stack.push_back(at + 5), t.pc = to;
        else t.pc += 5;
        return true;
      }
      case 0xCB: if (t.loops.size() < 8) t.loops.emplace_back(at + 3, u16(at + 1)); t.pc += 3; return true;
      case 0xCC: {
        t.pc += 1;
        if (t.loops.empty()) return true;
        auto& [start, left] = t.loops.back();
        if (left == 0) return go(ti, start, at);
        if (--left > 0) t.pc = start;
        else t.loops.pop_back();
        return true;
      }
      case 0xD0: setReg(t, u8(at + 2), portOf(t, u8(at + 1))), t.pc += 3; return true;
      case 0xD1: t.ports[size_t(u8(at + 1) & 15)] = reg(t, u8(at + 2)), t.pc += 3; return true;
      case 0xD2: case 0xD3: t.regs[3] = 0, t.pc += 2; return true;
      case 0xD4:
        if (t.parent >= 0) tracks[size_t(t.parent)].ports[size_t(u8(at + 1) & 15)] = reg(t, u8(at + 2));
        t.pc += 3;
        return true;
      case 0xD5:
        if (const int c = t.children[size_t(u8(at + 1) >> 4)]; c > 0) tracks[size_t(c)].ports[size_t(u8(at + 1) & 15)] = reg(t, u8(at + 2));
        t.pc += 3;
        return true;
      case 0xD6: setReg(t, u8(at + 2), t.parent >= 0 ? portOf(tracks[size_t(t.parent)], u8(at + 1)) : 0), t.pc += 3; return true;
      case 0xD7: {
        const int c = t.children[size_t(u8(at + 1) >> 4)];
        setReg(t, u8(at + 2), c > 0 ? portOf(tracks[size_t(c)], u8(at + 1)) : 0), t.pc += 3;
        return true;
      }
      case 0xD8: setReg(t, u8(at + 1), int16_t(u16(at + 2))), t.pc += 4; return true;
      case 0xD9: calc(t, u8(at + 1), u8(at + 2), reg(t, u8(at + 3))), t.pc += 4; return true;
      case 0xDA: calc(t, u8(at + 1), u8(at + 2), int16_t(u16(at + 3))), t.pc += 5; return true;
      case 0xDB: t.pc += 3; return true;
      case 0xDC:
        // (A place out of a list: how, the register it goes to, the list, the register that chooses.)
        setReg(t, u8(at + 2), int32_t(u24(u24(at + 3) + uint32_t(std::clamp<int32_t>(reg(t, u8(at + 6)), 0, 255)) * 3)));
        t.pc += 7;
        return true;
      case 0xE0: tempo = std::max(1, u16(at + 1)), t.pc += 3; return true;
      case 0xE1: t.bank = u8(at + 1), t.program = u8(at + 2), t.pc += 3; return true;
      case 0xE2: t.bank = u8(at + 1), t.pc += 2; return true;
      case 0xE3: t.program = u8(at + 1), t.pc += 2; return true;
      case 0xE7: case 0xEA: t.pc += 4; return true;
      case 0xE8: t.pc += 5; return true;
      case 0xE9: t.pc += 10; return true;
      case 0xEB: t.pc += 2; return true;
      case 0xF0: return longWait(t, at);
      case 0xF1: t.wait = u8(at + 1), t.pc += 2; return true;
      case 0xF9: t.pc += 3; return true;
      case 0xFA: case 0xFE: t.pc += 1; return true;
      case 0xFD: return text(t, at);
      case 0xF3: t.pc += 4; return true;  // (a table for the echo)
      case 0xF4: t.pc += 3; return true;
      case 0xB1: {
        const int x = u8(at + 1);
        t.pc += 2 + (x == 0x40 ? 2 : x == 0x80 ? 4 : 0);
        return true;
      }
      case 0xFF: t.active = false; return true;
      default: return false;
    }
  }

  void tick() {
    bool any = false;
    for (JVoice& v : voices) if (v.on && v.ticks > 0 && --v.ticks == 0) releaseVoice(v);
    for (int i = 0; i < kTracks; ++i) {
      JTrack& t = tracks[size_t(i)];
      if (!t.active) continue;
      if (t.waitVoice >= 0) {
        const JVoice& v = voices[size_t(t.waitVoice)];
        if (v.on && v.age == t.waitAge) { any = true; continue; }
        t.waitVoice = -1;
      }
      if (!t.idle) any = true;
      if (t.wait > 0 && --t.wait > 0) continue;
      run(i);
    }
    for (JTrack& t : tracks) if (t.active) t.volume.step(), t.pan.step(), t.bend.step();
    for (JVoice& v : voices) if (v.on && v.track >= 0) place(v);
    ++ticks;
    songTime += samplesPerTick();
    if (!any) finished = true;
  }

  void mix(double& left, double& right) {
    for (JVoice& v : voices) {
      if (!v.on) continue;
      const auto& pcm = *v.pcm;
      const size_t i = size_t(v.position);
      if (i >= pcm.size()) { v.on = false; continue; }
      const double frac = v.position - double(i);
      double next = i + 1 < pcm.size() ? pcm[i + 1] : 0;
      if (v.loops && double(i + 1) >= v.loopEnd) next = pcm[size_t(v.loopStart)];
      const double s = (pcm[i] + (next - pcm[i]) * frac) * v.level;
      left += s * v.left, right += s * v.right;
      v.position += v.step;
      if (v.loops) {
        if (v.position >= v.loopEnd) v.position = v.loopStart + std::fmod(v.position - v.loopStart, v.loopEnd - v.loopStart);
      } else if (v.position >= v.end) {
        v.on = false;
        continue;
      }
      if (v.segmentLeft > 0) {
        v.level += v.delta;
        if (--v.segmentLeft == 0) v.level = v.target, envelopeNext(v);
      }
      if (v.releasing && v.level <= 0.0005) v.on = false;
    }
  }
};

JaiSeqPlayer::JaiSeqPlayer(std::shared_ptr<JaiArchive> archive, int index, int loops, double fadeSeconds) : state_(std::make_unique<State>()) {
  State& s = *state_;
  s.archive = std::move(archive), s.index = index;
  s.ok = s.archive && s.archive->notes(index, s.d);
  s.reset();
  if (!s.ok || loops <= 0) return;
  int64_t length = 0, from = 0, to = 0;
  JaiSeqPlayer(s.archive, index, 0, 0).measure(length, from, to);
  if (to > from && from >= 0) s.fadeSamples = int64_t(fadeSeconds * kRate), s.fadeFrom = to + (to - from) * (loops - 1), s.stopAt = s.fadeFrom + s.fadeSamples;
  else s.stopAt = length > 0 ? length + kRate : -1;
}
JaiSeqPlayer::~JaiSeqPlayer() = default;
bool JaiSeqPlayer::ok() const { return state_->ok; }
int64_t JaiSeqPlayer::position() const { return state_->produced; }

void JaiSeqPlayer::seek(int64_t sample) {
  State& s = *state_;
  if (!s.ok) return;
  if (sample < s.produced) s.reset();
  std::vector<int16_t> scratch(4096 * 2);
  while (s.produced < sample) {
    const int want = int(std::min<int64_t>(4096, sample - s.produced));
    if (render(scratch.data(), want) <= 0) break;
  }
}

void JaiSeqPlayer::measure(int64_t& length, int64_t& loopStart, int64_t& loopEnd) {
  State& s = *state_;
  length = loopStart = loopEnd = -1;
  if (!s.ok) return;
  s.measuring = true;
  const double limit = 15.0 * 60 * kRate;
  // It goes round when every track that is still there does; the longest round is the song's.
  auto rounds = [&]() {
    bool all = false;
    for (int i = 0; i < kTracks; ++i) {
      if (!s.tracks[size_t(i)].active || s.tracks[size_t(i)].idle) continue;
      if (s.rounds[size_t(i)].to < 0) return false;
      all = true;
    }
    return all;
  };
  while (!s.finished && s.songTime < limit) {
    s.tick();
    if ((s.ticks & 15) == 0 && rounds()) break;
  }
  s.measuring = false;
  // (Tracks that only wait keep a song open: it ends with its last note.)
  if (s.finished) { length = int64_t(std::max(s.lastSound + 1.5 * kRate, s.lastHeld) + 2.5 * kRate); return; }
  double from = -1, to = -1;
  for (int i = 0; i < kTracks; ++i) {
    const auto& r = s.rounds[size_t(i)];
    if (s.tracks[size_t(i)].active && !s.tracks[size_t(i)].idle && r.to >= 0 && r.to - r.from > to - from) from = r.from, to = r.to;
  }
  if (to >= 0) loopStart = int64_t(from), length = loopEnd = int64_t(to);
  else length = int64_t(s.songTime);
}

int JaiSeqPlayer::render(int16_t* stereo, int frames) {
  State& s = *state_;
  if (!s.ok) return 0;
  int written = 0;
  while (written < frames) {
    if (s.stopAt >= 0 && s.produced >= s.stopAt) break;
    if (s.finished && s.stopAt < 0) break;
    while (s.tickClock <= 0) s.tick(), s.tickClock += s.samplesPerTick();
    s.tickClock -= 1;
    double left = 0, right = 0;
    s.mix(left, right);
    double gain = 0.3;
    if (s.fadeFrom >= 0 && s.produced > s.fadeFrom && s.fadeSamples > 0) gain *= std::max(0.0, 1.0 - double(s.produced - s.fadeFrom) / double(s.fadeSamples));
    stereo[written * 2] = int16_t(std::clamp(left * gain, -32768.0, 32767.0));
    stereo[written * 2 + 1] = int16_t(std::clamp(right * gain, -32768.0, 32767.0));
    ++s.produced, ++written;
  }
  return written;
}

} // namespace gamemusic
