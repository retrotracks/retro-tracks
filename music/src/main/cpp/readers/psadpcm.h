// PlayStation sound data without a header: found by its own shape, and how it is woven worked out from the sound itself.
#pragma once

#include "readers.h"

namespace gamemusic {

// A stretch of PlayStation ADPCM inside a file.
struct PsStretch {
  int64_t start = 0, end = 0;
};

// How the channels of a stretch lie: `channels` blocks of `block` bytes take turns. Channels 0: it could not be told.
struct PsWeave {
  int channels = 0;
  int block = 0;
  double sure = 0;  // how clearly it won
  int skip = 0;     // the first block begins here
  int pad = 0;      // bytes of nothing at the end of each block
  int lead = 0;     // and at the beginning
};

// (Blitz Games' sound is laid down in pieces of this size, each with 16 bytes of its own in front.)
constexpr int kPsPiece = 32768;

struct PsFrame {
  static bool valid(const uint8_t* f) { return f[1] <= 7 && (f[0] >> 4) <= 4 && (f[0] & 15) <= 12; }
};

// Decodes one 16-byte frame into 28 samples; h1 / h2 are the last two samples before it and are moved on.
void psDecode(const uint8_t* frame, float* out, float& h1, float& h2);

// How far a sound's notes lie from A = 440 Hz and its half steps, heard as if played at `rate`: a point on a circle a half
// step round (re 1, im 0: in tune), shorter the less clear. (So 48,000 heard as 44,100 lies on the far side.)
std::pair<double, double> heardTuning(const std::vector<float>& x, double rate);

// Does this sector (2048 bytes) hold PlayStation sound? 1 yes, 0 no, 2 nothing but zeros.
int psSector(const uint8_t* sector);

// Every long stretch of such sound in what it is fed (pieces that follow each other, whole sectors), cut where one
// sound ends and another begins.
class PsFinder {
public:
  explicit PsFinder(int64_t least) : least_(least) {}
  void feed(int64_t at, const uint8_t* data, size_t size);
  void close();
  std::vector<PsStretch> found;

private:
  int64_t least_, start_ = -1, last_ = -1, next_ = -1;
  int shift_ = 0;         // the sound lies this many bytes off the sectors
  bool endMark_ = false;  // its last sector closed a sound
  std::vector<uint8_t> tail_;  // the last sector fed, for sound that began inside it
};
std::vector<PsStretch> psStretches(Source& file, int64_t least, const std::function<bool(int64_t bytes)>& more, int64_t from = 0, int64_t to = -1);

// What the sounds found in one game most likely are: every one gets its channels and their blocks, the ones of one file
// having a say in each other's, and all of them one speed (nothing in the sound states it: the tuning of the music
// tells 44100 and 22050 from 48000, 32000 and 24000, and the commonest of each is taken).
struct PsFound {
  std::string file;
  PsStretch at;
  RawSound sound;
};
void psShape(Container& container, std::vector<PsFound>& found, const std::function<bool(double done)>& more);

// Songs that seem to have one track and are two or three woven together, or whose pieces don't fit: what stands in `sounds` is
// put right; how many were. Songs that hung on the end of another one come in `glued`.
std::vector<int64_t> psSeams(Source& file, const RawSound& song);
// Cuts songs at their seams; the parts behind the first come in `glued`. Songs smaller than `least` bytes aren't looked through.
void psCut(Source& file, const std::vector<RawSound*>& sounds, std::map<const RawSound*, std::vector<RawSound>>& glued, int64_t least);
size_t psTwins(Source& file, const std::vector<RawSound*>& sounds, const std::function<bool()>& more, std::map<const RawSound*, std::vector<RawSound>>* glued);

// Of how many tracks the headless songs of a file are really woven, heard at the joins: what stands in `sounds` is put right.
void psRecount(Source& file, const std::vector<RawSound*>& sounds, std::map<const RawSound*, std::vector<RawSound>>* glued = nullptr);

// How well each way of weaving two channels fits a stretch, the best first (heard at several places of it).
// `only`: just these sizes of block are tried.
std::vector<PsWeave> psWeaves(Source& file, const PsStretch& stretch, const std::vector<int>& only = {});

// One channel of the sound that starts at `data`, as samples.
std::vector<float> psUnweave(const uint8_t* data, size_t size, const PsWeave& weave, int channel);

} // namespace gamemusic
