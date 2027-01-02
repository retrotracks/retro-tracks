// Consoles whose games hold no music files, only a program that plays notes (Game Boy, NES): the game is run for a
// moment without picture or sound, and what it does is watched. Which routine is called again and again and writes to
// the sound chip (the one that plays), which one tells it what to play, and in which register or place in memory the
// number of the song is handed over. Then every number is tried.
// Nothing here knows any one game: a machine (gb.cpp, nes.cpp) tells of calls, returns, reads and writes.
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace gamemusic {

// One value put into a register of the sound chip.
struct ChipWrite {
  uint64_t time;
  uint16_t where;
  uint8_t value;
};

constexpr int kRegisters = 8;  // as many as any of the processors has, one byte each

struct CallFrame {
  uint32_t function = 0;  // bank << 16 | address
  uint32_t stack = 0;     // where its return address lies
  int node = 0;
  bool jump = false;      // reached by a jump, not a call
  bool interrupt = false;
  uint64_t time = 0;
  uint8_t registers[kRegisters] = {};
  uint64_t mapper = 0;    // which part of the cartridge was where
  uint8_t given[kRegisters] = {};  // (68000: what was handed over on the stack)
};

// What a machine tells while it runs. One object, three looks at the same stretch of the game: who writes to the sound
// chip; what the player keeps in memory; who else writes there.
class Watch {
public:
  enum class Look { Sound, Memory, Callers, Data, Told };
  struct Node {
    uint32_t function;
    int parent;
    bool jump, interrupt, loud = false;  // loud: something under it writes to the sound chip
    uint64_t own = 0;                    // how often it does so itself
    std::vector<uint64_t> times;         // when it was called, from its first sound on
  };
  struct Caller {
    std::vector<CallFrame> frames;  // a few different calls
    int times = 0;
    uint32_t handed = 0;            // (Told: bytes put into the sound processor's memory)
    uint64_t first = 0, last = 0;
    bool holds = false;             // the player runs inside it
  };
  // times: how often it became something else. mates: which bytes of its four were written in one go with it, and what
  // they were: a game may put a mark beside the number of the song it wants.
  struct Place {
    int times = 0;
    uint64_t first = 0;
    int value = -1;
    uint8_t mates = 0, with[4] = {};
    // What was written somewhere else within a few steps of it, not nothing: "play it", say (Final Fantasy III's $7F42).
    struct Beside { uint16_t at; uint8_t value; };
    std::vector<Beside> beside;
  };

  Look look = Look::Sound;
  std::vector<CallFrame> stack;
  std::vector<Node> nodes{Node{0, -1, false, false}};
  uint32_t player = 0;                             // the function that plays
  // The same function may lie in many banks, once in each: which one stands for them all.
  std::function<uint32_t(uint32_t)> twin;
  uint64_t now = 0;
  uint8_t given[kRegisters] = {};  // of the call that is told next

  void enter(uint32_t function, uint32_t sp, bool interrupt, const uint8_t* registers, uint64_t mapper);
  void jump(uint32_t function, uint32_t sp, const uint8_t* registers, uint64_t mapper);
  void left(uint32_t sp);  // after a return: the stack lies at sp now
  void switched(uint32_t old, uint32_t sp);  // the program puts its stack elsewhere
  void sound();
  void told();  // Look::Told: the main processor puts something into the memory of the one that plays
  void fresh() { stack.clear(), away_.clear(), inside = 0; }  // (the machine was put to another moment)
  void read(uint16_t address) {
    if (look == Look::Memory && inside && written[address] != turn) kept[address] |= 1;
  }
  // Look::Data: what is read from the cartridge.
  std::vector<uint32_t> data;
  size_t most = 6000;  // of it
  bool wide = false;   // tell of a 68000's reads too (its tables are of another kind)
  void cartridge(uint32_t where) {
    if (look == Look::Data && data.size() < most) data.push_back(where);
  }
  void write(uint16_t address, uint8_t value) {
    if (look == Look::Sound || look == Look::Data) return;
    if (inside) written[address] = turn, kept[address] |= 2;
    else if (look == Look::Callers && (kept[address] & 1)) outside(address, value);
  }

  // Look::Memory: for every address, 1 = the player reads what was there before, 2 = it writes there.
  std::vector<uint8_t> kept = std::vector<uint8_t>(65536);
  std::vector<uint32_t> written = std::vector<uint32_t>(65536);
  uint32_t turn = 0;
  int inside = 0;  // how deep in the stack the player lies; 0 = it is not running
  std::vector<CallFrame> calls;  // of the player, the first few hundred
  // Look::Callers: who writes into the player's memory.
  std::unordered_map<uint32_t, Caller> callers;
  // Look::Told: how often every function was called, and how often of those from an interrupt.
  std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> often;
  bool counts = false;  // (the same in another look)
  // The longest time a function took until it returned (Look::Told and Look::Callers).
  std::unordered_map<uint32_t, uint64_t> lasted;
  std::unordered_map<uint16_t, Place> places;
  uint64_t few = 0;  // two writes at most this far apart belong together (0: nobody asks)

private:
  std::unordered_map<uint64_t, int> index_;
  struct Away { std::vector<CallFrame> stack; int inside; uint32_t sp, top; };
  std::vector<Away> away_;  // the stacks an interrupt left for one of its own
  int node(uint32_t function, int parent, bool jump, bool interrupt);
  void begun(const CallFrame& f);
  void outside(uint16_t address, uint8_t value);
  void trim();
  uint64_t goAt_ = ~uint64_t(0);  // the bytes written in one go: when, where, which
  uint16_t goBase_ = 0;
  uint8_t go_ = 0, goes_[4] = {};
  struct { uint64_t at = 0; uint16_t place = 0; uint8_t value = 0; bool any = false; } last_;  // the write before
};

// Some players take several questions for one song, a number for each of its voices: all are asked before the player's next turn.
struct ChipAsk {
  uint64_t number = 0;
  char way = 0;     // 0: as the recipe asks; '@': written to the place `at`; '^': the function `at` is called with it (its bytes: the registers, in the recipe's order); '!': written to the place before every turn of the player; '_': the function is called before every turn
  uint32_t at = 0;
};
using ChipLists = std::map<int, std::vector<ChipAsk>>;

// How a game's songs are asked for.
// Who presses the buttons (`hands`): nobody at all, ever. Many a game plays its whole title tune to the one who waits.
constexpr int kNobody = 255;

struct ChipRecipe {
  uint64_t warm = 0;        // run the game this long first
  uint32_t player = 0;      // called by hand when no interrupt does it
  uint64_t playerMapper = 0;
  uint8_t playerRegisters[kRegisters] = {};
  double every = 0;         // clocks between two calls; 0 = an interrupt does it
  bool still = false;       // without any interrupts: the rest of the game would only get in the way
  int paced = 0;            // `every` is this many of the timer's interrupts, and goes with it: a song may set a tempo of its own
  bool poke = false;        // the number is written to `where`, else handed to the function `where` in a register
  bool once = false;        // what was written is taken back after a moment (the game does so itself, outside the player)
  uint32_t where = 0;       // (0 = nothing is asked: the song begins at that moment by itself; `once` = and the game goes on)
  bool free() const { return !where && !poke && once; }
  // (Genesis) The function is asked right where the game itself calls it, a moment after `warm`: the registers and the stack
  // are as it needs them then, but for the number.
  static constexpr uint64_t kHere = uint64_t(1) << 58;
  bool here() const { return where && !poke && (mapper & kHere); }
  // (A place.) Something else has to stand somewhere else first: the place << 8, the value << 24. Zelda II has five lists of
  // songs, one for each kind of land; which one is meant is read there.
  static constexpr uint64_t kBeside = uint64_t(1) << 55;
  uint64_t mapper = 0;      // (of a place: which bytes of its four are written with it, bits; what they are: `registers`)
  uint8_t registers[kRegisters] = {};
  int quiet = -1;           // asking for this number first makes it silent
  int in = 0;               // the register; 8 and up: a pair of them holds the place of the song (8 = the first two)
  bool pal = false;         // on a European console (the Genesis says so in its mode; the Disk System: somebody sits beside the drive)
  int hands = 0;            // who presses the buttons meanwhile: 0 = Start and A in turn, else a row of buttons of its own
  int with = 0;             // this file of a disk is put into memory then, counted from 1: another stage's music
  bool loaded = false;      // the processor's flags stand as if the number had just been loaded: a 6502's functions look at them
  bool goes = false;        // the function belongs to the game's own course: nothing comes back from it, and it is stopped
  // The cartridge's pages stay as the recipe sets them for as long as one of its functions runs. A game remembers in memory which
  // pages are in, and its functions put those back: asked for before the game has done anything, they would put in the wrong ones.
  bool holds = false;
  // Its songs' lengths are exact. Until 29 December 2026 a song was measured in stretches of two seconds, each of which began
  // with a turn of the player's own: 121 turns where a NES has 120.2. What goes round was cut short by that much (chipRight).
  bool exact = true;
  // (Sega's 8-bit machines.) The picture's interrupt comes one line after the picture's last one, as in the console, and not with it.
  // A few games stand still without it (Spider-Man, Bartman); everything found before was found, and is played, the old way.
  // On a Game Boy: a machine truer in several small things (gb.cpp, late_), for games that stand still on the old one.
  bool late = false;
  std::shared_ptr<const ChipLists> lists;  // the numbers that stand for several questions (ChipSong::asks)
};

struct ChipSong {
  int number = 0;
  std::string asks;         // what the number stands for when it is not asked for itself: "14+27+3@90", see ChipAsk
  int after = -1;           // what to ask for before it, so that it begins; -1 = nothing
  bool music = false;
  bool notes = false;       // a few different ones: not one tone or a noise
  double seconds = 0;       // until it begins again or ends
  double loop = -1;         // where it goes on from then; -1 = it ends
  uint64_t print = 0;
};

// A console as the search needs it.
class ChipMachine {
public:
  virtual ~ChipMachine() = default;
  virtual void power() = 0;                        // switched on
  virtual void run(uint64_t until, Watch* watch) = 0;
  virtual uint64_t clock() const = 0;
  virtual double clocksASecond() const = 0;
  virtual double clocksAFrame() const = 0;
  virtual void keep(std::vector<uint8_t>& state) const = 0;
  virtual void back(const std::vector<uint8_t>& state) = 0;
  // Leaves what the game was doing (waiting between two pictures from now on; interrupts still come).
  virtual void rest() = 0;
  // From the next power() on: who presses the buttons, and which of a disk's files is put into memory at the first rest().
  virtual void sit(int hands, int with) { (void)hands, (void)with; }
  virtual int hands() const { return 0; }
  // Loading a value leaves its mark in the flags (6502): sets them, or with -1 only says whether that is so here.
  virtual bool flags(int value) { (void)value; return false; }
  struct Load { uint64_t from, to; };
  virtual std::vector<Load> loads() const { return {}; }      // when something was read from a disk, since power()
  virtual std::vector<int> present() const { return {}; }     // which of its files lie in memory now
  virtual std::vector<int> portions(bool all = false) const { return {}; }  // and which others there are (all: those as well)
  virtual std::pair<uint32_t, uint32_t> spot(int file) const { (void)file; return {0, 0}; }  // from where to where a file goes; 0: all that can be loaded to
  virtual bool resting() const = 0;
  // Runs until the game calls this function and stays right there, its return address taken off. False when it does not in time.
  virtual bool arrive(uint32_t function, uint64_t most) { (void)function, (void)most; return false; }
  virtual void whole(bool on) { (void)on; }        // write down everything that sounds, not only what the search looks at
  virtual void still(bool on) = 0;                 // no interrupts from now on (or again)
  virtual void hold(bool on) { (void)on; }         // the cartridge's pages stay as they are while a function is called (ChipRecipe::holds)
  virtual std::vector<double> chipTimers() const { return {}; }  // (the sound chip's own timers, those that run: clocks between two of their turns)
  virtual double pace() const { return 0; }        // clocks between two interrupts of the timer as the game has set it now; 0: none
  // Calls a function out of that rest; false when it did not come back in time.
  virtual bool call(uint32_t function, const uint8_t* registers, uint64_t mapper, uint64_t most) = 0;
  virtual void near(uint32_t player) { (void)player; }  // places of 16 bits are those around it (Atari ST)
  virtual int often() const { return 40; }  // an interrupt that comes more often than this in a picture's time plays recordings, not music
  virtual void poke(uint16_t address, uint8_t value) = 0;
  virtual uint8_t peek(uint16_t address) const = 0;
  virtual int registers() const = 0;               // how many of them may hold a number
  // Puts the place of a song into a pair of registers (in = 8 and up).
  virtual void place(uint8_t* registers, int in, int number) const { registers[(in - 7) * 2] = uint8_t(number >> 8), registers[(in - 7) * 2 + 1] = uint8_t(number); }
  // A recipe's register 11 is a place the number is written to, named by the last pair of registers (ask() in watch.cpp).
  virtual bool handsPlaces() const { return false; }
  // A sound program that is known by its code, whose songs are told by their place in the cartridge and are known by their
  // shape there: the function, and those places. (`in` is 8 then.) False: none.
  struct Stored { uint32_t function = 0, base = 0; std::vector<int> songs; };  // base: what A5 has to be (0: what it is)
  virtual bool stored(Stored& out) const { (void)out; return false; }
  // What the program is seen to hand to a function in this register or pair (or to write to this place, in = -1):
  // the constants right before its calls.
  virtual std::vector<int> handed(uint32_t where, int in) const = 0;
  // The same, with what the part of the cartridge that is always there hands to a function in another bank.
  virtual std::vector<int> named(uint32_t where, int in) const { return handed(where, in); }
  // The first bank that has the very same function at this address.
  virtual uint32_t twin(uint32_t function) const = 0;
  // The other banks with the same function: how the cartridge has to stand for each of them.
  virtual std::vector<uint64_t> twins(uint32_t function, uint64_t mapper) = 0;
  // The place in memory a function reads before anything else (a song's number may wait there), or -1. In the program's order.
  // Where the program itself calls a function, and what it hands over right there (a bit in `known` for each register it loads).
  // `from`: where the loading begins; `to`: behind the call.
  struct Site { uint32_t from, to, function; uint8_t known, registers[4]; };
  virtual std::vector<Site> sites() const { return {}; }
  virtual std::vector<uint32_t> callsOf(uint32_t function) const { (void)function; return {}; }  // whom it calls, read straight down to its end
  virtual bool breaks(uint32_t from, uint32_t to) const { (void)from, (void)to; return false; }  // does the program leave between them?
  virtual bool addressed() const { return false; }  // its games name a song by where it stands, voice by voice: see chipCalled
  virtual std::vector<int> asksAt(uint32_t function) const { return (void)function, std::vector<int>(); }
  virtual uint8_t cartridge(uint32_t where) const = 0;  // a byte of it, bank << 16 | address
  virtual bool farPlaces() const { return false; }  // lists hold places of four bytes: where, and in which bank
  virtual bool anywhere() const { return false; }  // every 8 KB of what the processor sees may be any part of the cartridge
  virtual bool wideTables() const { return false; }  // the higher byte first, and four of them for a place
  // A sound program that takes orders by the number of a song and has them all in a list of its own (Genesis: GEMS).
  struct Mailbox {
    uint32_t place = 0, list = 0;  // where orders are put (past 64 KB: no place of the main processor's); where the songs are listed
    std::vector<uint8_t> voices;   // of every song; 0 = there is none under this number
    uint32_t player = 0;           // called with every picture, the rest of the game standing still
  };
  virtual bool mailbox(Mailbox&) const { return false; }
  virtual bool tells() const { return false; }  // the processor watched puts things into the other one's memory
  virtual void heard(const ChipWrite& w) { (void)w; }  // takes over a write to the sound chip, as if it had just been made
  // Ways to begin before orders are taken (arcade boards): the lowest byte of the place orders are put. The next one: a number told
  // before each of them.
  virtual int openings() const { return 0; }
  virtual void opening(uint32_t place) { (void)place; }
  virtual void order(uint32_t place, int number) { (void)place, (void)number; }
  Watch* tracing = nullptr;                        // looks on while functions are called by hand
  Watch* tracingOther = nullptr;                   // the same for the processor that is not the one watched
  virtual bool lost() const = 0;                   // it ran into something that is no program
  virtual std::vector<ChipWrite>& writes() = 0;    // kept since the last clear
  uint32_t wild = 0;                               // reads of places where no song's data can lie, counted
  // The chip's registers as they stand, without starting a note.
  virtual std::vector<ChipWrite> standing() const = 0;
  // 0 = nothing; else a note begins: its channel (1 and up) << 16 | pitch.
  // A write to a sound chip (not to the cartridge's banks, nor what the search keeps for itself).
  virtual bool chip(const ChipWrite& w) const { return w.where >= 64 && w.where < 0x100; }
  virtual uint32_t note(const ChipWrite& write, uint8_t* registers) const = 0;
  virtual bool silent(const uint8_t* registers) const = 0;
  // How high a note is, in semitones from anywhere; below 0 = it has no pitch. `fine`: not only to the next semitone.
  virtual double height(uint32_t note, bool& fine) const = 0;
  // Its games double a voice a little out of tune, for a fuller sound, and play drums as slides on the tune's voices: each
  // voice is in tune with itself only, and many leaps say little.
  virtual bool detunes() const { return false; }
  virtual double breath() const { return hands() == kNobody ? 1.2 : 0.35; }  // seconds without a new note before a tune the game begins by itself
  virtual int loose() const { return 0; }  // 2: the program lies among everything else in memory; 1: its tones are too rough to tell what sings: see prune
  virtual std::vector<uint8_t> vgm(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop) const = 0;
};

std::unique_ptr<ChipMachine> gameBoy(std::shared_ptr<const std::vector<uint8_t>> rom, bool late = false);
std::unique_ptr<ChipMachine> famicom(std::shared_ptr<const std::vector<uint8_t>> rom, bool pal = false);
bool famicomPal(const std::vector<uint8_t>& rom);  // made for the European console, as its head says
// A Famicom Disk System disk, run by the Disk System's own BIOS (8 KB). turns: the disk is turned over when the game asks for
// it; recipes from before that was possible have side A in for ever.
std::unique_ptr<ChipMachine> famicomDisk(std::shared_ptr<const std::vector<uint8_t>> disk, const std::vector<uint8_t>& bios, bool turns = false);
// kind: 0 Master System, 1 Game Gear, 2 SG-1000 (sms.cpp).
std::unique_ptr<ChipMachine> segaMasterSystem(std::shared_ptr<const std::vector<uint8_t>> rom, int kind, bool pal = false, bool late = false);
// mode: 0 = which processor plays is found by listening, 1 = the 68000 is watched, 2 = the Z80; genesisMode(): which it is.
// 4 on top: a European console; 8: with a 32X.
std::unique_ptr<ChipMachine> genesis(std::shared_ptr<const std::vector<uint8_t>> rom, int mode = 0);  // genesis.cpp
int genesisMode(const ChipMachine& m);
std::string genesisTold(const ChipMachine& m);  // for the test tool: where its processors are
bool genesisPal(const std::vector<uint8_t>& rom);  // for a European console only: mode 4 (and 5, 6)
std::unique_ptr<ChipMachine> pcEngine(std::shared_ptr<const std::vector<uint8_t>> rom, bool super);  // pce.cpp; super: a SuperGrafx
std::unique_ptr<ChipMachine> msx(std::shared_ptr<const std::vector<uint8_t>> rom);  // msx.cpp
std::unique_ptr<ChipMachine> colecoVision(std::shared_ptr<const std::vector<uint8_t>> rom, const std::vector<uint8_t>& bios);  // coleco.cpp; bios: the console's own 8 KB
// Atari's and Commodore's machines, one line for each (atari.cpp): the file a cartridge or disk is shown as, the console's id,
// what its songs are called, and how many bytes a dumper put in front (`mark` says whether they are there).
struct HomeMachine {
  const char *file, *console, *codec;
  int head;
  const char* mark;
};
const HomeMachine* homeMachine(const std::string& file);  // null: none of them
std::unique_ptr<ChipMachine> homeMachineFor(const std::string& file, std::shared_ptr<const std::vector<uint8_t>> rom, int mode = 0);
std::unique_ptr<ChipMachine> atari2600(std::shared_ptr<const std::vector<uint8_t>> rom, bool pal);  // atari.cpp
std::unique_ptr<ChipMachine> atari7800(std::shared_ptr<const std::vector<uint8_t>> rom, bool pal);  // atari.cpp
std::unique_ptr<ChipMachine> atariLynx(std::shared_ptr<const std::vector<uint8_t>> rom);  // lynx.cpp
std::unique_ptr<ChipMachine> commodore64(std::shared_ptr<const std::vector<uint8_t>> file, bool usa, bool onward = false);  // commodore.cpp; a cassette or a cartridge
// What the machine itself has inside, handed over by its owner: BASIC, KERNAL, the letters.
std::array<std::vector<uint8_t>, 4>& commodoreRoms();
// The VIC-20's BASIC and KERNAL (8 KB each, the user's), and the machine with a cartridge's parts: "VIC20CRT", how many, and before each its place and its size, in pages.
std::array<std::vector<uint8_t>, 2>& vicRoms();
std::unique_ptr<ChipMachine> vic20(std::shared_ptr<const std::vector<uint8_t>> file, bool pal);  // vic20.cpp
// The Atari 5200's own program (2 KB, 5200.rom of the user's), and the machine.
std::vector<uint8_t>& atari5200Rom();
std::unique_ptr<ChipMachine> atari5200(std::shared_ptr<const std::vector<uint8_t>> rom);
// Atari's 8-bit computers: their operating systems (the XL's 16 KB, the 800's 10 KB; the user's), and the machine.
std::array<std::vector<uint8_t>, 2>& atariComputerRoms();
std::unique_ptr<ChipMachine> atari800(std::shared_ptr<const std::vector<uint8_t>> file, bool pal);
// Atari ST: its operating system (192 or 256 KB; the user's), and the machine with a disk in it.
std::vector<uint8_t>& atariStRom();
std::unique_ptr<ChipMachine> atariSt(std::shared_ptr<const std::vector<uint8_t>> disk, bool pal);
// Amiga: its Kickstart (256 or 512 KB; the user's), and the machine with a disk in it. Its songs are no .vgm files inside: paula_song.h.
std::vector<uint8_t>& amigaRom();
std::unique_ptr<ChipMachine> amiga500(std::shared_ptr<const std::vector<uint8_t>> disk, bool pal);
struct ChipFinds;
ChipFinds atariStRecordings(ChipMachine& m, const std::function<bool()>& more, const std::function<void(const std::string&)>& say);  // songs that are one long recording
std::unique_ptr<ChipMachine> virtualBoy(std::shared_ptr<const std::vector<uint8_t>> rom);  // vb.cpp
std::unique_ptr<ChipMachine> wonderSwan(std::shared_ptr<const std::vector<uint8_t>> rom);  // wswan.cpp
std::unique_ptr<ChipMachine> neoGeoPocket(std::shared_ptr<const std::vector<uint8_t>> rom, int mode = 0);  // ngp.cpp; mode: as for the Genesis
int neoGeoPocketMode(const ChipMachine& m);

// Looks for the songs; `say` gets a line now and then (for the test tool), `more` false = stop.
struct ChipFinds {
  std::vector<ChipRecipe> recipes;
  std::vector<std::vector<ChipSong>> songs;  // of each recipe
  std::vector<uint32_t> bare;                // functions that are asked for songs, though none is in memory (a disk's lie in its files)
  std::vector<uint32_t> players;             // what may be the player
  std::vector<uint32_t> refused;             // (function or place, and where the number goes) what answered, though only with one tune whatever it was asked for
  bool spare = false;                        // only a list of places in one long list of patterns: another player may know the songs themselves
};
// Takes out what is no song: numbers behind the end of the game's own list, lists that do not sing, the same tunes again.
// `kinds`: a letter for each list: p = proven by a table of the game's, l = looked up in one, its end not seen, e = all of it lay
// behind the end, d = did not sing (its best part may be left), t = the same tunes thinned out, k = sings, s = short.
void chipWeigh(ChipMachine& machine, const std::function<bool()>& more, const std::function<void(const std::string&)>& say, ChipFinds& finds, std::string* kinds = nullptr,
  const std::function<std::set<int>(const ChipRecipe&)>& asked = nullptr);  // asked: which of its numbers the game itself was seen to ask for
// The songs of a game whose sound program takes orders: all there are, without a search. Nothing: it has no such program.
ChipFinds chipNumbers(ChipMachine& machine, const std::function<bool()>& more, const std::function<void(const std::string&)>& say);  // (an arcade board's)
ChipFinds chipOrders(ChipMachine& machine, const std::function<bool()>& more, const std::function<void(const std::string&)>& say);
// The songs of a game whose main processor only tells the other one what to play: the function that does so is called.
ChipFinds chipTold(ChipMachine& machine, const std::function<bool()>& more, const std::function<void(const std::string&)>& say, const std::function<double()>& left = nullptr);
// `left`: how much of the time there is remains, 1 to 0.
// `barred`: functions and places not to ask (as in `refused`): they gave nothing but effects. {kItself}: only the tunes the game begins by itself.
inline constexpr uint32_t kItself = 0xFFFFFFFF;
ChipFinds chipSearch(ChipMachine& machine, const std::function<bool()>& more, const std::function<void(const std::string&)>& say, const std::function<double()>& left = nullptr,
  const std::vector<uint32_t>& barred = {});
// A disk's game: with whoever gets furthest at the buttons, and once more with every file that goes where its songs' data lies.
ChipFinds chipDisk(ChipMachine& machine, const std::function<bool()>& more, const std::function<void(const std::string&)>& say, const std::function<double()>& left = nullptr);
// Which numbers of a known way lie behind the end of the game's list: what they start is no song. `songs`: the numbers known, sounds too;
// `seen`: how many of the others are in a table of the game's whose end is known, and how many in one without.
struct ChipTables { int inside = 0, led = 0; std::vector<int> ends = {}; };  // ends: where each of them seems to end, sure or not
std::vector<int> chipBeyond(ChipMachine& machine, const ChipRecipe& recipe, const std::vector<int>& songs, const std::function<bool()>& more, const std::function<void(const std::string&)>& say, ChipTables* seen = nullptr);
// How long the song is and where it goes back to (fills in seconds and loop).
void chipMeasure(ChipMachine& machine, const ChipRecipe& recipe, ChipSong& song, const std::function<bool()>& more, double most = 420, std::vector<std::pair<double, uint32_t>>* told = nullptr);  // told: its notes
// The song as a VGM file; `seconds` and `loop` as found.
std::vector<uint8_t> chipSong(ChipMachine& machine, const ChipRecipe& recipe, const ChipSong& song);

// How long the timer's steps are while this song plays (0: there is none), and how many of them a recipe's `every` is.
double chipPace(ChipMachine& machine, const ChipRecipe& recipe, const ChipSong& song);

// The lengths of a song that was measured the old way (ChipRecipe::exact), put right.
void chipRight(const ChipRecipe& recipe, double clocksASecond, ChipSong& song);
// With the timer, or at every second, third... of its interrupts; 0: neither. (Some games change it a little all the time.)
inline int withTimer(double every, double pace) {
  const int times = pace > 0 ? int(every / pace + 0.5) : 0;
  return times >= 1 && times <= 16 && every > pace * (times - 0.05) && every < pace * (times + 0.05) ? times : 0;
}

// Some games say how loud a voice is only once, when the console is switched on (Arkista's Ring its triangle, The Chessmaster its
// pulses): in a song that begins with every voice silent it was missing. Where a song uses a voice without saying how loud it is,
// or says it late, it is as loud as it stood. before: how the chip stands, with the true loudness told once more as kStood | its
// register; standing: the same without those. use, loud: which voice (0-3) a write is a pitch or the loudness of, or -1.
constexpr int kStood = 0x2000;
std::vector<ChipWrite> asLoudAsItStood(const std::vector<ChipWrite>& before, const std::vector<ChipWrite>& played, uint64_t from, double second,
                                       std::vector<ChipWrite>& standing, int (*use)(int), int (*loud)(int));

// `memory` may put parts of the cartridge in before a write; true = the write itself is none of the chip's.
// `clockAt`: where the file's head names the chip's speed; `command`: how it calls a write to the chip.
std::vector<uint8_t> vgmOf(const std::vector<ChipWrite>& standing, const std::vector<ChipWrite>& writes, uint64_t from, uint64_t until, uint64_t loop, double clocks, int clockAt,
                           uint32_t chipClock, uint8_t command, const std::function<bool(const ChipWrite&, std::vector<uint8_t>&)>& memory);
bool chipRound(const std::vector<std::pair<double, uint32_t>>& notes, double& start, double& length);
// For a machine whose games have their tunes woven into their course (Atari 2600): the game is left to run, with this or that button
// pressed, and what sings is cut out of it.
ChipFinds chipOwnTunes(ChipMachine& m, const std::vector<std::pair<int, double>>& hands, const std::function<bool()>& more, const std::function<void(const std::string&)>& say);
bool chipRepeats(const std::vector<uint64_t>& row, size_t least, size_t& from, size_t& period);

} // namespace gamemusic
