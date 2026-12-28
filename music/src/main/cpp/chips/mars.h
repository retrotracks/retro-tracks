// The 32X ("Mars") under a Genesis, without its picture: two SH-2 processors (23 MHz, 256 KB of their own), the registers
// they and the 68000 talk through, the picture memory (games keep other things there too) and the PWM sound. genesis.cpp
// asks it for everything the cartridge slot answers.
//
// The console's own start-up program is not needed: what it leaves behind (the game's program in memory, the processors at
// their first instruction, "M_OK" and "S_OK" in the mailbox) is put there by hand.
//
// Writes to the PWM (`where` of a ChipWrite): 0x4000 | side << 12 | the value's top four bits, its low byte the value:
// side 0 left, 1 right, 2 both; 0x7000: how long a sample is (its top four bits in `where` too).
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "watch.h"

namespace gamemusic {

class Mars {
public:
  Mars(std::shared_ptr<const std::vector<uint8_t>> rom, std::vector<ChipWrite>& out, bool pal);
  ~Mars();
  void power();
  // `clock`: the 68000's; everything up to it has happened when these come back.
  void run(uint64_t clock);
  void line(bool blank, bool begins);  // a line of the picture begins; `begins`: the first one without picture
  // The 68000's side: 0x000000-0x9FFFFF once it is switched on, 0xA130EC-0xA130EF, 0xA15100-0xA153FF.
  bool on() const;
  bool mine(uint32_t a) const;
  uint8_t read8(uint32_t a, uint64_t clock);
  uint16_t read16(uint32_t a, uint64_t clock);
  void write8(uint32_t a, uint8_t v, uint64_t clock);
  void write16(uint32_t a, uint16_t v, uint64_t clock);
  // Where in the cartridge that address is (-1: nowhere).
  int64_t placeOf(uint32_t a) const;
  size_t stateSize() const;
  void keep(uint8_t* to) const;
  void back(const uint8_t* from);
  uint16_t cycle() const;
  void standing(std::vector<ChipWrite>& out) const;  // the PWM as it is now
  bool asleep = false;       // its processors stand still (the Z80 plays alone, and never asks them anything); the PWM goes on
  bool loud = false;         // what it plays is written down (thousands a second: only for the song itself)
  std::string told() const;  // for the test tool: where its processors are

private:
  struct S;
  struct Cpu;
  std::shared_ptr<const std::vector<uint8_t>> rom_;
  std::vector<ChipWrite>& out_;
  const bool pal_;
  std::unique_ptr<S> s_;
  uint64_t end_ = 0;     // of the present slice
  bool quiet_ = true;    // nothing written, nothing read that changes by itself, since the last look at a loop

  void advance(uint64_t target);
  void go(Cpu& c, uint64_t until);
  void step(Cpu& c, uint16_t op, uint32_t rel);
  void slot(Cpu& c, uint32_t target);
  void looped(Cpu& c, uint32_t from);
  bool interrupts(Cpu& c);
  void timers(Cpu& c);
  void boot();
  void sample();
  uint16_t fetch(const Cpu& c, uint32_t pc) const;
  uint32_t rd8(Cpu& c, uint32_t a);
  uint32_t rd16(Cpu& c, uint32_t a);
  uint32_t rd32(Cpu& c, uint32_t a);
  void wr8(Cpu& c, uint32_t a, uint8_t v);
  void wr16(Cpu& c, uint32_t a, uint16_t v);
  void wr32(Cpu& c, uint32_t a, uint32_t v);
  uint16_t regRead(Cpu& c, uint32_t a);
  void regWrite(Cpu& c, uint32_t a, uint16_t v, uint16_t mask);
  uint32_t chipRead(Cpu& c, uint32_t a, int size);
  void chipWrite(Cpu& c, uint32_t a, uint32_t v, int size);
  void divide(Cpu& c, bool wide);
  void dma(Cpu& c, int channel);
  bool unit(Cpu& c, int channel);
  void request();
  uint16_t pwmRead(uint32_t reg) const;
  void pwmWrite(uint32_t reg, uint16_t v, uint16_t mask);
  uint16_t videoRead(uint32_t reg);  // (the first one also says which kind of television it is for: games look)
  void videoWrite(uint32_t reg, uint16_t v, uint16_t mask);
  void picture(uint32_t a, uint32_t v, int size);
};

} // namespace gamemusic
