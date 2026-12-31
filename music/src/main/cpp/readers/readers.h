// Retro Tracks's own readers, added to emufii's gamemusic library: the disc and cartridge formats it does not know.
#pragma once

#include "../gamemusic/ps2_music.h"
#include "../gamemusic/internal.h"

#include <atomic>
#include <list>
#include <map>

namespace gamemusic {

// Seconds of work done by this thread: a limit in these gives the same songs on a busy machine as on an idle one.
double worked();

inline uint64_t be64(const uint8_t* p) { return uint64_t(be32(p)) << 32 | be32(p + 4); }
inline uint16_t be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }

// Fixed-size blocks decoded on demand, the last few kept.
class BlockSource : public Source {
public:
  BlockSource(int64_t size, uint32_t block, size_t keep = 4) : size_(size), block_(block), keep_(keep) {}
  int64_t size() const override { return size_; }
  bool read(int64_t offset, void* destination, size_t length) override;

protected:
  // Fills a whole block (the last one may hold less of use; the rest stays zero).
  virtual bool load(int64_t number, uint8_t* out) = 0;
  int64_t size_;
  uint32_t block_;

private:
  size_t keep_;
  std::mutex mutex_;
  std::list<std::pair<int64_t, std::vector<uint8_t>>> kept_;
};

std::string lowerCase(std::string text);
bool hasSuffix(const std::string& text, const char* suffix);
std::string extensionOf(const std::string& path);  // lower case, no dot
// Where the made-up part of a name begins: "DATA.BND/@000000670464-2225352.at3" is a place in DATA.BND, ".../@chip~...",
// "/@song~", "/@score~" and "/@join~" are songs this app worked out. (A folder of the game may begin with @ as well.)
size_t madeUp(const std::string& path, bool first = false);

// Where a zip's check points are kept between runs; empty = nowhere.
void setCacheFolder(const std::string& path);
std::string cacheFolder();

// --- GameCube / Wii disc packings --------------------------------------------------------------------------------
// The plain disc inside WBFS, GameCube CISO and GCZ, or null.
std::shared_ptr<Source> openNintendoPacked(const std::shared_ptr<Source>& image);
// RVZ and WIA: a Wii disc's game partition is kept decrypted in them.
std::unique_ptr<Container> openWia(const std::shared_ptr<Source>& image);
// The files of an already decrypted Wii partition.
std::unique_ptr<Container> wiiFiles(const std::shared_ptr<Source>& partition);

// --- Others ------------------------------------------------------------------------------------------------------
std::unique_ptr<Container> openXboxDisc(const std::shared_ptr<Source>& image);
std::unique_ptr<Container> openStfs(const std::shared_ptr<Source>& image, const std::string& path);
// Peanuts / Banana Native's .nup game files (readers/switch.cpp).
std::unique_ptr<Container> openNup(const std::shared_ptr<Source>& image);
std::unique_ptr<Container> openSwitch(const std::shared_ptr<Source>& image, const std::string& path = {});
// A Switch game's update and DLC kept in files of their own, read with it when [game] is opened (none: forgotten).
void setSwitchCompanions(const std::string& game, const std::vector<std::string>& files);
// A PS3 disc still locked, with its key file (.dkey) next to it.
std::unique_ptr<Container> openPs3Disc(const std::shared_ptr<Source>& image, const std::string& path);
std::unique_ptr<Container> openNcch(const std::shared_ptr<Source>& image, int64_t at);
// Azahar's compressed 3DS files.
std::shared_ptr<Source> openZ3ds(const std::shared_ptr<Source>& image);

// Switch keys out of the player's own prod.keys / title.keys text.
void setSwitchKeys(const std::string& text);
// The Famicom Disk System's BIOS (disksys.rom, 8 KB) or the ColecoVision's (as much): their games are run with it.
void setFdsBios(const std::string& bytes);
// Looks for the Wii common key anywhere in those bytes (an emulator's own library carries it).
bool findWiiKey(const uint8_t* data, size_t size);

// A folder of files, read as they lie.
std::unique_ptr<Container> openFolder(const std::string& path);
// cue / gdi sheets with their track files next to them.
std::unique_ptr<Container> openSheet(const std::string& path);
std::unique_ptr<Container> openDiscJuggler(std::shared_ptr<Source> image);  // (a Dreamcast disc as .cdi; null when it is none)
// The same from a sheet's text, its track files found by [fileNamed] (a zip holding the sheet and its tracks).
using TrackFiles = std::function<std::shared_ptr<Source>(const std::string& name)>;
std::unique_ptr<Container> openSheetText(const std::string& kind, const std::string& text, const TrackFiles& fileNamed);

// --- Zip ---------------------------------------------------------------------------------------------------------
struct ZipEntry {
  std::string name;
  int64_t offset = 0;  // of the local header
  int64_t packed = 0, size = 0;
  uint32_t crc = 0;
  int method = 0;
};
bool zipEntries(Source& image, std::vector<ZipEntry>& entries);
// One file inside a zip, readable anywhere without unpacking it first.
std::shared_ptr<Source> openZipEntry(const std::shared_ptr<Source>& image, const ZipEntry& entry, const std::string& id);
// The first `want` bytes of something deflated that lies at `at`; fewer when it ends before.
std::vector<uint8_t> inflated(Source& packed, int64_t at, int64_t size, size_t want);
std::unique_ptr<Container> openZipFiles(const std::shared_ptr<Source>& image, const std::string& id, const char* format = "Zip");

// The same files, and those inside the archives among them (AFS, CPK, CVM, Wwise packages).
// Sound files lying unlisted inside a bigger file, found by how they begin: their names, for Container::find. Null `more`
// stops nothing; it hears how many bytes have been looked through and returns false to stop.
// With `raw`, PlayStation sound without a header is looked for on the same walk. `from` / `to`: only that part.
class PsFinder;
class NoteFinder;
std::vector<std::string> carve(Container& container, const Entry& entry, const std::function<bool(int64_t bytes)>& more, PsFinder* raw = nullptr, int64_t from = 0, int64_t to = -1, NoteFinder* notes = nullptr);
// The part of Super Smash Bros. Ultimate's data.arc that holds its songs (false: not such an archive).
bool arcStreamRange(Container& container, const Entry& entry, int64_t& from, int64_t& to);

// PlayStation 2 songs kept as notes, found on that walk too (notes.cpp).
class NoteFinder {
public:
  void look(const std::string& file, int64_t at, const uint8_t* h);  // 64 bytes, on every 16th
  void tracks(Container& disc, std::vector<Track>& tracks);          // once everything was walked
  bool covers(const std::string& file, int64_t from, int64_t to) const;  // part of an instrument bank
private:
  struct Block {
    std::string file;
    int64_t at = 0, size = 0;
    char kind = 'q';  // q: Square's, s: Sony's
    int number = 0;
    int64_t bank = 0;  // of a song: its bank's number
    int64_t more = 0, sounds = 0;
    Block(std::string f, int64_t a, int64_t s, char k, int n, int64_t b) : file(std::move(f)), at(a), size(s), kind(k), number(n), bank(b), more(b) {}
  };
  std::vector<Block> songs_, banks_;
  int number_ = 0;
};
std::shared_ptr<Ps2Score> foundScore(Container& disc, const std::string& file, const std::string& said);
// PlayStation 1 songs kept as notes, anywhere on the disc (psx.cpp), and what such a song is called.
bool psxDisc(Container& disc);
std::vector<uint8_t> squareUnpacked(const std::vector<uint8_t>& packed);
// (`instruments`: where on the disc Square's sets of instruments lie, which are no sounds of their own.)
void psxSongs(Container& disc, std::vector<Track>& tracks, std::vector<std::pair<int64_t, int64_t>>* instruments = nullptr);
bool crystalFile(Container& container, const Entry& entry, std::vector<Track>& tracks);  // (Soul Reaver on the Dreamcast)
std::string psxTitle(Container& disc, const std::string& said, const std::string& number);

std::unique_ptr<Container> withArchives(std::unique_ptr<Container> base);

// Harmonix's games (harmonix.cpp): the files an archive's list (.hdr) names, each in one of its parts (.ark); songs
// (.mogg) unlocked with the player's key file; the names and the mix of each song from the game's song lists.
struct HarmonixFile {
  std::string path, part;
  int64_t offset = 0, size = 0;
};
bool harmonixArchive(const std::vector<uint8_t>& hdr, const std::string& hdrPath, std::vector<HarmonixFile>& files);
std::shared_ptr<Source> openMogg(const std::shared_ptr<Source>& file);  // null when it cannot be unlocked
// Rock Band's PlayStation 2 songs: the VGS carried inside a .pss video stream; null when it holds none. Listed with
// ".vgs" added to the .pss's name.
std::shared_ptr<Source> openPss(const std::shared_ptr<Source>& file);
// The sound of a CRI Sofdec film (.sfd), an .adx; null when it has none. Named "<film>/@film~sound.adx".
std::shared_ptr<Source> openFilm(const std::shared_ptr<Source>& file);
void setHarmonixKeys(const std::string& text);
bool harmonixKeysKnown();
bool harmonixSong(Container& container, const std::string& path, std::string& name, std::string& artist);
// What each channel of a song of many gives the left and the right: false for one or two channels.
bool harmonixMix(Container& container, const std::string& path, int channels, std::vector<float>& left, std::vector<float>& right);

// --- Cartridges whose music is a program (chips.cpp) ------------------------------------------------------------------
// kind: what its file's name says it is ("sms", "gg" …), for cartridges without a head of their own.
bool stDisk(Source& image, const std::string& kind);
std::unique_ptr<Container> openAtariStDisks(std::vector<std::pair<std::string, std::shared_ptr<Source>>> disks);  // one game's, with their names
std::unique_ptr<Container> openAtariSt(const std::shared_ptr<Source>& image, const std::string& kind);
bool vicPart(const std::string& kind);  // the ending of a VIC-20 cartridge's file: "60", "a0"
std::unique_ptr<Container> openVic20(std::vector<std::pair<std::string, std::shared_ptr<Source>>> parts);
std::unique_ptr<Container> openCartridge(const std::shared_ptr<Source>& image, const std::string& kind = "");
bool chipSongPath(const std::string& path);
// A Game Boy Advance song played by its own game, from a file openChipSong gave.
struct GbaSongPlayer;
std::unique_ptr<GbaSongPlayer> openGbaSong(const std::shared_ptr<Source>& file);
std::shared_ptr<Source> openChipSong(const std::shared_ptr<Source>& rom, const std::string& path, const std::string& game);
void chipTracks(Container& container, const Entry& entry, std::vector<Track>& tracks);
std::string chipWay(const std::string& path, std::string& song);
bool followChips(Container& container, const std::string& way, std::vector<Track>& tracks);

// --- Music kept without its game (keep.cpp) --------------------------------------------------------------------------
std::unique_ptr<Container> openKept(const std::shared_ptr<Source>& file);
// What the app wrote into the file about it.
std::string keptAbout(Container& kept);
// Writes what `tracks` (file, subsong and play count) need into the file `to`. How many of them sound from it as they do
// from the game; -1 = stopped (`step` said false), -2 = it could not be written.
int keepMusic(const std::shared_ptr<Container>& game, const std::vector<Track>& tracks, const std::string& about, const std::string& to, const std::function<bool(int done, int total)>& step);

// --- Sound without a header ----------------------------------------------------------------------------------------
// A piece of a file that is plain sound, with everything a player must be told about it. Its name says it all
// ("STREAMS.WAV/@000000345088-1288~s48000x2i2.genh"), so a song kept in a list is found again without another search.
// Konami's streams cut into blocks (blocks.cpp): the length of the stream that begins here (0 = none) and how its name
// ends; a name of that shape; the sound in it.
int64_t blockedLength(Source& file, int64_t at, const uint8_t* head, const char*& kind);
bool isBlocked(const std::string& path);
std::shared_ptr<Source> openBlocked(const std::shared_ptr<Source>& file, int64_t at, int64_t size);

struct RawSound {
  int64_t offset = 0, size = 0;  // in the file, everything skipped included
  char codec = 'p';              // p = PlayStation ADPCM, s = 16-bit samples, b = the same, high byte first, e = 8-bit samples, d = Nintendo DSP ADPCM,
                                 // w = a backing and a voice woven in 16-bit samples, played mixed (see raw.cpp),
                                 // a = Dreamcast ADPCM (block 0 with two channels: a nibble each); y and t = as a and s, the
                                 // right side in a file of its own beside this one (rightSide); f = the sound of Sega's
                                 // FILM, a file of its own (filmSound); g = b, going on in the files beside this one
                                 // that end in the next numbers (openParts); j = s, going on in those that end in the next
                                 // letters; v = the Nintendo 64's packed samples (coefAt: where their code book is);
                                 // q = the sound of Square's films on the PlayStation (block 0: at 48,000 Hz);
                                 // h = d, the channels' last turn only as long as what is left (Keen Games);
                                 // m = 8-bit samples as the Sega CD's sound chip takes them: a sign and a size;
                                 // u = the same out of Digital Pictures' films (block: the voice's number, period: its samples)
  int rate = 44100, channels = 1;
  int block = 0;                 // bytes of one channel before the next one's turn
  int64_t period = 0, skip = 0;  // of every `period` bytes the first `skip` are something else
  int64_t loopStart = -1, loopEnd = 0;  // in samples
  int64_t count = 0;             // samples, when known to be fewer than would fit
  bool guessed = false;          // its speed is a guess (the player may be told a better one)
  bool lips = false;             // begins with the speaker's lip movements ("LIP " and their length): skipped when opened
  int64_t coefAt = -1;           // DSP: where in the file the first channel's 16 coefficients are (high byte first),
  int coefStep = 0;              // and how far apart the channels' are (at most 4 channels)
  int64_t samples() const;
};
std::string rawName(const std::string& file, const RawSound& sound);
bool rawFrom(const std::string& name, RawSound& sound);  // the part after "/@"
// GameCube games' own kinds of sound file that vgmstream does not know (Konami's strbgm.bin): their songs added. False:
// not one of them.
bool gameCubeStreams(Container& disc, const Entry& entry, std::vector<Track>& tracks);
// A Dreamcast game's stream without a header, as the sound chip takes it (dreamcast.cpp). False: not one.
bool dreamcastStreams(Container& disc, const Entry& entry, std::vector<Track>& tracks);
bool dreamcastPlain(Container& disc, const Entry& entry, std::vector<Track>& tracks);  // the second look at a disc that gave hardly anything
bool isDreamcast(Container& container);
// The same for the Saturn; and the ending a file there should have, when its name does not say what it is ("aiff").
bool saturnStreams(Container& disc, const Entry& entry, std::vector<Track>& tracks);
bool isSegaCd(Container& container);  // segacd.cpp
// The same for the Sega CD: samples as its own sound chip takes them. False: not such a file.
bool segaCdStreams(Container& disc, const Entry& entry, std::vector<Track>& tracks);
bool chipHead(Container& disc, const Entry& entry, std::vector<Track>& tracks);
bool packetFilm(Container& disc, const Entry& entry, std::vector<Track>& tracks);  // (Digital Pictures' films)
std::shared_ptr<Source> openPacketFilm(const std::shared_ptr<Source>& file, const RawSound& sound);
int chipSpeed(const std::string& path);
void segaCdProbe(Container& disc, const std::function<void(const std::string&)>& say);
const char* saturnDisguise(Container& disc, const Entry& entry);
// A song in several files, from the first of them on.
std::shared_ptr<Source> openParts(Container& disc, const std::string& path, const RawSound& sound);
// A film of Sega's with nothing but sound in it.
bool filmSound(Source& file, RawSound& sound);
std::string titled(std::string name, bool side = false);  // a file's name as a title (`side`: without the L of a left side)
std::string rightSide(const std::string& path);  // "BGM01L.P16" -> "BGM01R.P16"; empty: not a left side
// Pieces of one file played one after the other (a song kept as beginning, middle and end): PlayStation sound only, all
// of them shaped like the first.
std::string joinedName(const std::string& file, const std::vector<RawSound>& pieces);
bool joinedFrom(const std::string& name, std::vector<RawSound>& pieces);
std::shared_ptr<Source> openJoined(const std::shared_ptr<Source>& file, const std::vector<RawSound>& pieces);
// The same sound with a header in front that vgmstream reads (GENH).
// (`right`: the other side's file, for the codecs y and t.)
std::shared_ptr<Source> openRaw(const std::shared_ptr<Source>& file, const RawSound& sound, const std::shared_ptr<Source>& right = nullptr);
// A track of it, ready for the list.
Track rawTrack(const std::string& file, const RawSound& sound, const std::string& title);
Track joinedTrack(const std::string& file, const std::vector<RawSound>& pieces, const std::string& title);
// PlayStation 2 games whose own lists were worked out: adds every stream they name. False: none of those.
// `engine` hears which.
bool ps2Named(Container& disc, std::vector<Track>& tracks, std::string* engine = nullptr);
// Koei's streams, songs with a head each: those of a file that begins with one or with a table of them (false: it does not);
// those whose heads lie at the places given (false: they do not); and those among sounds found without a header, which are
// taken out of the list.
bool koeiStreams(Container& disc, const Entry& entry, std::vector<Track>& tracks);
bool koeiAt(Container& disc, const std::string& path, const std::vector<int64_t>& heads, std::vector<Track>& tracks);
struct PsFound;
void koeiLying(Container& disc, std::vector<PsFound>& found, std::vector<Track>& tracks);
// Songs kept as notes and instruments: the ones in files of their own, a track for one, and the song behind a path.
void ps2Scores(Container& disc, std::vector<Track>& tracks);
// A Saturn disc's songs for Sega's sound driver (album.cpp, saturn_music.cpp).
void addSaturn(Container& disc, std::vector<Track>& tracks);
void scoreTrack(const std::string& path, const std::shared_ptr<Ps2Score>& score, const std::string& title, std::vector<Track>& tracks);
std::shared_ptr<Ps2Score> openScore(Container& disc, const std::string& path);
// Electronic Arts: what a .big / .viv holds; and music in pieces: the songs of a list (.mpf, .map, .msb), each with the
// places of its pieces in the file that holds them. "<list>/@song~<n>.eapieces" is such a song for Container::find.
struct EaPiece {
  int64_t offset = 0, size = 0;
  double seconds = 0;  // 0: the list does not say
};
struct EaSong {
  std::string file;  // where the pieces are
  std::vector<EaPiece> pieces;
};
void addBig(Source& file, const std::string& path, std::vector<Entry>& inside);
// lists.cpp: a .BIG of `size` bytes with its list in a .FAT beside it; Rockstar San Diego's .DAT.
void addFat(Source& list, int64_t size, const std::string& path, std::vector<Entry>& inside);
void addNamedFat(Source& list, int64_t size, const std::string& path, std::vector<Entry>& inside);
void addVagWad(Source& list, int64_t size, const std::string& path, std::vector<Entry>& inside);
void addDave(Source& file, const std::string& path, std::vector<Entry>& inside);
// (Also of a .mus by itself: its pieces as they lie.)
std::vector<EaSong> eaSongs(Container& container, const std::string& list);
// The pieces that follow each other from `at` on; where the last one ends, 0 when none begins there.
struct EaWalk {
  std::vector<EaPiece> pieces;
  int channels = 0;  // of the first
};
int64_t eaWalk(Source& file, int64_t at, int64_t end, EaWalk& walk, size_t most = 5000);
bool eaList(const std::string& path);
// The whole disc as a file: "@disc" (for games that keep their data outside the list of files).
inline const char* const kWholeDisc = "@disc";
// A PlayStation 1 song kept as notes: v Sony's, h its later kind, k Square's, t Konami's with several banks, c Sony's as Resident Evil 3 squeezes it, d as Dino Crisis has it, e Parasite Eve II's, w Sony's, packed (Wild Arms), m Metal Gear Solid's, b HeartBeat's, o Threads of Fate's, r Crash Team Racing's.
inline bool psxNotes(const std::string& path) {
  const size_t at = path.find("/@score~notes~");
  return at != std::string::npos && at + 14 < path.size() && std::string("vhktbcdewmxyorl").find(path[at + 14]) != std::string::npos;
}

// --- Discs of tracks -----------------------------------------------------------------------------------------------
struct DiscTrack {
  int number = 0;
  bool audio = false;
  int sector = 2352;               // bytes of each sector in `bytes`
  int64_t lba = 0;                 // where the track starts on the disc
  std::shared_ptr<Source> bytes;   // the track's sectors, one after the other; audio little-endian
};
std::unique_ptr<Container> openTracks(const char* format, std::vector<DiscTrack> tracks, bool gdrom);

// Anything: a file or folder by its path. `why` says in one word what went wrong when the answer is null.
std::unique_ptr<Container> openAnything(const std::string& path, std::string& why);

} // namespace gamemusic
