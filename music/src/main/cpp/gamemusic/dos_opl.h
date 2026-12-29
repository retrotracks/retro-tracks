// Music of DOS games kept as notes, played on a model of the sound card's own chip (Yamaha's OPL3, "AdLib" and "Sound
// Blaster") with the instruments that came with the game; a plain set made for this app stands in where none did.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace gamemusic {

struct NoteEvent {
  int64_t at = 0;  // samples at 44,100
  uint8_t kind = 0, channel = 0, a = 0, b = 0;  // as in MIDI: 8 off, 9 on, 11 controller, 12 instrument, 14 bend
};

// Two of the chip's operators: registers 20, 40, 60, 80, E0 of each, and C0 (its lower four bits).
struct OplPair {
  std::array<uint8_t, 5> mod{}, car{};
  uint8_t link = 0;
  double shift = 0;  // semitones
};

struct OplPatch {
  OplPair pair[2];
  int pairs = 1;       // 2: the second pair sounds as well
  bool joined = false; // ... and the four operators make one voice
  int fixed = -1;      // the only key it is played at (drums)
};

struct OplBank {
  enum class Levels { Miles, Doom, Plain, Sci0, Sci1, Micro };
  Levels levels = Levels::Plain;
  std::map<int, OplPatch> patches;  // bank * 256 + instrument
  std::map<int, OplPatch> drums;    // by key
  bool stereo = true;
  bool own = false;                 // the app's own instruments
  const OplPatch* find(int bank, int program) const;
  const OplPatch* drum(int key) const;
};

// Read from a game's files; empty when they are something else.
std::shared_ptr<OplBank> milesBank(const std::vector<uint8_t>& bytes);                                     // .AD, .OPL
std::shared_ptr<OplBank> adlibBanks(const std::vector<uint8_t>& melodic, const std::vector<uint8_t>& drums);  // HMI's .BNK pair
std::shared_ptr<OplBank> genmidiBank(const uint8_t* bytes, size_t size);                                   // Doom's GENMIDI
std::shared_ptr<OplBank> plainBank();

struct NoteSong {
  std::string kind;  // "MIDI", "XMI" ...
  std::vector<NoteEvent> events;  // in order
  int64_t length = 0, loopStart = -1, loopEnd = -1;
  int notes = 0;
  std::shared_ptr<OplBank> bank;  // its own (CMF); otherwise the game's
  bool drumMode = false;          // CMF: channels 12-16 are the chip's five drums
  std::vector<std::array<uint8_t, 2>> writes;  // songs that are register writes: events of kind 1, a = register, b = value
};

// The song on the chip, for ever if it goes round.
class OplSong {
public:
  static constexpr int kRate = 44100;
  // quick: the lighter model of the chip, for listening through many songs.
  OplSong(std::shared_ptr<const NoteSong> song, std::shared_ptr<const OplBank> bank, bool quick);
  ~OplSong();
  void restart();
  void render(int16_t* stereo, int frames);
  void skip(int64_t frames);

private:
  struct State;
  std::unique_ptr<State> s_;
};

} // namespace gamemusic
