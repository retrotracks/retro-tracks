// The song files of DOS games: how long each is, and the song in it. (The notes: dos_notes.cpp, played by dos_opl.cpp;
// tracker modules: dos_modules.cpp.)
#pragma once

#include <functional>
#include <set>

#include "dos_opl.h"

namespace gamemusic {

// All of these want the bytes from the file's beginning on and give null / 0 when it is something else.
size_t midiSize(const uint8_t* b, size_t size);
std::shared_ptr<NoteSong> midiSong(const uint8_t* b, size_t size);
std::vector<std::pair<size_t, size_t>> xmiParts(const uint8_t* b, size_t size, size_t& whole);
std::shared_ptr<NoteSong> xmiSong(const uint8_t* b, size_t size);
size_t hmpSize(const uint8_t* b, size_t size);
std::shared_ptr<NoteSong> hmpSong(const uint8_t* b, size_t size);
size_t hmiSize(const uint8_t* b, size_t size);
std::shared_ptr<NoteSong> hmiSong(const uint8_t* b, size_t size);
size_t musSize(const uint8_t* b, size_t size);
std::shared_ptr<NoteSong> musSong(const uint8_t* b, size_t size);
std::shared_ptr<NoteSong> cmfSong(const uint8_t* b, size_t size, size_t* whole = nullptr);
std::shared_ptr<NoteSong> microproseSong(const uint8_t* bytes, size_t size);

// Tracker modules: samples and the patterns they are played in.
struct ModuleCell { uint8_t note = 0, instrument = 0, volume = 255, effect = 0, value = 0; };  // note: 1 on (C of the lowest octave), 254 off; volume 255: none
struct ModuleSynth;
struct ModuleSample {
  std::vector<float> data;
  int volume = 64;
  double middle = 8363;  // its rate at the middle C
  int64_t loopStart = 0, loopEnd = 0;  // none when equal
  int hold = 0, decay = 0;                 // OctaMED: how long a note stays before it fades, and how fast (0: at once)
  std::shared_ptr<const ModuleSynth> synth;  // OctaMED: a synthesized sound
};
// OctaMED's synthesized sounds: short waves, and two lists of commands that say how loud and which one.
struct ModuleSynth {
  std::vector<uint8_t> volume, wave;
  int volumeSpeed = 1, waveSpeed = 1;
  std::vector<ModuleSample> waves;
};
struct Module {
  std::string kind, title;
  int channels = 4, speed = 6, global = 64;
  double tempo = 125;
  double level = 1;                        // Amiga disks: lower, so that four loud channels are never cut off
  bool med = false, everyTick = false;     // OctaMED's rules; slides on the row's first step too
  std::vector<float> loud;                 // each channel's own loudness, when they have one
  std::function<double(int)> ticksOf;      // OctaMED: a tempo said in the song, in our beats
  bool screamer = false;  // Scream Tracker's rules, not ProTracker's
  bool fastSlides = false, amiga = false;
  std::vector<int> order;
  std::vector<std::vector<ModuleCell>> patterns;  // rows of `channels` cells: 64, OctaMED's any number
  std::vector<ModuleSample> samples;              // from 1
  std::vector<float> pan;                         // 0 left to 1 right
  // worked out by playing it once without sound
  double seconds = 0, loop = -1;  // loop: where it goes back to, -1 when it ends
  int notes = 0;
  int restart = 0;  // the place in the order it goes back to at the end
  int first = 0;  // the place in the order it starts from: some hold several songs behind one another
};
size_t modSize(const uint8_t* b, size_t size);
size_t s3mSize(const uint8_t* b, size_t size);
size_t psmSize(const uint8_t* b, size_t size);  // Epic MegaGames' (MASI), in its two forms
size_t amfSize(const uint8_t* b, size_t size);  // the DSMI sound library's (Aladdin, Cannon Fodder 2)
size_t stmSize(const uint8_t* b, size_t size);  // Scream Tracker 2's
size_t sfxSize(const uint8_t* b, size_t size);  // SoundFX's, an Amiga program (`b`: 64 or 128 bytes before its patterns' list begins)
size_t medSize(const uint8_t* b, size_t size);  // OctaMED's (med_modules.cpp)
std::shared_ptr<Module> medModule(const uint8_t* b, size_t size);
size_t oldModSize(const uint8_t* b, size_t size);  // the first trackers' on the Amiga, with 15 samples and no mark: only for a file as a whole
size_t moduleSize(const uint8_t* b, size_t size);  // any of them
std::shared_ptr<Module> modModule(const uint8_t* b, size_t size);
std::shared_ptr<Module> s3mModule(const uint8_t* b, size_t size);
std::shared_ptr<Module> psmModule(const uint8_t* b, size_t size);
std::shared_ptr<Module> amfModule(const uint8_t* b, size_t size);
std::shared_ptr<Module> stmModule(const uint8_t* b, size_t size);
std::shared_ptr<Module> sfxModule(const uint8_t* b, size_t size);
std::shared_ptr<Module> oldModule(const uint8_t* b, size_t size);
std::shared_ptr<Module> moduleOf(const uint8_t* b, size_t size);

class ModulePlayer {
public:
  static constexpr int kRate = 44100;
  explicit ModulePlayer(std::shared_ptr<const Module> module);
  ~ModulePlayer();
  void restart();
  void render(int16_t* stereo, int frames);
  void skip(int64_t frames);
  static void measure(const std::shared_ptr<Module>& module);  // fills in seconds, loop and notes (`first` may be set before)
  static std::vector<int> starts(const std::shared_ptr<Module>& module);  // where its songs start: 0, and places the song before never comes to

private:
  struct State;
  static void walk(const std::shared_ptr<Module>& module, std::set<int>& visited);
  std::unique_ptr<State> s_;
};

} // namespace gamemusic
