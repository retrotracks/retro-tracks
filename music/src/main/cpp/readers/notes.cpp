// PlayStation 2 songs kept as notes that lie unlisted on the disc or in a big file: Square's ("BGM " songs, "WD"
// instruments: Final Fantasy X to XII) and Sony's own (sequences, banks and their sounds). Both say how long they are
// and begin on a sector or a 16-byte step, so they are found on the same walk that looks for sound files (carve).
#include "readers.h"

#include <algorithm>
#include <cstring>
#include <set>

namespace gamemusic {

std::vector<uint8_t> armsUnpacked(const std::vector<uint8_t>& packed, size_t* used);

namespace {

bool isVersion(const uint8_t* h) { return std::memcmp(h, "IECSsreV", 8) == 0 && le32(h + 8) == 16; }

// Where each sound of a Sony bank begins in its body.
std::vector<uint32_t> soundPlaces(const std::vector<uint8_t>& bank) {
  std::vector<uint32_t> places;
  for (size_t at = 16; at + 16 <= bank.size(); at += 4) {
    if (std::memcmp(&bank[at], "IECSigaV", 8) != 0) continue;
    const uint32_t count = le32(&bank[at + 12]) + 1;
    if (count > 4096) break;
    for (uint32_t i = 0; i < count && at + 20 + i * 4 <= bank.size(); ++i) {
      const uint32_t row = le32(&bank[at + 16 + i * 4]);
      if (row != 0xFFFFFFFF && at + row + 4 <= bank.size()) places.push_back(le32(&bank[at + row]));
    }
    break;
  }
  std::sort(places.begin(), places.end());
  places.erase(std::unique(places.begin(), places.end()), places.end());
  return places;
}

// How well the sounds of a bank fit what lies at `at` (0 to 1): sixteen bytes of PlayStation sound begin with a byte whose
// halves are at most 12 and 4 and a mark below 8, and where a sound begins the one before it has just ended.
double fits(const std::vector<uint8_t>& body, int64_t at, int64_t size, const std::vector<uint32_t>& places) {
  int good = 0, all = 0;
  auto block = [&](int64_t p) { return body.data() + p; };
  for (const uint32_t place : places) {
    if (place + 32 > size || at + int64_t(place) + 32 > int64_t(body.size())) { ++all; continue; }
    const uint8_t *b = block(at + place + 16), *first = block(at + place);
    bool ok = (b[0] & 15) <= 12 && b[0] >> 4 <= 4 && b[1] < 8 && (first[0] & 15) <= 12 && first[0] >> 4 <= 4 && first[1] < 7;  // (7: what follows an ending)
    if (ok && place >= 16) {
      const uint8_t* last = block(at + place - 16);
      ok = (last[1] & 1 && last[1] < 8) || std::all_of(last, last + 16, [](uint8_t v) { return v == 0; }) || last[2] == 0x77;
    } else if (ok) {
      ok = std::any_of(b, b + 64, [](uint8_t v) { return v != 0; });
    }
    good += ok, ++all;
  }
  return all ? double(good) / all : 0;
}

std::vector<uint8_t> piece(Source& file, int64_t at, int64_t size, int64_t most) {
  std::vector<uint8_t> data;
  if (size <= 0 || size > most || at < 0 || at >= file.size()) return data;
  data.resize(size_t(std::min(size, file.size() - at)));
  if (data.empty() || !file.read(at, data.data(), data.size())) data.clear();
  return data;
}

} // namespace

void NoteFinder::look(const std::string& file, int64_t at, const uint8_t* h) {
  if (h[0] < 4) {
    const int64_t size = int64_t(le32(h + 24)) + le32(h + 28);
    if (nineSongs(h, 64) && size > 0x100 && size < (8 << 20) && songs_.size() < 4000) songs_.push_back({file, at, size, 'n', 0, 0});
  } else if (h[0] == 'B' && h[1] == 'G' && h[2] == 'M' && h[3] == ' ') {
    const uint32_t size = le32(h + 16), first = le32(h + 32);
    if (h[8] < 1 || h[8] > 64 || le16(h + 14) < 24 || le16(h + 14) > 960 || size < 0x40 || size > (1 << 20) || first < 4 || first > size || le32(h + 20) || le32(h + 24) || le32(h + 28)) return;
    if (songs_.size() < 4000) songs_.push_back({file, at, int64_t(size) + 32, 'q', le16(h + 4), le16(h + 6)});
  } else if (h[0] == 'W' && h[1] == 'D') {
    const uint32_t sounds = le32(h + 4), count = le32(h + 8), parts = le32(h + 12), first = le32(h + 32);
    if (sounds < 0x100 || sounds > (16 << 20) || count < 1 || count > 1024 || parts < 1 || parts > 4096 || first < 0x20 + count * 4 || first > 0x40 + count * 4 + 64) return;
    if (banks_.size() < 8000) banks_.push_back({file, at, int64_t(first) + parts * 32 + sounds, 'q', le16(h + 2), 0});
  } else if (isVersion(h)) {
    // Version, then what it is: a bank ("daeH", its size, the size of its sounds) or sequences ("uqeS", their size).
    const uint8_t* k = h + 16;
    if (std::memcmp(k, "IECS", 4) != 0) return;
    const uint32_t size = le32(k + 12), body = le32(k + 16);
    if (std::memcmp(k + 4, "daeH", 4) == 0 && size >= 0x80 && size < (8 << 20) && body >= 0x400 && body < (32 << 20)) banks_.push_back({file, at, int64_t(size), 's', int(banks_.size()), int64_t(body)});
    else if (std::memcmp(k + 4, "uqeS", 4) == 0 && size >= 0x60 && size < (4 << 20) && songs_.size() < 4000) songs_.push_back({file, at, int64_t(size), 's', 0, 0});
  }
}

bool NoteFinder::covers(const std::string& file, int64_t from, int64_t to) const {
  return std::any_of(banks_.begin(), banks_.end(), [&](const Block& b) { return b.file == file && from < b.at + b.size + b.more + 4096 && b.at < to; });
}

void NoteFinder::tracks(Container& disc, std::vector<Track>& tracks) {
  if (songs_.empty()) return;
  std::map<std::string, std::shared_ptr<Source>> open;
  auto source = [&](const std::string& name) {
    auto& file = open[name];
    if (!file) if (const Entry* e = disc.find(name)) file = disc.open(*e);
    return file;
  };
  // Sony's: the sounds lie behind their bank or the songs after it, or before it (files are often kept by name: .bd, .hd, .sq).
  for (Block& b : banks_) {
    if (b.kind != 's') continue;
    b.sounds = -1;
    const auto file = source(b.file);
    if (!file || scanStopped()) continue;
    const std::vector<uint32_t> places = soundPlaces(piece(*file, b.at, b.size, 8 << 20));
    if (places.empty()) continue;
    double best = 0.85;
    auto search = [&](int64_t from, int64_t slack) {
      if (from < 0) slack += from, from = 0;
      const auto body = piece(*file, from, std::min(b.more + slack, file->size() - from), 34 << 20);
      for (int64_t at = 0; at <= slack; at += 4) {
        // (Those on a round step first: files begin there.)
        const double fit = fits(body, at, b.more, places) - (((from + at) & 15) ? 0.05 : 0);
        if (fit > best) best = fit, b.sounds = from + at;
        if (fit >= 1) return true;
      }
      return false;
    };
    int64_t end = b.at + b.size;
    bool found = search(end, 2048);
    for (const Block& s : songs_) {
      if (found) break;
      if (s.kind == 's' && s.file == b.file && s.at >= end && s.at < end + 2048) end = s.at + s.size, found = search(end, 2048);
    }
    if (!found) search(b.at - b.more - 2048, 2048);
  }
  // Banks one after another, then their sounds in the same order (Monster Rancher 3).
  for (size_t i = 0; i < banks_.size();) {
    size_t last = i;
    auto next = [&](size_t k) { return k + 1 < banks_.size() && banks_[k].kind == 's' && banks_[k + 1].kind == 's' && banks_[k + 1].file == banks_[k].file && banks_[k + 1].at >= banks_[k].at + banks_[k].size && banks_[k + 1].at < banks_[k].at + banks_[k].size + 2048; };
    while (next(last)) ++last;
    const auto file = last > i ? source(banks_[i].file) : nullptr;
    if (file && std::all_of(banks_.begin() + int64_t(i), banks_.begin() + int64_t(last) + 1, [](const Block& b) { return b.sounds < 0; })) {
      int64_t at = banks_[last].at + banks_[last].size;
      for (size_t k = i; k <= last; ++k) {
        Block& b = banks_[k];
        const std::vector<uint32_t> places = soundPlaces(piece(*file, b.at, b.size, 8 << 20));
        const auto body = piece(*file, at, b.more + 4096, 34 << 20);
        double best = 0.85;
        for (int64_t pad = 0; pad < 4096 && !places.empty(); pad += 4) {
          const int64_t here = at + pad;
          const double fit = fits(body, pad, b.more, places) - (here & 15 ? 0.05 : here & 2047 ? 0.02 : 0);
          if (fit > best) best = fit, b.sounds = here;
        }
        if (b.sounds < 0) break;
        at = b.sounds + b.more;
      }
    }
    i = last + 1;
  }
  char text[200];
  std::set<std::string> seen;
  for (const Block& song : songs_) {
    if (scanStopped()) return;
    const auto file = source(song.file);
    if (!file) continue;
    if (song.kind == 'n') {
      // Instruments, sounds and song in one piece.
      const auto bank = piece(*file, song.at, song.size, 8 << 20);
      for (int which = 0, songs = nineSongs(bank.data(), bank.size()); which < songs; ++which) {
        for (const int index : nineVariants(bank, which)) {
          std::snprintf(text, sizeof text, "/@score~notes~n%d~%llx-%llx~0-0", index, static_cast<long long>(song.at), static_cast<long long>(song.size));
          scoreTrack(song.file + text + ".ps2score", nineScore(bank, index), "Music " + std::to_string(++number_), tracks);
        }
      }
      continue;
    }
    // The banks that may play it: for Square's the one of its number, for Sony's the nearest; those lying closest first.
    std::vector<const Block*> near;
    for (const Block& b : banks_) if (b.kind == song.kind && b.file == song.file && (b.kind == 'q' ? b.number == song.bank : b.sounds >= 0)) near.push_back(&b);
    // (What lies between the two; a bank and its sounds are one thing when they touch.)
    auto away = [&](const Block* b) {
      int64_t from = b->at, to = b->at + b->size;
      if (b->kind == 's' && b->sounds >= to && b->sounds < to + 4096) to = b->sounds + b->more;
      if (b->kind == 's' && b->sounds + b->more <= from && b->sounds + b->more + 4096 > from) from = b->sounds;
      return from >= song.at + song.size ? (from - song.at - song.size) / 4096 * 2 + 1 : (song.at - to) / 4096 * 2;
    };
    std::sort(near.begin(), near.end(), [&](const Block* a, const Block* b) { return away(a) < away(b); });
    if (near.empty()) continue;
    const auto notes = piece(*file, song.at, song.size, 4 << 20);
    uint64_t print = 1469598103934665603u;
    for (uint8_t c : notes) print = (print ^ c) * 1099511628211u;
    if (notes.empty() || !seen.insert(std::to_string(print)).second) continue;
    const int count = song.kind == 'q' ? 1 : std::min(sonySequences(notes), 64);
    for (int i = 0; i < count; ++i) {
      const Block* best = nullptr;
      int most = 0;
      if (song.kind == 's') {
        // Those that touch the song, or, when none does, whichever of the nearest are played best.
        const bool touching = away(near[0]) <= 1;
        double top = 0.5;
        for (size_t k = 0; k < near.size() && k < 40; ++k) {
          const Block& b = *near[k];
          if (touching && away(&b) > 1) break;
          const auto score = sonyScore(notes, i, piece(*file, b.at, b.size, 8 << 20), std::vector<uint8_t>(size_t(b.more)));
          double played = 0, used = 0;
          if (score) scoreFit(*score, played, used);
          const double fit = (played > 0.995 ? 1 : played * 0.8) + used - (best ? 0.02 : 0);
          if (played > 0.5 && fit > top) top = fit, best = &b;
        }
      }
      for (size_t k = 0; song.kind == 'q' && k < near.size() && k < 3; ++k) {
        const Block& b = *near[k];
        const auto score = squareScore(notes, piece(*file, b.at, b.size, 32 << 20));
        if (!score) continue;
        Ps2Player player(score, 0, 0);
        int found = 0, missing = 0;
        int64_t length = 0, from = 0, to = 0;
        if (player.ok()) player.measure(length, from, to), player.notes(found, missing);  // (counted while measuring)
        if (found - missing > most) most = found - missing, best = &b;
        if (!missing && found) break;
      }
      if (!best) continue;
      int n = std::snprintf(text, sizeof text, "/@score~notes~%c%d~%llx-%llx~%llx-%llx", song.kind, i, static_cast<long long>(song.at), static_cast<long long>(song.size), static_cast<long long>(best->at), static_cast<long long>(best->size));
      if (song.kind == 's') n += std::snprintf(text + n, sizeof text - size_t(n), "~%llx-%llx", static_cast<long long>(best->sounds), static_cast<long long>(best->more));
      const std::string path = song.file + text + ".ps2score";
      ++number_;
      scoreTrack(path, openScore(disc, path), "Music " + std::to_string(song.kind == 'q' ? song.number : number_), tracks);
    }
  }
}

std::shared_ptr<Ps2Score> foundScore(Container& disc, const std::string& file, const std::string& said) {
  char kind = 0;
  int index = 0;
  unsigned long long at[3] = {}, size[3] = {};
  const int read = std::sscanf(said.c_str(), "%c%d~%llx-%llx~%llx-%llx~%llx-%llx", &kind, &index, &at[0], &size[0], &at[1], &size[1], &at[2], &size[2]);
  const Entry* entry = disc.find(file);
  auto source = entry && read >= 6 ? disc.open(*entry) : nullptr;
  if (!source) return nullptr;
  for (int i = 0; i < 3; ++i) if (at[i] > uint64_t(source->size()) || size[i] > (32u << 20)) return nullptr;
  const auto notes = piece(*source, int64_t(at[0]), int64_t(size[0]), 4 << 20);
  auto bank = piece(*source, int64_t(at[1]), int64_t(size[1]), 32 << 20);
  if (kind == 'n') return nineScore(piece(*source, int64_t(at[0]), int64_t(size[0]), 8 << 20), index);
  if (notes.empty() || (bank.empty() && kind != 'b')) return nullptr;
  if (kind == 'k') {
    // Square's: the song, then every collection of sounds it uses.
    std::vector<std::vector<uint8_t>> sets;
    std::vector<uint8_t> song = notes;
    int part = 0;
    for (size_t p = said.find('~'); p != std::string::npos; p = said.find('~', p + 1)) {
      unsigned long long from = 0, long_ = 0;
      if (std::sscanf(said.c_str() + p, "~%llx-%llx", &from, &long_) != 2 || ++part > 12) return nullptr;
      if (part == 2 && index == 1) {
        // (Packed in a file: the place is the one once it is unpacked.)
        song = squareUnpacked(notes);
        if (from + long_ > song.size()) return nullptr;
        song = std::vector<uint8_t>(song.begin() + int64_t(from), song.begin() + int64_t(from + long_));
        continue;
      }
      if (part > 1 && from <= uint64_t(source->size())) sets.push_back(piece(*source, int64_t(from), int64_t(long_), 2 << 20));
    }
    return akaoScore(song, sets);
  }
  if (kind == 'e' && read == 8) return hmpkScore(notes, bank, piece(*source, int64_t(at[2]), int64_t(size[2]), 1 << 20));
  if (kind == 'd' && read == 8) {
    // (A fourth place: where in the sound memory the sounds belong.)
    unsigned long long address = 0;
    if (const size_t mark = said.rfind('~'); std::sscanf(said.c_str() + mark, "~%llx-", &address) != 1) return nullptr;
    return seqScore(gianSong(notes), 0, gianHead(bank, uint32_t(address), uint32_t(size[2])), piece(*source, int64_t(at[2]), int64_t(size[2]), 1 << 20));
  }
  if (kind == 'c' && read == 8) return seqScore(squeezedSong(notes), 0, squeezedHead(bank), piece(*source, int64_t(at[2]), int64_t(size[2]), 1 << 20));
  if (kind == 'o') return hosaScore(notes, std::move(bank));
  if (kind == 'l' || kind == 'a') return crystalScore(crystalOpened(notes), bank, index, kind == 'a');
  if (kind == 'r') {
    // Naughty Dog's: the head, the song, then the banks with its sounds.
    std::vector<std::vector<uint8_t>> banks;
    int part = 0;
    for (size_t p = said.find('~'); p != std::string::npos; p = said.find('~', p + 1), ++part) {
      unsigned long long from = 0, long_ = 0;
      if (std::sscanf(said.c_str() + p, "~%llx-%llx", &from, &long_) != 2 || part > 16 || from > uint64_t(source->size())) return nullptr;
      if (part > 1) banks.push_back(piece(*source, int64_t(from), int64_t(long_), 1 << 20));
    }
    return howlScore(notes, bank, index, banks);
  }
  if (kind == 'x' || kind == 'y') {
    // Square's other driver's, and tri-Ace's: the song, then its banks.
    std::vector<std::vector<uint8_t>> banks;
    int part = 0;
    for (size_t p = said.find('~'); p != std::string::npos; p = said.find('~', p + 1), ++part) {
      unsigned long long from = 0, long_ = 0;
      if (std::sscanf(said.c_str() + p, "~%llx-%llx", &from, &long_) != 2 || part > 8 || from > uint64_t(source->size())) return nullptr;
      if (part) banks.push_back(piece(*source, int64_t(from), int64_t(long_), 1 << 20));
    }
    return kind == 'y' ? aceScore(notes, banks) : smdsScore(notes, banks);
  }
  if (kind == 'm') {
    // Metal Gear Solid's: the file of songs, then every table of sounds there is.
    std::vector<std::vector<uint8_t>> tables;
    int part = 0;
    for (size_t p = said.find('~'); p != std::string::npos; p = said.find('~', p + 1), ++part) {
      unsigned long long from = 0, long_ = 0;
      if (std::sscanf(said.c_str() + p, "~%llx-%llx", &from, &long_) != 2 || part > 8 || from > uint64_t(source->size())) return nullptr;
      if (part) tables.push_back(piece(*source, int64_t(from), int64_t(long_), 1 << 20));
    }
    return gearScore(notes, index, tables);
  }
  if (kind == 'w' && read == 8) return seqScore(armsUnpacked(notes, nullptr), index, bank, piece(*source, int64_t(at[2]), int64_t(size[2]), 1 << 20));
  if (kind == 'v' || kind == 'h') {
    // (The sounds may lie in several pieces, one after the other.)
    std::vector<uint8_t> body;
    int part = 0;
    for (size_t p = said.find('~'); p != std::string::npos; p = said.find('~', p + 1)) {
      unsigned long long from = 0, long_ = 0;
      if (std::sscanf(said.c_str() + p, "~%llx-%llx", &from, &long_) != 2 || part > 40) return nullptr;
      if (++part < 3) continue;
      const auto more = from <= uint64_t(source->size()) ? piece(*source, int64_t(from), int64_t(long_), 1 << 20) : std::vector<uint8_t>();
      if (more.empty()) return nullptr;
      body.insert(body.end(), more.begin(), more.end());
    }
    return body.empty() ? nullptr : seqScore(notes, index, bank, std::move(body));
  }
  if (kind == 't') {
    // Konami's: the song, then heads and sounds in turns; the number says which of the banks are the song's second (bits).
    std::vector<VabPart> parts;
    std::vector<uint8_t> head;
    int part = 0;
    for (size_t p = said.find('~'); p != std::string::npos; p = said.find('~', p + 1), ++part) {
      unsigned long long from = 0, long_ = 0;
      if (std::sscanf(said.c_str() + p, "~%llx-%llx", &from, &long_) != 2 || part > 8 || from > uint64_t(source->size())) return nullptr;
      if (part == 0) continue;
      auto data = piece(*source, int64_t(from), int64_t(long_), 1 << 20);
      if (part % 2) head = std::move(data);
      else parts.push_back({index >> (part / 2 - 1) & 1, std::move(head), std::move(data)});
    }
    return layeredScore(notes, std::move(parts));
  }
  if (kind == 'b') {
    // HeartBeat's: the song, then for each of its four banks where the instruments and where the sounds are (0-0: none).
    std::vector<HeartBank> banks;
    std::vector<uint8_t> tones;
    int part = 0;
    for (size_t p = said.find('~'); p != std::string::npos; p = said.find('~', p + 1), ++part) {
      unsigned long long from = 0, long_ = 0;
      if (std::sscanf(said.c_str() + p, "~%llx-%llx", &from, &long_) != 2 || part > 8) return nullptr;
      if (part == 0) continue;
      auto data = long_ && from <= uint64_t(source->size()) ? piece(*source, int64_t(from), int64_t(long_), 1 << 20) : std::vector<uint8_t>();
      if (part % 2) tones = std::move(data);
      else if (!tones.empty() && !data.empty()) banks.push_back({part / 2 - 1, std::move(tones), std::move(data)});
    }
    return heartScore(notes, index, banks);
  }
  if (kind == 'q') return squareScore(notes, std::move(bank));
  return kind == 's' && read == 8 ? sonyScore(notes, index, bank, piece(*source, int64_t(at[2]), int64_t(size[2]), 32 << 20)) : nullptr;
}

} // namespace gamemusic
