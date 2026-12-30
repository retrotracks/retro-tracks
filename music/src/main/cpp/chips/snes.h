// The Super Nintendo without picture or sound: its processor and the sound chip's own one, run only to see which notes a
// game plays. A song is kept as an SPC file: the sound chip's memory at the moment the song begins.
#pragma once

#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace gamemusic {

// A note that begins: which voice, how high (in semitones), which sample.
struct SnesNote {
  uint64_t time;
  uint8_t voice, pitch, sample, loud;
};

// A function the game called, under which something was told to the sound chip.
struct SnesCall {
  uint32_t function = 0;  // bank << 16 | address
  uint64_t time = 0;      // when it was entered
  int parent = -1;        // the call it lies in, when that is one of these too
  bool interrupt = false;
  uint16_t a = 0, x = 0, y = 0;
  uint32_t told = 0;      // how many different values reached the chip under it
};

// Where the cartridge's own description stands (0x7FC0, 0xFFC0 or 0x40FFC0, without what a copier put in front); -1 when
// this is no Super Nintendo game. `sure`: how well it fits (about 10 and more is certain).
int64_t snesHeader(const uint8_t* rom, size_t size, int* sure = nullptr);
inline size_t snesCopier(size_t size) { return size % 0x8000 == 0x200 ? 0x200 : 0; }

class SnesMachine {
public:
  explicit SnesMachine(std::shared_ptr<const std::vector<uint8_t>> rom);
  ~SnesMachine();
  bool ok() const;                                 // it is a cartridge this machine can run
  std::string title() const;
  // fill: what stands in memory before anything is written; and 0x100: the sound chip's loader keeps the real one's time (the
  // others' songs were found without, and their moments would be off).
  void power(uint16_t fill = 0x55);
  // Runs until this moment, or the first function call after it (so that a state always lies at the same place).
  void run(uint64_t until);
  // Only the sound chip goes on; nobody talks to it any more.
  void runSound(uint64_t until);
  // What the game says at these of its four lines to the sound chip (bit 0 the first) is nothing from now on.
  void hush(uint8_t lines);
  // Which bytes of its memory the sound program reads from now on are marked there (until null).
  void touch(std::vector<uint8_t>* map);
  uint8_t soundMemory(uint16_t at) const;
  uint64_t clock() const;
  static constexpr double kClocks = 21477272.0;    // a second (a little less in Europe, which changes nothing here)
  bool lost() const;
  std::string where() const;
  uint32_t place() const;                           // the function (bank << 16 | address) the processor stands in
  std::vector<uint8_t> code(uint32_t at, int bytes) const;

  void keep(std::vector<uint8_t>& state) const;
  void back(const std::vector<uint8_t>& state);
  void backSound(const std::vector<uint8_t>& state);      // only the sound chip, as it was then
  void backRegisters(const std::vector<uint8_t>& state);  // only what the processor has at hand: the call once more
  // At the start of a function: runs until it has returned; false when it did not in this many clocks.
  bool finish(uint64_t most);

  std::vector<SnesNote> notes;                     // begun since the last clear
  uint32_t insteadOf = 0;                          // (kSaid)
  uint8_t instead = 0;
  std::vector<uint32_t> ports;                     // what the game wrote to the sound chip: port << 8 | value (only with listenPorts)
  bool listenPorts = false;
  uint64_t said = 0;                               // all of it in one number, however much it was
  uint64_t wrote = 0;                              // how many times

  // Every function called while `watching`, also when nothing was told under it: how often, and its first calls (with listRare).
  struct Rare { int count = 0; std::vector<SnesCall> first; };
  std::unordered_map<uint32_t, Rare> rare;
  bool listRare = false;

  // Watching: calls are followed while `watching`.
  bool watching = false;
  std::vector<SnesCall> calls;
  uint64_t burst = 0;                              // the last time many bytes went to the chip in a row

  // Looking into one call: which bytes of memory it reads before it writes them, in the order it does.
  void follow(size_t most);                        // the function entered right now
  std::vector<uint32_t> read;                      // 0x00000-0x1FFFF
  bool followed() const;                           // it has returned

  // The arguments of a call at the moment it is entered: 0 A, 1 X, 2 Y (low bytes), 8 + address: a byte of memory.
  // kSaid + port << 8 + value: what stands in the program itself: that value is written to that port, and another one
  // takes its place until the call has returned.
  // kOther + address: another function is entered in place of this one (games with a function for every set of songs);
  // + (port + 1) << 25: after the value was written to that port, which tells the sound program that something comes.
  static constexpr uint32_t kSaid = 0x100000, kOther = 0x1000000;
  std::vector<uint32_t> near(uint32_t function, int distance) const;  // functions called anywhere, close to this one
  uint8_t argument(uint32_t which) const;
  void argument(uint32_t which, uint8_t value);
  void argumentHigh(uint32_t which, uint8_t value);  // the upper byte of the same register or place

  // The sound chip as it is now, as a file.
  std::vector<uint8_t> spc(double seconds, double fade, const std::string& song, const std::string& game) const;
  uint32_t begun = 0;                              // voices whose note began since the last clear: the file begins them again

private:
  struct Inside;
  std::unique_ptr<Inside> in_;
};

} // namespace gamemusic
