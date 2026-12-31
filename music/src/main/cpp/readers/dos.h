// DOS games, zipped or as a folder: the songs in their files, wherever they lie in them (dos.cpp).
#pragma once

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "readers.h"
#include "../packs/packs.h"

namespace gamemusic {

struct DosSong {
  std::string file;   // the file itself, or a place in it ("MUSIC.DAT/@000000012345-678.xmi")
  int number = 0;     // of a file with several
  std::string kind;   // "XMI", "MOD" ... ; "VOC", "WAV": recordings
  std::string title;  // said by the song itself
  std::string name;   // of the file in the archive it lies in
  int parts = 1;      // how many songs that file has
  uint64_t tune = 0;  // the same for the same notes (0: not known)
  bool noise = false;  // a rumble, a waterfall: no notes to speak of, however long
  bool roland = false;  // written for the MT-32, whose instruments have other numbers
  std::vector<uint32_t> melody;  // its notes but the drums, in order: tenths of a second * 128 + key
  int notes = 0, rate = 44100, channels = 2;
  double seconds = 0, loop = -1;  // loop: where it goes back to; -1: it ends
};

// A zip's files: is it a DOS game?
bool dosZip(const std::vector<ZipEntry>& entries);
// What a DOS game is known by: its biggest files, by name, size and check sum (saved games and settings change by playing).
std::string dosSigns(const std::vector<ZipEntry>& entries);
bool isDos(Container& container);
// An Amiga's disks or CD, or a Jaguar's cartridge: their songs are tracker modules.
bool isAmiga(Container& container);
// Of a CD of the Amiga's (which is no DOS game above): the songs in these unpacked bytes.
bool isAmigaCd(Container& container);
std::vector<DosSong> amigaCdSongs(const Entry& entry, const std::vector<uint8_t>& bytes, const std::function<bool()>& stop);
// Is this song's file read here?
bool dosSongFile(Container& container, const std::string& file);
std::vector<DosSong> dosSongs(Container& container, const Entry& entry, const std::function<bool()>& stop);
std::unique_ptr<PackPlayer> openDosSong(Container& container, const Entry& entry, int number, bool forever, bool quick);

// A song that can go on for ever, with its end: twice round and out, or once.
template <class Song>
class SongPlayer : public PackPlayer {
public:
  SongPlayer(std::unique_ptr<Song> song, double seconds, double loop, bool forever) : song_(std::move(song)) {
    const auto frames = [](double s) { return int64_t(std::llround(s * Song::kRate)); };
    if (forever && loop >= 0) return;
    if (loop >= 0) fade_ = frames(seconds + (seconds - loop)), end_ = fade_ + 8 * Song::kRate;
    else fade_ = frames(seconds) + Song::kRate, end_ = fade_ + 2 * Song::kRate;
  }
  int rate() const override { return Song::kRate; }
  int64_t position() const override { return at_; }
  int64_t length() const override { return end_; }
  int render(int16_t* out, int frames) override {
    if (end_ >= 0) frames = int(std::min<int64_t>(frames, end_ - at_));
    if (frames <= 0) return 0;
    song_->render(out, frames);
    if (end_ >= 0 && at_ + frames > fade_) {
      for (int i = 0; i < frames; ++i) {
        const double x = std::clamp(double(end_ - at_ - i) / double(end_ - fade_), 0.0, 1.0);
        out[i * 2] = int16_t(out[i * 2] * x), out[i * 2 + 1] = int16_t(out[i * 2 + 1] * x);
      }
    }
    at_ += frames;
    return frames;
  }
  void seek(int64_t sample) override {
    if (end_ >= 0) sample = std::min(sample, end_);
    if (sample < at_) song_->restart(), at_ = 0;
    if (sample > at_) song_->skip(sample - at_), at_ = sample;
  }

private:
  std::unique_ptr<Song> song_;
  int64_t at_ = 0, fade_ = -1, end_ = -1;
};

// Songs that a list of the game's own names, spread over its volumes: Sierra's, id's (dos_sierra.cpp).
bool dosList(const std::string& path);
std::vector<DosSong> dosListed(Container& container, const Entry& entry, const std::function<bool()>& stop);
std::unique_ptr<PackPlayer> openDosListed(Container& container, const Entry& entry, int number, bool forever, bool quick);
// AdLib's own song files, the HSC tracker's and MicroProse's collections (dos_adlib.cpp).
bool dosAdlib(const std::string& path);
std::vector<DosSong> dosAdlibSongs(Container& container, const Entry& entry);
std::unique_ptr<PackPlayer> openDosAdlib(Container& container, const Entry& entry, int number, bool forever, bool quick);
// Songs packed in a file (dos_packed.cpp): how many there are, and one of them, unpacked. And two makers' own songs for the
// card's chip, by the file's ending.
// A MIDI song whose instruments for the card lie in it, as AdLib's own program wrote them; null for any other.
std::shared_ptr<struct NoteSong> adlibMidi(const uint8_t* bytes, size_t size);
size_t dosPieces(const std::string& path, const std::vector<uint8_t>& bytes);
bool dosLoose(const std::string& path, const std::vector<uint8_t>& bytes);  // packed songs among other things: plain ones may stand beside them
std::vector<uint8_t> dosPiece(const std::string& path, const std::vector<uint8_t>& bytes, size_t which);
struct NoteSong;
size_t dosChipParts(const std::string& kind, const std::vector<uint8_t>& bytes);
std::shared_ptr<NoteSong> dosChipSong(const std::string& kind, const std::vector<uint8_t>& bytes, size_t which);
// The same for the same notes in the same order, whatever plays them.
uint64_t dosTune(const NoteSong& song);

} // namespace gamemusic
