// Arcade machines have a second processor that does nothing but play: the game sends it a number, it plays that song.
// Here only that one runs, with its program and its samples; every number is sent to it in turn. (board.cpp)
#pragma once

#include "watch.h"

namespace gamemusic {

// What a board's image holds: "BRD1", the kind (four letters), then eight times place and size, then the parts.
enum class BoardKind : uint32_t {
  Neo = 0x204F454E,      // "NEO ": Neo Geo: a Z80 and a YM2610
  Cps1 = 0x31535043,     // "CPS1": Capcom: YM2151, OKI6295
  QSound = 0x4E555351,   // "QSUN": Capcom's CPS2 and the last of CPS1: QSound
  TaitoB = 0x424F4154,   // "TAOB": Taito: YM2610
  TaitoP = 0x504F4154,   // "TAOP": Taito: YM2203 (and an OKI6295)
  TaitoM = 0x4D4F4154,   // "TAOM": Taito: YM2151
  System1 = 0x31595353,  // "SSY1": Sega's System 1 and 2: two SN76489
  System16A = 0x41363153, // "S16A": Sega: YM2151
  System16B = 0x42363153, // "S16B": Sega: YM2151, uPD7759
  OutRun = 0x4E52554F,   // "OURN": Sega: YM2151, SegaPCM
  System18 = 0x20383153, // "S18 ": Sega: two YM3438, RF5C68
};
enum BoardPart { kBoardProgram = 0, kBoardSamples = 1, kBoardSamplesB = 2 };
constexpr size_t kBoardHead = 8 + 8 * 8;

std::vector<uint8_t> boardImage(BoardKind kind, const std::vector<std::vector<uint8_t>>& parts);
std::unique_ptr<ChipMachine> soundBoard(std::shared_ptr<const std::vector<uint8_t>> image);  // nullptr: no board of ours

std::unique_ptr<ChipMachine> arcadeBoard(std::shared_ptr<const std::vector<uint8_t>> image);

} // namespace gamemusic
