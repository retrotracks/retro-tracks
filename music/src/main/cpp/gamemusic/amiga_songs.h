// Amiga songs that are small programs of their own rather than patterns of notes: TFMX (Chris Huelsbeck's) and the like.
// Each is a list of commands for the four voices of the Amiga's sound chip, taken up a step at a time.
#pragma once

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace gamemusic {

// One voice of the chip: it plays a piece of memory round and round; a new piece counts from the next round on.
struct AmigaVoice {
  int64_t from = 0, length = 0;          // what comes next (bytes)
  int64_t nowFrom = 0, nowLength = 0;    // what is being played
  double at = 0, period = 0;
  int volume = 0;                        // 0 to 64
  int rounds = 0;                        // how often a piece has ended
  bool on = false;
  float pan = 0.5f;
  void begin() { on = true, nowFrom = from, nowLength = length, at = 0; }
};

class AmigaTune {
public:
  virtual ~AmigaTune() = default;
  virtual int songs() const = 0;
  virtual void start(int song) = 0;
  virtual void tick() = 0;
  std::vector<AmigaVoice> voices;
  std::vector<int8_t> memory;            // the samples
  double hertz = 50;                     // steps a second
  bool ended = false;
  uint64_t place = 0;                    // where in the song it is, set whenever a new part begins
  bool placed = false;
  int notes = 0;
  // (Voices that go round separately: the longest one's way, in steps, once all are known.)
  int64_t roundFrom = -1, roundTo = -1;
};

// The song's parts in one: "AMIGASNG", its kind (4 letters), the sizes of the two files, then both.
std::vector<uint8_t> amigaJoined(const char* kind, const std::vector<uint8_t>& song, const std::vector<uint8_t>& samples);
size_t amigaSongSize(const uint8_t* b, size_t size);
std::unique_ptr<AmigaTune> amigaTune(const uint8_t* b, size_t size);
std::unique_ptr<AmigaTune> tfmxTune(const uint8_t* song, size_t size, const uint8_t* samples, size_t sampleSize);
std::unique_ptr<AmigaTune> rjpTune(const uint8_t* song, size_t size, const uint8_t* samples, size_t sampleSize);

std::unique_ptr<AmigaTune> maxtraxTune(const uint8_t* song, size_t size, const uint8_t* samples, size_t sampleSize);
// MaxTrax: whether it is such a file from end to end, how many songs and which samples it holds, and which ones its songs ask for.
struct MaxtraxParts { int songs = 0; std::vector<int> has, wants; };
bool maxtraxParts(const uint8_t* b, size_t size, MaxtraxParts& parts);
// Richard Joseph's: how long the song is, and how long the file of samples it was made for (0: not such a song).
std::pair<size_t, size_t> rjpSizes(const uint8_t* song, size_t size);

class AmigaPlayer {
public:
  static constexpr int kRate = 44100;
  AmigaPlayer(std::unique_ptr<AmigaTune> tune, int song) : tune_(std::move(tune)), song_(song) { restart(); }
  void restart() { tune_->start(song_), left_ = 0; }
  void render(int16_t* stereo, int frames) { run(stereo, frames); }
  void skip(int64_t frames) { run(nullptr, frames); }
  struct Length { double seconds = 0, loop = -1; int notes = 0; };
  static Length measure(AmigaTune& tune, int song);

private:
  void run(int16_t* out, int64_t frames);
  void mix(int16_t* out, int frames);
  std::unique_ptr<AmigaTune> tune_;
  int song_;
  double left_ = 0;
};

} // namespace gamemusic
