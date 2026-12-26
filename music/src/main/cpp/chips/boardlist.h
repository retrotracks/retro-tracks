// How an arcade board's sound part is put together, as data (arcade.cpp plays it; board_layouts.inc lists the boards,
// written by tools/soundtracks/boards.py after MAME's descriptions, BSD-3-Clause).
#pragma once

#include <cstdint>
#include <vector>

namespace gamemusic {

enum class Chip : uint8_t { None, Opm, Opn, Opnb, Opn2, Opl, Opl2, Msx, Opll, Psg, Ay, Oki, Upd, SegaPcm, QSound, Rf5c, Dac, K7232, K53260, K54539 };

struct Slot {
  Chip type = Chip::None;
  double clock = 0;
  uint8_t flags = 0;            // OKI6295: pin 7 is high; uPD7759: it is fed by the program; AY: it is a YM2149
  uint8_t part = 0, partB = 0;  // which parts of the image are its samples (0: none)
  uint8_t portA = 0, portB = 0; // what its two ports read: 1 the order, 2 Konami's counter, 3 Konami's other one
  uint8_t bank = 0, mask = 0;   // its port A sets this bank (+ 1)
  uint32_t fixed = 0, base = 0, step = 0x40000;  // OKI6295: what it sees: the beginning up to `fixed`, then a bank
  uint16_t volume = 0;          // OKI6295: beside the FM chip (0x100: as loud; 0: not known)
};

enum class What : uint8_t {
  Nothing, Rom, Bank, Ram,
  Chip,          // the lowest bit of the place: number of the register, or value
  ChipReversed, ChipNumber, ChipValue,
  Latch,         // the order (at: 1 = its second byte)
  LatchDone, LatchClear, LatchState,
  Zero,          // reads nothing's 0
  SetBank, SytPort, SytData, OkiPin, OkiBank, UpdControl, UpdStart, UpdReset,
  KonamiAy,      // two AY-3-8910 chosen by the place's bits
  SampleFrom, SampleRead, SampleSay,  // Irem: the program fetches samples byte by byte
  WaveMemory,    // RF5C68's
  Value,         // reads `at`
  Counter,       // reads the time: one step every `at` clocks
  NmiOn, NmiOff, NmiMask,  // may the order interrupt (at: 1 = said the other way round)
  Hold, SayHeld, // a number is laid down, then written to a chip
  Put,           // a part of the number into the chip's register `at`
  UpdPlay,       // uPD7759 out of its own samples
  SeibuDone,     // an interrupt's work is over (at: which)
  SnkState, SnkDone, LatchTake,
  NmiArm,        // Konami's K053260: from now on its next beat (every 64 of its clocks) interrupts, once
};
struct Rule {
  uint8_t space;        // 1 memory read, 2 written, 3 both; 5, 6, 7: ports; 10: the YM2151's two pins
  uint16_t low, high, mirror;
  What what;
  uint8_t slot = 0;     // which chip or bank
  uint32_t at = 0;      // where in the program or the memory; or what is added
  uint8_t mask = 0xFF, shift = 0;
  bool more = false;    // and the next rule as well
};
struct BankPlace {
  uint32_t at, step;
  uint16_t count;
};

enum class Order : uint8_t { Any, Nmi, Irq, Poll, Syt, Shared, Seibu, Snk };  // Any: not known, so each way is tried
struct Tick {
  double hertz = 0;
  bool nmi = false;
};

struct Layout {
  uint32_t id;
  double clock;
  Order order;
  uint8_t chips;                 // its chips' timers: 0 nothing, 1 interrupt, 2 as NMI
  uint8_t vectors[2];            // where the interrupts go: the chips', the order's (0: the usual place)
  Tick ticks[2];
  std::vector<Slot> slots;
  std::vector<BankPlace> banks;
  std::vector<Rule> rules;
};
constexpr int kSlots = 6;

const std::vector<Layout>& boardLayouts();

} // namespace gamemusic
