// PlayStation 2 music kept as notes and instruments, played by our own copy of the console's sound chip. Two ways of
// keeping them are known: Square's ("BGM " songs and "WD" instruments: Kingdom Hearts, Final Fantasy X to XII), whose
// rules for loudness, place and echo were read from the driver on the Kingdom Hearts disc, and Sony's own ("SCEI"
// sequences and banks, used by many Japanese games). What is known of both formats owes much to VGMTrans.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace gamemusic {

struct Ps2Score;  // the notes of one song and the instruments that play them

// `circle`: Kingdom Hearts II's way of sharing a sound between the two sides.
std::shared_ptr<Ps2Score> squareScore(const std::vector<uint8_t>& song, std::vector<uint8_t> bank, bool circle = false);
// The same on the GameCube (Final Fantasy Crystal Chronicles): numbers with their high byte first, sounds in Nintendo's 4-bit form.
bool squareCube(const uint8_t* head);  // 16 bytes of a song: is it one of these?
std::shared_ptr<Ps2Score> squareCubeScore(std::vector<uint8_t> song, std::vector<uint8_t> bank);
// `index`: which of the sequences in the file.
std::shared_ptr<Ps2Score> sonyScore(const std::vector<uint8_t>& sequence, int index, const std::vector<uint8_t>& head, std::vector<uint8_t> body);
int sonySequences(const std::vector<uint8_t>& sequence);
// Sony America's "989snd" music banks. `index`: which song << 12 | one of the game's 16 settings (or 16: how exciting
// it is) << 7 | what it stands at.
int nineSongs(const uint8_t* head, size_t size);  // 0: not such a bank (64 bytes are enough)
std::shared_ptr<Ps2Score> nineScore(const std::vector<uint8_t>& bank, int index);
std::vector<int> nineVariants(const std::vector<uint8_t>& bank, int song);  // those that sound different
// PlayStation 1: Sony's songs ("SEQ", or several in a "SEP") and their instruments ("VAB": a head and a body of sounds).
struct VabHead {
  int64_t size = 0, body = 0;  // of the head, and of the sounds
  int programs = 0, sounds = 0;
  std::vector<uint32_t> starts;  // where each sound begins in the body
};
bool vabHead(const std::vector<uint8_t>& head, VabHead& said);  // (32 bytes are enough to learn how long the head is)
bool sshdHead(const std::vector<uint8_t>& head, VabHead& said);  // the same for the banks of "SSsq" songs
int seqSongs(const std::vector<uint8_t>& song);      // 0: no such file
int64_t seqSize(const std::vector<uint8_t>& song);   // how much of it is the song, 0: it is none
std::shared_ptr<Ps2Score> seqScore(const std::vector<uint8_t>& song, int index, const std::vector<uint8_t>& head, std::vector<uint8_t> body);
// Resident Evil 3 squeezes Sony's: a bank's head with only the programs it has (16 bytes before it: how long the sounds are,
// the head, where the sounds' places stand in it, how many tones a program may have), and songs with a shorter head. Both are
// made into Sony's own here; empty when they are none.
std::vector<uint8_t> squeezedHead(const std::vector<uint8_t>& head);
std::vector<uint8_t> squeezedSong(const std::vector<uint8_t>& song);
// Dino Crisis: banks that begin with "Gian" and say where in the sound memory each sound is (`address`: where the bank's
// sounds are put, `body`: how long they are), and songs whose events say whether a wait follows.
std::vector<uint8_t> gianHead(const std::vector<uint8_t>& head, uint32_t address, uint32_t body);
std::vector<uint8_t> gianSong(const std::vector<uint8_t>& song);
// Parasite Eve II: a bank of its own ("hMPK", which also says how long the song and the sounds behind it are) and a MIDI file
// with a track for each instrument.
bool hmpkHead(const std::vector<uint8_t>& head, uint32_t& headSize, uint32_t& song, uint32_t& body);
std::shared_ptr<Ps2Score> hmpkScore(const std::vector<uint8_t>& song, const std::vector<uint8_t>& head, std::vector<uint8_t> body);
// A song of Konami's ("KDT1") with several of Sony's banks: `slot` 0 or 1 is the bank the song asks for; one that comes later
// takes the place of the programs it has.
struct VabPart { int slot = 0; std::vector<uint8_t> head, body; };
std::shared_ptr<Ps2Score> layeredScore(const std::vector<uint8_t>& song, std::vector<VabPart> parts);
// PlayStation 1, Metal Gear Solid: a file of songs, and tables of sounds with the sounds behind them.
struct GearTable { int first = 0, count = 0; uint32_t address = 0, size = 0; size_t at = 0; };
bool gearTable(const std::vector<uint8_t>& table, GearTable& said);
int gearSongs(const std::vector<uint8_t>& songs);
std::shared_ptr<Ps2Score> gearScore(const std::vector<uint8_t>& songs, int index, const std::vector<std::vector<uint8_t>>& tables);
// PlayStation 1, Threads of Fate: a pack of instruments and a song; its sounds are the file before it.
std::vector<uint32_t> hosaSounds(const std::vector<uint8_t>& pack);  // where each begins in that file (empty: no such pack)
std::shared_ptr<Ps2Score> hosaScore(const std::vector<uint8_t>& pack, std::vector<uint8_t> body, size_t* used = nullptr);
// PlayStation 1, Crash Team Racing: one file with a head, banks of sounds and song files (places from the file's beginning).
struct HowlHead { size_t size = 0; std::vector<uint32_t> lengths, banks, songs; };
bool howlHead(const std::vector<uint8_t>& head, HowlHead& said);  // (40 bytes are enough to learn how long it is)
std::vector<int> howlBank(const HowlHead& head, const std::vector<uint8_t>& bank, uint32_t& size);  // its sounds, and how long it is
struct HowlSong { std::vector<int> sounds; std::vector<size_t> songs; };
HowlSong howlSong(const std::vector<uint8_t>& file);
std::shared_ptr<Ps2Score> howlScore(const std::vector<uint8_t>& head, const std::vector<uint8_t>& file, int index, const std::vector<std::vector<uint8_t>>& banks, uint64_t* print = nullptr);
// Crystal Dynamics' (Soul Reaver on the PlayStation, and with ordinary sounds on the Dreamcast): a bank of instruments and
// songs (64 bytes are enough for the head; `size`: with its lists, without the songs), and its sounds.
struct CrystalHead { uint32_t start = 0, programs = 0, tones = 0, sounds = 0, songs = 0, labels = 0, echo = 0, depth = 0; size_t size = 0; };
std::vector<uint8_t> crystalOpened(const std::vector<uint8_t>& bank);  // (as it is when it is not packed)
bool crystalHead(const std::vector<uint8_t>& bank, CrystalHead& said);
std::shared_ptr<Ps2Score> crystalScore(const std::vector<uint8_t>& bank, const std::vector<uint8_t>& sounds, int index, bool plain, uint64_t* print = nullptr);
// PlayStation 1, HeartBeat's own (Dragon Quest VII): a song's head (60 bytes), its banks, the song.
struct HeartHead {
  struct Bank { int number = 0xFFFF; int64_t at = 0; uint32_t sounds = 0, tones = 0; };  // (at: behind the head's beginning)
  uint32_t song = 0;
  int number = 0, volume = 127;
  bool effect = false;
  Bank banks[4];
  int64_t size = 0;
};
struct HeartBank { int slot = 0; std::vector<uint8_t> tones, sounds; };
bool heartHead(const uint8_t* data, HeartHead& said);
bool heartTones(const std::vector<uint8_t>& tones);
std::shared_ptr<Ps2Score> heartScore(const std::vector<uint8_t>& song, int volume, const std::vector<HeartBank>& banks);
// PlayStation 1, Square's own ("AKAO"): 1, 3, 5 = a song (3 and 5: older kinds), 2, 4 = a collection of sounds (4: the
// older kind), 0 = neither (96 bytes are enough).
int akaoKind(const std::vector<uint8_t>& data);
int64_t akaoSize(const std::vector<uint8_t>& data);
int akaoNumber(const std::vector<uint8_t>& data);
int akaoSounds(const std::vector<uint8_t>& song);  // the number of the collection a song asks for
int64_t akaoEffects(const std::vector<uint8_t>& data);  // how long a list of the game's sound effects is (0: it is none)
bool akaoStrikes(const std::vector<uint8_t>& song, uint32_t& orders);  // a song that sets off some of them
void akaoRange(const std::vector<uint8_t>& sounds, int& first, int& count);  // the numbers of the sounds in it
std::shared_ptr<Ps2Score> akaoScore(const std::vector<uint8_t>& song, const std::vector<std::vector<uint8_t>>& collections);
// Its other driver's ("smds": Final Fantasy Tactics, Xenogears): how long a song is (0: it is none; 128 bytes are enough),
// its title, the numbers of the banks it plays with, and what number a bank ("wds ", "dwds"; 48 bytes) has.
int64_t smdsSize(const std::vector<uint8_t>& song);
std::string smdsTitle(const std::vector<uint8_t>& song);
std::vector<int> smdsBanks(const std::vector<uint8_t>& song);
bool wdsHead(const std::vector<uint8_t>& bank, int& number, int64_t& size);
std::shared_ptr<Ps2Score> smdsScore(const std::vector<uint8_t>& song, const std::vector<std::vector<uint8_t>>& banks);
// PlayStation 1, tri-Ace's own (Star Ocean: The Second Story, Valkyrie Profile): how long a squeezed song is (0: it is none;
// 24 bytes are enough), the song itself, its number, how long a bank of instruments is (0: it is none; 12 bytes are enough).
int64_t aceSize(const std::vector<uint8_t>& packed);
std::vector<uint8_t> aceOpened(const std::vector<uint8_t>& packed);
int aceNumber(const std::vector<uint8_t>& song);
int64_t aceBankSize(const std::vector<uint8_t>& bank);
std::shared_ptr<Ps2Score> aceScore(const std::vector<uint8_t>& packed, const std::vector<std::vector<uint8_t>>& banks);
// How well instruments and notes belong together: the share of the notes that have an instrument, and the share of the
// instruments that are played at all.
void scoreFit(const Ps2Score& score, double& played, double& used);

class Ps2Player {
public:
  static constexpr int kRate = 48000;
  Ps2Player(std::shared_ptr<Ps2Score> score, int loops, double fadeSeconds);
  ~Ps2Player();
  bool ok() const;
  int render(int16_t* stereo, int frames);
  void seek(int64_t sample);
  int64_t position() const;
  void measure(int64_t& length, int64_t& loopStart, int64_t& loopEnd);
  // How many notes have an instrument that plays them, and how many do not.
  void notes(int& found, int& missing) const;

private:
  struct State;
  std::unique_ptr<State> state_;
};

} // namespace gamemusic
