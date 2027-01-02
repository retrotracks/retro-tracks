// Cartridges whose music is a program playing notes (Game Boy, NES, Super Nintendo): their songs are found by running the
// game without picture or sound (chips/watch.h, chips/snes_songs.h). A song is a file of its own in here, named by how it
// is asked for:
//   rom.gb/@chip~<recipe>~<song>.vgm
// so that a playlist, or the database, finds it again without another search. What lies behind the name is the standard
// VGM format: everything the game's player puts into the sound chip, with the place where the song goes round; for the
// Super Nintendo it is an SPC file, the whole sound chip at the moment the song begins.
#include "../chips/gba_songs.h"
#include "../chips/snes_songs.h"
#include "../chips/watch.h"
#include "boards.h"
#include "../chips/board.h"
#include "readers.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <functional>
#include <map>
#include <numeric>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gamemusic {

bool scanStopped();

namespace {

constexpr double kSteps = 64;  // of a clock: what the pace is written in
constexpr int kModeShift = 60;  // where a recipe keeps the Genesis's mode (its player's mapper is never used there)
// (4 on top: a European console.)
// (Two processors, either of which may play.)
// (And 8 on top, ChipRecipe::late: for Sega's 8-bit machines the picture's interrupt a line later, for the Game Boy and the
// Genesis the finer points of the console.)
constexpr int kLate = 8;
bool twoMinds(const std::string& rom) { return hasSuffix(rom, ".md") || hasSuffix(rom, ".32x") || hasSuffix(rom, ".ngp"); }
int modeOf(const std::string& rom, const ChipRecipe& r) { return (twoMinds(rom) ? int(r.playerMapper >> kModeShift) & 7 : r.pal ? 4 : 0) | (r.late ? kLate : 0); }
// Is this cartridge for a European console only (which draws 50 pictures a second, and plays that much slower)?
int palOf(Container& container, const std::string& rom, const std::vector<uint8_t>& bytes) {
  bool pal = ((hasSuffix(rom, ".md") || hasSuffix(rom, ".32x")) && genesisPal(bytes)) || (hasSuffix(rom, ".nes") && famicomPal(bytes));
  if (hasSuffix(rom, ".sms") || homeMachine(rom)) {
    // (Nothing in a Master System or an Atari cartridge says so; the file's name does: "Sonic Chaos (Europe).sms".)
    std::lock_guard<std::mutex> hold(container.noteLock);
    const auto path = container.notes.find("path");
    const std::string name = path == container.notes.end() || !path->second ? "" : *static_cast<const std::string*>(path->second.get());
    for (const char* place : {"(Europe)", "(Europe, Australia)", "(Germany)", "(France)", "(Spain)", "(UK)", "(Australia)"}) pal = pal || name.find(place) != std::string::npos;
    if (hasSuffix(rom, ".st") || hasSuffix(rom, ".adf")) pal = pal || name.find("(USA)") == std::string::npos;  // (nearly all ST games are European)
  }
  if (hasSuffix(rom, ".fds")) pal = true;  // (the disk is turned over when the game asks for it, and what it writes is kept)
  return pal ? 4 : 0;
}

std::shared_ptr<const std::vector<uint8_t>> wholeOf(const std::shared_ptr<Source>& rom) {
  // (SG-1000 cartridges can be as small as 8 KB; each machine checks its own sizes.)
  if (!rom || rom->size() < 0x100 || rom->size() > (32 << 20)) return nullptr;
  auto bytes = std::make_shared<std::vector<uint8_t>>(size_t(rom->size()));
  return rom->read(0, bytes->data(), bytes->size()) ? bytes : nullptr;
}

std::mutex biosLock;
std::vector<uint8_t> fdsBios;     // the Disk System's, when it was handed over
std::vector<uint8_t> colecoBios;  // the ColecoVision's

// (mode: for the Genesis, which processor is watched; a song's recipe keeps it in its top bits, `modeOf`.)
std::unique_ptr<ChipMachine> machineFor(const std::string& rom, std::shared_ptr<const std::vector<uint8_t>> bytes, int mode = 0) {
  if (!bytes || (bytes->size() < 0x2000 && !homeMachine(rom))) return nullptr;
  if (hasSuffix(rom, ".gb")) return gameBoy(std::move(bytes), mode & kLate);
  if (hasSuffix(rom, ".nes")) return famicom(std::move(bytes), mode & 4);
  if (hasSuffix(rom, ".fds")) {
    std::lock_guard<std::mutex> hold(biosLock);
    return famicomDisk(std::move(bytes), fdsBios, mode & 4);  // (the mark for a European console: here for a drive with somebody beside it)
  }
  if (hasSuffix(rom, ".sms")) return segaMasterSystem(std::move(bytes), 0, mode & 4, mode & kLate);
  if (hasSuffix(rom, ".gg")) return segaMasterSystem(std::move(bytes), 1, false, mode & kLate);
  if (hasSuffix(rom, ".sg")) return segaMasterSystem(std::move(bytes), 2, false, mode & kLate);
  if (hasSuffix(rom, ".md") || hasSuffix(rom, ".32x")) return genesis(std::move(bytes), (mode & 7) | (hasSuffix(rom, ".32x") ? 8 : 0) | (mode & kLate ? 16 : 0));
  if (hasSuffix(rom, ".vb")) return virtualBoy(std::move(bytes));
  if (hasSuffix(rom, ".ws")) return wonderSwan(std::move(bytes));
  if (hasSuffix(rom, ".ngp")) return neoGeoPocket(std::move(bytes), mode);
  if (boardFile(rom)) return soundBoard(std::move(bytes));
  if (hasSuffix(rom, ".msx")) return msx(std::move(bytes));
  if (hasSuffix(rom, ".col")) {
    std::lock_guard<std::mutex> hold(biosLock);
    return colecoVision(std::move(bytes), colecoBios);
  }
  if (homeMachine(rom)) return homeMachineFor(rom, std::move(bytes), mode);
  if (hasSuffix(rom, ".pce") || hasSuffix(rom, ".sgx")) return pcEngine(std::move(bytes), hasSuffix(rom, ".sgx"));
  return nullptr;
}

std::string hexOf(uint64_t v) {
  char text[20];
  std::snprintf(text, sizeof text, "%llx", static_cast<unsigned long long>(v));
  return text;
}
uint64_t packed(const uint8_t* registers) {
  uint64_t v = 0;
  for (int i = kRegisters; i-- > 0;) v = v << 8 | registers[i];
  return v;
}
void unpack(uint64_t v, uint8_t* registers) {
  for (int i = 0; i < kRegisters; ++i) registers[i] = uint8_t(v >> (8 * i));
}

// warm.player.its banks.its registers.every.flags.where.banks.registers.in.quiet
std::string recipeText(const ChipRecipe& r) {
  return hexOf(r.warm) + "." + hexOf(r.player) + "." + hexOf(r.playerMapper) + "." + hexOf(packed(r.playerRegisters)) + "." + hexOf(uint64_t(std::llround(r.every * kSteps))) + "." +
         hexOf(uint64_t(r.poke) | uint64_t(r.once) << 1 | uint64_t(r.still) << 2 | uint64_t(r.pal) << 3 | uint64_t(r.paced & 31) << 4 | uint64_t(r.hands & 255) << 9 | uint64_t(r.with & 255) << 17 | uint64_t(r.loaded) << 25 | uint64_t(r.exact && r.every > 0) << 26 | uint64_t(r.late) << 27 | uint64_t(r.goes) << 28 | uint64_t(r.holds) << 29) + "." + hexOf(r.where) + "." + hexOf(r.mapper) + "." + hexOf(packed(r.registers)) + "." + hexOf(uint64_t(r.in)) + "." + hexOf(uint64_t(r.quiet + 1));
}
bool recipeFrom(const std::string& text, ChipRecipe& r) {
  unsigned long long v[11];
  if (std::sscanf(text.c_str(), "%llx.%llx.%llx.%llx.%llx.%llx.%llx.%llx.%llx.%llx.%llx", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7, v + 8, v + 9, v + 10) != 11) return false;
  r.warm = v[0], r.player = uint32_t(v[1]), r.playerMapper = v[2], unpack(v[3], r.playerRegisters), r.every = double(v[4]) / kSteps;
  r.poke = v[5] & 1, r.once = v[5] & 2, r.still = v[5] & 4, r.pal = v[5] & 8, r.paced = int(v[5] >> 4 & 31), r.hands = int(v[5] >> 9 & 255), r.with = int(v[5] >> 17 & 255), r.loaded = v[5] >> 25 & 1, r.exact = (v[5] >> 26 & 1) || !v[4], r.late = v[5] >> 27 & 1, r.goes = v[5] >> 28 & 1, r.holds = v[5] >> 29 & 1;
  r.where = uint32_t(v[6]), r.mapper = v[7], unpack(v[8], r.registers), r.in = int(v[9]), r.quiet = int(v[10]) - 1;
  // (A line of the database may come from anyone: nothing in it may take forever.)
  return r.in >= 0 && r.in < 12 && r.warm < (uint64_t(1) << 30);
}
// "14+27+3@90+513^1f478": what a number stands for, see ChipAsk.
bool asksFrom(const std::string& text, std::vector<ChipAsk>& out) {
  for (size_t at = 0; at <= text.size();) {
    const size_t end = std::min(text.size(), text.find('+', at)), mark = text.find_first_of("@^!_", at);
    ChipAsk a;
    const size_t digits = std::min(end, mark);
    if (digits == at || digits - at > 20 || text.find_first_not_of("0123456789", at) < digits) return false;
    a.number = std::strtoull(text.substr(at, digits - at).c_str(), nullptr, 10);
    if (digits < end) {
      if (end - mark < 2 || end - mark > 9 || text.find_first_not_of("0123456789abcdef", mark + 1) < end) return false;
      a.way = text[mark], a.at = uint32_t(std::strtoul(text.substr(mark + 1, end - mark - 1).c_str(), nullptr, 16));
    }
    out.push_back(a);
    at = end + 1;
  }
  return !out.empty() && out.size() <= 64;
}
// The recipe learns what the numbers of its songs stand for.
void listed(ChipRecipe& r, const ChipSong& s) {
  std::vector<ChipAsk> asks;
  if (s.asks.empty() || !asksFrom(s.asks, asks)) return;
  auto lists = r.lists ? std::make_shared<ChipLists>(*r.lists) : std::make_shared<ChipLists>();
  (*lists)[s.number] = std::move(asks);
  r.lists = std::move(lists);
}

// m12.5.38400.0: music (s: a sound), its number, asked for after 5 (nothing: it is the recipe's), 38.4 s, goes round from 0.
// m12=14+27.5.38400.0: the number stands for several questions.
std::string songText(const ChipSong& s) {
  std::string text = (s.music ? "m" : "s") + std::to_string(s.number) + (s.asks.empty() ? "" : "=" + s.asks) + "." + (s.after >= 0 ? std::to_string(s.after) : "") + "." + std::to_string(std::llround(s.seconds * 1000));
  return s.loop >= 0 ? text + "." + std::to_string(std::llround(s.loop * 1000)) : text;
}
bool songFrom(const std::string& whole, ChipSong& s) {
  std::string text = whole;
  if (text.size() < 4 || (text[0] != 'm' && text[0] != 's')) return false;
  s.asks.clear();
  if (const size_t from = text.find('='); from != std::string::npos) {
    const size_t end = text.find('.', from);
    std::vector<ChipAsk> asks;
    if (end == std::string::npos) return false;
    s.asks = text.substr(from + 1, end - from - 1), text.erase(from, end - from);
    if (!asksFrom(s.asks, asks)) return false;
  }
  std::vector<std::string> parts(1);
  for (size_t i = 1; i < text.size(); ++i) {
    if (text[i] == '.') parts.emplace_back();
    else if (std::isdigit(static_cast<unsigned char>(text[i]))) parts.back() += text[i];
    else return false;
  }
  if (parts.size() < 3 || parts.size() > 4 || parts[0].empty() || parts[2].empty()) return false;
  s.music = text[0] == 'm', s.number = std::atoi(parts[0].c_str()), s.after = parts[1].empty() ? -1 : std::atoi(parts[1].c_str());
  s.seconds = std::atoi(parts[2].c_str()) / 1000.0, s.loop = parts.size() > 3 ? std::atoi(parts[3].c_str()) / 1000.0 : -1;
  return s.seconds > 0 && s.seconds <= 660 && s.loop < s.seconds;
}

// The Super Nintendo's: fill.at.which.most.after, and .bank.its moment.its place where something else is asked for first.
std::string recipeText(const SnesRecipe& r) {
  std::string text = hexOf(r.fill) + "." + hexOf(r.at) + "." + hexOf(r.which) + "." + hexOf(r.most) + "." + hexOf(uint64_t(r.after));
  if (r.bank >= 0) text += "." + hexOf(uint64_t(r.bank)) + "." + hexOf(r.bankAt) + "." + hexOf(r.bankWhich);
  return r.loud < 0 ? text : text + "." + hexOf(r.with) + "." + hexOf(uint64_t(r.loud));
}
bool recipeFrom(const std::string& text, SnesRecipe& r) {
  unsigned long long v[10];
  const int n = std::sscanf(text.c_str(), "%llx.%llx.%llx.%llx.%llx.%llx.%llx.%llx.%llx.%llx", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7, v + 8, v + 9);
  // (Five; three more for a bank; two more for a volume.)
  if (n != 5 && n != 7 && n != 8 && n != 10) return false;
  r.fill = uint16_t(v[0]), r.at = v[1], r.which = uint32_t(v[2]), r.most = uint32_t(v[3]), r.after = int(v[4]), r.bank = -1, r.loud = -1;
  if (n == 7 || n == 10) r.with = uint32_t(v[n - 2]), r.loud = int(v[n - 1] & 255);
  if (n >= 8) r.bank = int(v[5] & 65535), r.bankAt = v[6], r.bankWhich = uint32_t(v[7]);
  // (Nothing in a line may take forever: the game runs five minutes at most.)
  const double most = 300 * SnesMachine::kClocks;
  return double(r.at) < most && double(r.bankAt) < most && r.most <= 30000 && v[4] <= 600;
}
// The Game Boy Advance's: at.which.after.tick.its four.
std::string recipeText(const GbaRecipe& r) {
  std::string text = hexOf(r.at) + "." + hexOf(r.which) + "." + hexOf(uint64_t(r.after)) + "." + hexOf(r.tick);
  for (const uint32_t v : r.given) text += "." + hexOf(v);
  return text;
}
bool recipeFrom(const std::string& text, GbaRecipe& r) {
  unsigned long long v[8];
  if (std::sscanf(text.c_str(), "%llx.%llx.%llx.%llx.%llx.%llx.%llx.%llx", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7) != 8) return false;
  r.at = v[0], r.which = uint32_t(v[1]), r.after = int(v[2]), r.tick = uint32_t(v[3]);
  for (int i = 0; i < 4; ++i) r.given[i] = uint32_t(v[4 + i]);
  return double(r.at) < 300 * GbaMachine::kClocks && v[2] <= 600 && (r.which < 4 || r.which >> 24 == 2 || r.which >> 24 == 3);
}
SnesSong snesSongOf(const ChipSong& s) {
  SnesSong song;
  song.number = s.number, song.before = s.after, song.music = s.music, song.seconds = s.seconds, song.loop = s.loop;
  return song;
}

bool split(const std::string& path, std::string& rom, std::string& recipe, std::string& song) {
  const size_t mark = path.rfind("/@chip~"), next = mark == std::string::npos ? mark : path.find('~', mark + 7);
  if (next == std::string::npos || (!hasSuffix(path, ".vgm") && !hasSuffix(path, ".spc") && !hasSuffix(path, ".gbasong"))) return false;
  rom = path.substr(0, mark), recipe = path.substr(mark + 7, next - mark - 7), song = path.substr(next + 1, path.rfind('.') - next - 1);
  return true;
}

// (place: which one of all it is, for songs whose number is an address.)
Track trackOf(const std::string& rom, const std::string& recipe, const ChipSong& s, size_t place = 0) {
  const int kRate = hasSuffix(rom, ".gba") ? GbaMachine::kRate : 44100;
  Track t;
  t.file = rom + "/@chip~" + recipe + "~" + songText(s) + (hasSuffix(rom, ".sfc") ? ".spc" : hasSuffix(rom, ".gba") ? ".gbasong" : ".vgm");
  t.title = "Song " + std::to_string(s.number > 0xFFFF ? int64_t(place) + 1 : int64_t(s.number));
  t.sampleRate = kRate, t.channels = 2;
  t.samples = std::llround(s.seconds * kRate);
  if (s.loop >= 0) t.loops = true, t.loopStart = std::llround(s.loop * kRate), t.loopEnd = t.samples;
  t.codec = homeMachine(rom) ? homeMachine(rom)->codec : boardFile(rom) ? boardCodec(rom) : hasSuffix(rom, ".nes") ? "NES sequence" : hasSuffix(rom, ".fds") ? "Famicom Disk System sequence" : hasSuffix(rom, ".sms") ? "Master System sequence" : hasSuffix(rom, ".gg") ? "Game Gear sequence" : hasSuffix(rom, ".sg") ? "SG-1000 sequence" : hasSuffix(rom, ".md") ? "Genesis sequence" : hasSuffix(rom, ".32x") ? "32X sequence" : hasSuffix(rom, ".vb") ? "Virtual Boy sequence" : hasSuffix(rom, ".ws") ? "WonderSwan sequence" : hasSuffix(rom, ".ngp") ? "Neo Geo Pocket sequence" : hasSuffix(rom, ".pce") ? "PC Engine sequence" : hasSuffix(rom, ".sgx") ? "SuperGrafx sequence" : hasSuffix(rom, ".msx") ? "MSX sequence" : hasSuffix(rom, ".col") ? "ColecoVision sequence" : hasSuffix(rom, ".sfc") ? "Super Nintendo sequence" : hasSuffix(rom, ".gba") ? "Game Boy Advance program" : "Game Boy sequence";
  t.music = s.music;
  return t;
}

// What the makers called the song that lies at `at` in a Genesis cartridge. Electronic Arts Canada's files have a head each: how
// long they are (32 bits), a name with the eighth bit set in every letter ("halftime.kmu", ":music:SegaTitle.kmu"), a few zeros.
std::string filedName(const std::vector<uint8_t>& b, size_t at) {
  if (at < 0x80 || at + 0x80 > b.size()) return {};
  size_t end = at - 1;
  while (end + 12 > at && !(b[end] == 0 && b[end - 1] >= 0xA1 && b[end - 1] < 0xFF)) --end;
  if (end + 12 <= at) return {};
  size_t from = end;
  while (from + 44 > end && b[from - 1] >= 0xA1 && b[from - 1] < 0xFF) --from;
  // (The last byte of the length may look like a letter: a length that fits says where the name begins.)
  const size_t parts = size_t(b[at + 2]) << 8 | b[at + 3];
  if (parts < 1 || at + 4 + 4 * parts > b.size()) return {};
  const size_t last = size_t(b[at + 4 * parts]) << 8 | b[at + 4 * parts + 1];
  for (size_t i = from; i < from + 2 && i + 4 < end; ++i) {
    const size_t length = size_t(b[i - 4]) << 24 | size_t(b[i - 3]) << 16 | size_t(b[i - 2]) << 8 | b[i - 1];
    if (length <= last || length > last + 0x8000) continue;
    std::string name;
    for (size_t c = i; c < end; ++c) name += char(b[c] & 0x7F);
    const size_t dot = name.rfind('.');
    if (dot == std::string::npos || dot + 4 != name.size()) return {};
    name.resize(dot);
    name = name.substr(name.find_last_of(":/") + 1);
    return std::all_of(name.begin(), name.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == ' ' || c == '-'; }) ? name : std::string();
  }
  return {};
}

#include "chips_xgm.inc"

// A song of it as a track; the names are the makers' own where they gave some.
Track xgmTrack(const std::string& rom, const XgmSong& x, size_t place) {
  Track t = trackOf(rom, "xgm", xgmChipSong(x));
  t.title = x.title.empty() ? "Song " + std::to_string(place + 1) : x.title;
  return t;
}

} // namespace

void setFdsBios(const std::string& bytes) {
  // (The Commodore 64's three, one by one or two in one file.)
  auto part = [&](size_t from, size_t size, const char* begins) {
    return bytes.size() >= from + size && !bytes.compare(from, 3, begins, 3) ? std::vector<uint8_t>(bytes.begin() + long(from), bytes.begin() + long(from + size)) : std::vector<uint8_t>();
  };
  // (And its disk drive's: 16 KB, the processor begins at EAA0.)
  if (bytes.size() == 0x4000 && !bytes.compare(0x3FFC, 2, "\xA0\xEA", 2)) { commodoreRoms()[3].assign(bytes.begin(), bytes.end()); return; }
  // (Atari's 8-bit computers': the way to the drive stands at E459.)
  if ((bytes.size() == 0x4000 && bytes[0x2459] == 0x4C && !bytes.compare(0x3FFC, 2, "\xAA\xC2", 2)) || (bytes.size() == 0x2800 && bytes[0xC59] == 0x4C)) {
    atariComputerRoms()[bytes.size() == 0x2800].assign(bytes.begin(), bytes.end());
    return;
  }
  // (The Atari ST's: 192 or 256 KB, a jump over its own head, which names the place it lies at.)
  if ((bytes.size() == 0x30000 && bytes[0] == 0x60 && !bytes.compare(4, 2, std::string("\x00\xFC", 2))) || (bytes.size() == 0x40000 && bytes[0] == 0x60 && !bytes.compare(4, 2, std::string("\x00\xE0", 2)))) {
    atariStRom().assign(bytes.begin(), bytes.end());
    return;
  }
  // (The Amiga's Kickstart: 256 or 512 KB, a jump right behind its first word. The songs are known by the time 1.3 takes.)
  if ((bytes.size() == 0x40000 || bytes.size() == 0x80000) && bytes[0] == 0x11 && (bytes[1] == 0x11 || bytes[1] == 0x14) && !bytes.compare(2, 2, "\x4E\xF9", 2)) {
    if ((bytes.size() != 0x40000 || bytes[13] != 0x22) && !std::getenv("AMSAY")) return;
    amigaRom().assign(bytes.begin(), bytes.end());
    return;
  }
  if (bytes.size() == 0x2000 || bytes.size() == 0x4000) {
    const size_t second = bytes.size() - 0x2000;
    // (And the VIC-20's.)
    for (size_t at = 0; at < bytes.size(); at += 0x2000) {
      if (auto basic = part(at, 0x2000, "\x78\xE3\x67"); !basic.empty()) vicRoms()[0] = std::move(basic);
      if (auto kernal = part(at, 0x2000, "\x0F\xDC\xA5"); !kernal.empty()) vicRoms()[1] = std::move(kernal);
    }
    if (!bytes.compare(0, 3, "\x78\xE3\x67", 3) || !bytes.compare(0, 3, "\x0F\xDC\xA5", 3)) return;
    std::vector<uint8_t> basic = part(0, 0x2000, "\x94\xE3\x7B"), kernal = part(second, 0x2000, "\x85\x56\x20");
    if (!basic.empty()) commodoreRoms()[0] = std::move(basic);
    if (!kernal.empty()) commodoreRoms()[1] = std::move(kernal);
    if (bytes.size() == 0x4000 || !bytes.compare(0, 3, "\x94\xE3\x7B", 3) || !bytes.compare(0, 3, "\x85\x56\x20", 3)) return;
  }
  if (bytes.size() == 0x1000) { commodoreRoms()[2].assign(bytes.begin(), bytes.end()); return; }
  // (The Atari 5200's: 2 KB, an interrupt goes through the place 0200.)
  if (bytes.size() == 0x800 && !bytes.compare(0x400, 3, std::string("\x6C\x00\x02", 3))) { atari5200Rom().assign(bytes.begin(), bytes.end()); return; }
  std::lock_guard<std::mutex> hold(biosLock);
  // (The ColecoVision's begins by putting its stack at 73B9.)
  if (bytes.size() == 0x2000) (bytes.compare(0, 3, "\x31\xB9\x73") == 0 ? colecoBios : fdsBios).assign(bytes.begin(), bytes.end());
}

namespace {
// Genesis cartridges as copying machines wrote them: 512 bytes in front, and with a Super Magic Drive's mark (AA BB) every
// 16 KB hold their odd bytes first, then the even ones. The game as it stands in the cartridge, or nothing.
class PlainCopy : public Source {
 public:
  explicit PlainCopy(std::vector<uint8_t> all) : all_(std::move(all)) {}
  int64_t size() const override { return int64_t(all_.size()); }
  bool read(int64_t at, void* to, size_t n) override {
    if (at < 0 || at + int64_t(n) > size()) return false;
    std::memcpy(to, all_.data() + at, n);
    return true;
  }

 private:
  std::vector<uint8_t> all_;
};

std::shared_ptr<Source> plainGenesis(const std::shared_ptr<Source>& image) {
  if (!image || image->size() < 0x8000 + 512 || image->size() > (8 << 20) + 512 || image->size() % 0x4000 != 512) return nullptr;
  uint8_t head[16] = {}, sega[4] = {};
  if (!image->read(0, head, sizeof head)) return nullptr;
  const bool mark = head[8] == 0xAA && head[9] == 0xBB;
  const bool plain = image->read(512 + 0x100, sega, 4) && std::memcmp(sega, "SEGA", 4) == 0;
  if (!mark && !plain) return nullptr;
  std::vector<uint8_t> in(size_t(image->size() - 512)), out(in.size());
  if (!image->read(512, in.data(), in.size())) return nullptr;
  if (plain) return std::make_shared<PlainCopy>(std::move(in));
  for (size_t block = 0; block < in.size(); block += 0x4000)
    for (size_t i = 0; i < 0x2000; ++i) out[block + i * 2 + 1] = in[block + i], out[block + i * 2] = in[block + 0x2000 + i];
  // (The Master System's games were copied by the same machines, but not woven like this.)
  if (std::memcmp(&out[0x100], "SEGA", 4) != 0 && std::memcmp(&out[0x100], " SEGA", 5) != 0) return nullptr;
  return std::make_shared<PlainCopy>(std::move(out));
}
}  // namespace

// An Atari ST's disk: one of the Preservation Society's that says so (those for an Amiga as well have no songs in files there), or a
// plain copy by its name.
bool stDisk(Source& image, const std::string& kind) {
  if (image.size() < 1024 || image.size() > (8 << 20)) return false;
  uint8_t h[88] = {};
  if (!image.read(0, h, sizeof h)) return false;
  bool is = kind == "msa" && h[0] == 0x0E && h[1] == 0x0F;
  // (The Super Nintendo's Sufami Turbo cartridges are called the same.)
  is |= kind == "st" && image.size() >= 300000 && image.size() <= 1100000 && image.size() % 512 == 0 && std::memcmp(h, "BANDAI SFC-ADX", 14);
  if (!std::memcmp(h, "CAPS", 4) && !std::memcmp(h + 12, "INFO", 4)) {
    for (int i = 0; i < 4; ++i) is |= h[72 + 4 * i + 3] == 2;
  }
  return is;
}
// Several disks of a game, one behind another: "STDISKS", how many, and before each its size.
std::unique_ptr<Container> openAtariStDisks(std::vector<std::pair<std::string, std::shared_ptr<Source>>> disks) {
  std::sort(disks.begin(), disks.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  std::vector<uint8_t> all{'S', 'T', 'D', 'I', 'S', 'K', 'S', 0, 0, 0, 0, 0};
  auto l = [&](size_t v) { for (int i = 0; i < 4; ++i) all.push_back(uint8_t(v >> (8 * i))); };
  for (const auto& [name, image] : disks) {
    if (!image || !stDisk(*image, extensionOf(name)) || all[8] == 4) continue;
    const size_t size = size_t(image->size()), at = all.size() + 4;
    l(size), all.resize(at + size);
    if (!image->read(0, &all[at], size)) return nullptr;
    ++all[8];
  }
  if (all[8] < 2) return nullptr;
  auto whole = std::make_shared<PlainCopy>(std::move(all));
  const int64_t size = whole->size();
  return std::make_unique<ListedContainer>("Atari ST", whole, std::vector<Entry>{{"rom.st", 0, size}});
}
// A VIC-20's cartridge: each of its parts is named after the place it lies at ("Name.60", "Name.a0"); one of them is at A000 and
// begins with two addresses and "A0CBM".
bool vicPart(const std::string& kind) { return kind.size() == 2 && ((kind[1] == '0' && std::strchr("2345678ab", kind[0])) != 0); }
std::unique_ptr<Container> openVic20(std::vector<std::pair<std::string, std::shared_ptr<Source>>> parts) {
  std::vector<uint8_t> all{'V', 'I', 'C', '2', '0', 'C', 'R', 'T', 0};
  std::sort(parts.begin(), parts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  bool begins = false;
  for (const auto& [kind, image] : parts) {
    if (!image || !vicPart(kind) || image->size() < 0x100 || image->size() > 0x4000 || image->size() % 0x100) return nullptr;
    const size_t size = size_t(image->size()), page = size_t(std::strtoul(kind.c_str(), nullptr, 16));
    std::vector<uint8_t> bytes(size);
    if (!image->read(0, bytes.data(), size)) return nullptr;
    const auto put = [&](size_t to, size_t from, size_t n) {
      begins = begins || (to == 0xA0 && !std::memcmp(&bytes[from + 4], "A0\xC3\xC2\xCD", 5));
      all.push_back(uint8_t(to)), all.push_back(uint8_t(n >> 8)), all.insert(all.end(), bytes.begin() + long(from), bytes.begin() + long(from + n));
      ++all[8];
    };
    // (Two chips of 8 KB in one file: the second one is the one at A000.)
    if (size == 0x4000 && page != 0xA0 && !std::memcmp(&bytes[0x2004], "A0\xC3\xC2\xCD", 5)) put(page, 0, 0x2000), put(0xA0, 0x2000, 0x2000);
    else put(page, 0, size);
  }
  if (!begins) return nullptr;
  auto whole = std::make_shared<PlainCopy>(std::move(all));
  const int64_t size = whole->size();
  return std::make_unique<ListedContainer>("VIC-20", whole, std::vector<Entry>{{"rom.v20", 0, size}});
}
std::unique_ptr<Container> openAtariSt(const std::shared_ptr<Source>& image, const std::string& kind) {
  if (!image || !stDisk(*image, kind)) return nullptr;
  return std::make_unique<ListedContainer>("Atari ST", image, std::vector<Entry>{{"rom.st", 0, image->size()}});
}

std::unique_ptr<Container> openCartridge(const std::shared_ptr<Source>& given, const std::string& kind) {
  const std::shared_ptr<Source> copied = plainGenesis(given);
  const std::shared_ptr<Source>& image = copied ? copied : given;
  // A Famicom Disk System disk: 65500 bytes a side, maybe after a 16-byte head; each side begins "\x01*NINTENDO-HVC*".
  if (image && image->size() >= 65500 && image->size() <= 65500 * 8 + 16) {
    uint8_t h[32] = {};
    if (image->read(0, h, sizeof h)) {
      const int at = std::memcmp(h, "FDS\x1A", 4) == 0 ? 16 : 0;
      if (h[at] == 1 && std::memcmp(h + at + 1, "*NINTENDO-HVC*", 14) == 0) return std::make_unique<ListedContainer>("Famicom Disk System", image, std::vector<Entry>{{"rom.fds", 0, image->size()}});
    }
  }
  // The Virtual Boy: by its name; a game's code, 0x205 bytes before the end, begins with a V.
  if (image && (kind == "vb" || kind == "vboy") && image->size() >= 0x10000 && image->size() <= (16 << 20))
    return std::make_unique<ListedContainer>("Virtual Boy", image, std::vector<Entry>{{"rom.vb", 0, image->size()}});
  // The Lynx: "LYNX" at its head, or a program of its makers' own kind ("BS93"), or by its name.
  if (image && image->size() >= 256 && image->size() <= (2 << 20) + 64) {
    char h[10] = {};
    if (image->read(0, reinterpret_cast<uint8_t*>(h), 10) && (std::memcmp(h, "LYNX", 4) == 0 || (std::memcmp(h, "\x80\x08", 2) == 0 && std::memcmp(h + 6, "BS93", 4) == 0) || (kind == "lyx" && uint8_t(h[0]) >= 0xFB)))
      return std::make_unique<ListedContainer>("Atari Lynx", image, std::vector<Entry>{{"rom.lnx", 0, image->size()}});
  }
  // The Commodore 64: a cassette's pulses, or a cartridge.
  if (image && image->size() >= 0x1000 && image->size() <= (16 << 20)) {
    char h[14] = {};
    if (image->read(0, reinterpret_cast<uint8_t*>(h), 13)) {
      if (std::memcmp(h, "C64-TAPE-RAW", 12) == 0) return std::make_unique<ListedContainer>("Commodore 64", image, std::vector<Entry>{{"rom.tap", 0, image->size()}, {"rom.on.tap", 0, image->size()}});
      if (std::memcmp(h, "C64 CARTRIDGE", 13) == 0) return std::make_unique<ListedContainer>("Commodore 64", image, std::vector<Entry>{{"rom.crt", 0, image->size()}, {"rom.on.crt", 0, image->size()}});
      // (Or a disk: as a copying machine read it, or its sectors alone.)
      const bool sectors = kind == "d64" && (image->size() == 174848 || image->size() == 175531 || image->size() == 196608 || image->size() == 197376);
      if (sectors || std::memcmp(h, "MNIB-1541-RAW", 13) == 0 || std::memcmp(h, "GCR-1541", 8) == 0)
        return std::make_unique<ListedContainer>("Commodore 64", image, std::vector<Entry>{{"rom.d64", 0, image->size()}, {"rom.on.d64", 0, image->size()}});
    }
  }
  // The Atari 5200: by its name.
  if (image && kind == "a52" && image->size() >= 0x800 && image->size() <= 0xA010)
    return std::make_unique<ListedContainer>("Atari 5200", image, std::vector<Entry>{{"rom.a52", 0, image->size()}});
  // The Atari 2600: by its name.
  if (image && kind == "a26" && image->size() >= 0x400 && image->size() <= 0x80000)
    return std::make_unique<ListedContainer>("Atari 2600", image, std::vector<Entry>{{"rom.a26", 0, image->size()}});
  // The Atari 7800: "ATARI7800" at its head, or by its name, or by what the console looks for.
  if (image && image->size() >= 0x1080 && image->size() <= (1 << 20) + 128) {
    char h[10] = {};
    // (A copy without a head: the console itself looks at two bytes near the end, the place its program begins and a mark. Two of
    // Activision's boards have their last bank elsewhere.)
    auto marked = [&](int64_t at) {
      uint8_t t[8] = {}, op = 0;
      if (!image->read(at, t, 8) || t[0] < 0xF0 || t[0] == 0 || ((t[1] & 15) != 3 && (t[1] & 15) != 7) || t[1] < 0x40 || t[5] < 0x40 || (t[3] < 0x18 && t[3])) return false;
      const int64_t start = at + 8 - 0x10000 + (t[5] << 8 | t[4]);
      return t[5] < 0xC0 || start < 0 || !image->read(start, &op, 1) || (op != 0 && op != 0xFF);
    };
    const bool plain = kind == "bin" && image->size() % 0x1000 == 0 && (marked(image->size() - 8) || (image->size() == 0x20000 && marked(0x1DFF8)));
    if (kind == "a78" || plain || (image->read(1, reinterpret_cast<uint8_t*>(h), 9) && std::memcmp(h, "ATARI7800", 9) == 0))
      return std::make_unique<ListedContainer>("Atari 7800", image, std::vector<Entry>{{"rom.a78", 0, image->size()}});
  }
  // Atari's 8-bit computers: disks by their heads, programs by their names, cartridges by what the system looks for at BFFA.
  if (image && image->size() >= 0x100 && image->size() <= (16 << 20)) {
    uint8_t h[6] = {}, t[6] = {};
    const int64_t size = image->size();
    bool is = image->read(0, h, 6) && ((h[0] == 0x96 && h[1] == 2 && kind == "atr") || !std::memcmp(h, "AT8X", 4) || (h[0] == 0xFF && h[1] == 0xFF && (kind == "xex" || kind == "com" || kind == "exe")));
    if (!is && (kind == "bin" || kind == "rom" || kind == "car" || kind == "atx") && size >= 0x2000 && size <= 0x20010 && size % 0x2000 <= 16 && image->read(size - 6, t, 6)) {
      auto place = [&](int i) { return t[i + 1] >= (size > 0x2010 ? 0x80 : 0xA0) && t[i + 1] < 0xC0; };
      // (Not another console's: MSX "AB", at the front or 16 KB on; ColecoVision AA 55 or 55 AA; Sega's name at 0x100 or 0x7FF0.)
      uint8_t x[8] = {}, y[4] = {}, z[8] = {};
      const bool other = !std::memcmp(h, "AB", 2) || ((h[0] ^ h[1]) == 0xFF && (h[0] == 0xAA || h[0] == 0x55)) || (size > 0x4000 && image->read(0x4000, x, 2) && !std::memcmp(x, "AB", 2)) ||
        (image->read(0x100, y, 4) && !std::memcmp(y, "SEGA", 4)) || (size >= 0x8000 && image->read(0x7FF0, z, 8) && !std::memcmp(z, "TMR SEGA", 8));
      is = !std::memcmp(h, "CART", 4) || (!other && size % 0x2000 == 0 && !t[2] && !(t[3] & 0x7A) && place(4) && (t[1] >= 4 || !(t[3] & 4)));
    }
    if (is) return std::make_unique<ListedContainer>("Atari 8-bit", image, std::vector<Entry>{{"rom.a80", 0, size}});
  }
  // An Atari 2600 game under a name that says nothing: it waits for the end of the line again and again, and sets the two figures' shapes.
  if (image && kind == "bin" && (image->size() == 0x800 || image->size() == 0x1000 || image->size() == 0x2000 || image->size() == 0x4000 || image->size() == 0x8000)) {
    std::vector<uint8_t> b(size_t(image->size()));
    if (image->read(0, b.data(), b.size()) && b[b.size() - 3] & 0x10 && !(b[0] == 0xAA && b[1] == 0x55) && !(b[0] == 0x55 && b[1] == 0xAA)) {
      int lines = 0, shapes = 0;
      for (size_t i = 0; i + 1 < b.size(); ++i) {
        const bool store = b[i] >= 0x84 && b[i] <= 0x86;
        lines += store && b[i + 1] == 2, shapes += (store || b[i] == 0x95) && ((b[i + 1] >= 0x0D && b[i + 1] <= 0x0F) || b[i + 1] == 0x1B || b[i + 1] == 0x1C);
      }
      if (lines >= 2 && shapes) return std::make_unique<ListedContainer>("Atari 2600", image, std::vector<Entry>{{"rom.a26", 0, image->size()}});
    }
  }
  // The WonderSwan and the WonderSwan Color: by their names; the last 16 bytes begin with a far jump.
  if (image && (kind == "ws" || kind == "wsc" || kind == "pc2") && image->size() >= 0x10000 && image->size() <= (16 << 20)) {
    uint8_t jump = 0;
    if (image->read(image->size() - 16, &jump, 1) && jump == 0xEA) return std::make_unique<ListedContainer>("WonderSwan", image, std::vector<Entry>{{"rom.ws", 0, image->size()}});
  }
  // The Neo Geo Pocket and its Color: "COPYRIGHT BY SNK CORPORATION" or " LICENSED BY SNK CORPORATION".
  if (image && image->size() >= 0x1000 && image->size() <= (4 << 20)) {
    char h[28] = {};
    if (image->read(0, reinterpret_cast<uint8_t*>(h), sizeof h) && std::memcmp(h + 13, "SNK CORPORATION", 15) == 0) return std::make_unique<ListedContainer>("Neo Geo Pocket", image, std::vector<Entry>{{"rom.ngp", 0, image->size()}});
  }
  // The PC Engine and the SuperGrafx: by their names (nothing in a card says so).
  if (image && (kind == "pce" || kind == "sgx") && image->size() >= 0x2000 && image->size() <= (4 << 20) && (image->size() % 0x2000 == 0 || image->size() % 0x2000 == 512))
    return std::make_unique<ListedContainer>(kind == "pce" ? "PC Engine" : "SuperGrafx", image, std::vector<Entry>{{"rom." + kind, 0, image->size()}});
  // MSX: a cartridge begins with "AB", or its second 16 KB do. ColecoVision: AA 55 (with the logo) or 55 AA (without).
  if (image && (kind == "rom" || kind == "ri" || kind == "mx1" || kind == "mx2") && image->size() >= 0x2000 && image->size() <= (4 << 20) && image->size() % 0x2000 == 0) {
    char a[2] = {}, b[2] = {};
    if (image->read(0, reinterpret_cast<uint8_t*>(a), 2) && ((a[0] == 'A' && a[1] == 'B') || (image->size() >= 0x8000 && image->read(0x4000, reinterpret_cast<uint8_t*>(b), 2) && b[0] == 'A' && b[1] == 'B') ||
        // (R-Type, 384 KB: its first part is the 16th, or the 24th.)
        (image->size() == 0x60000 && image->read(0x3C000, reinterpret_cast<uint8_t*>(b), 2) && b[0] == 'A' && b[1] == 'B')))
      return std::make_unique<ListedContainer>("MSX", image, std::vector<Entry>{{"rom.msx", 0, image->size()}});
  }
  if (image && (kind == "col" || kind == "cv" || kind == "rom") && image->size() >= 0x1000 && image->size() <= (1 << 20)) {
    uint8_t a[2] = {};
    if (kind == "col" || (image->read(0, a, 2) && a[0] + a[1] == 0xFF && (a[0] == 0xAA || a[0] == 0x55)))
      return std::make_unique<ListedContainer>("ColecoVision", image, std::vector<Entry>{{"rom.col", 0, image->size()}});
  }
  // Sega's 8-bit cartridges: by their file's name (an SG-1000 one, and many Japanese ones, have no head), else by the
  // "TMR SEGA" a Master System looks for; its region says Game Gear or not.
  if (image && image->size() >= 0x2000 && image->size() <= (8 << 20)) {
    auto sega = [&](const char* console, const char* name) { return std::make_unique<ListedContainer>(console, image, std::vector<Entry>{{name, 0, image->size()}}); };
    // The Genesis: by its name, or by the "SEGA" its head begins with. The 32X: by its name, or by "MARS CHECK MODE" further on.
    char head[16] = {};
    const bool said = image->size() >= 0x8000 && image->read(0x100, reinterpret_cast<uint8_t*>(head), sizeof head);
    const bool sega16 = said && std::memcmp(head, "SEGA", 4) == 0 && !std::strstr(std::string(head, sizeof head).c_str(), "32X");
    char check[16] = {};
    if ((said || kind == "32x") && image->read(0x3C0, reinterpret_cast<uint8_t*>(check), sizeof check) && (std::memcmp(check, "MARS CHECK MODE", 15) == 0 || (kind == "32x" && std::memcmp(head, "SEGA", 4) == 0))) return sega("32X", "rom.32x");
    if (kind == "md" || kind == "gen" || (sega16 && kind != "32x" && kind != "sms" && kind != "gg")) return sega("Genesis", "rom.md");
    if (kind == "sms") return sega("Master System", "rom.sms");
    if (kind == "gg") return sega("Game Gear", "rom.gg");
    if (kind == "sg" || kind == "sc") return sega("SG-1000", "rom.sg");
    for (const int64_t at : {0x7FF0, 0x3FF0, 0x1FF0}) {
      uint8_t h[16];
      if (at + 16 <= image->size() && image->read(at, h, sizeof h) && std::memcmp(h, "TMR SEGA", 8) == 0) {
        const int region = h[15] >> 4;
        return region >= 5 && region <= 7 ? sega("Game Gear", "rom.gg") : sega("Master System", "rom.sms");
      }
    }
  }
  uint8_t head[0x150];
  if (!image || image->size() < 0x4000 || image->size() > (16 << 20) || !image->read(0, head, sizeof head)) return nullptr;
  // (The maker's picture every Game Boy looks for; NES files say what they are.)
  if (std::memcmp(head + 0x104, "\xCE\xED\x66\x66\xCC\x0D", 6) == 0) return std::make_unique<ListedContainer>("Game Boy", image, std::vector<Entry>{{"rom.gb", 0, image->size()}});
  if (std::memcmp(head, "NES\x1A", 4) == 0) return std::make_unique<ListedContainer>("NES", image, std::vector<Entry>{{"rom.nes", 0, image->size()}});
  const size_t skip = snesCopier(size_t(image->size()));
  int sure = 0;
  if ((size_t(image->size()) - skip) % 0x8000 == 0 && image->size() <= 0x800200) {
    // (Where its description may stand; the whole of it only when that looks right.)
    bool may = false;
    for (const int64_t at : {0x7FC0, 0xFFC0, 0x40FFC0}) {
      uint8_t h[0x40];
      if (at + 0x40 + int64_t(skip) <= image->size() && image->read(at + int64_t(skip), h, sizeof h)) may = may || ((h[0x3D] & 0x80) && (((h[0x15] & 0xC8) == 0 && (h[0x15] & 0x20) && h[0x17] <= 14 && h[0x18] <= 10) ||
          (le16(h + 0x1C) && le16(h + 0x1C) + le16(h + 0x1E) == 0xFFFF)));
    }
    const auto bytes = may ? wholeOf(image) : nullptr;
    if (bytes && snesHeader(bytes->data() + skip, bytes->size() - skip, &sure) >= 0 && sure >= 9) return std::make_unique<ListedContainer>("Super Nintendo", image, std::vector<Entry>{{"rom.sfc", 0, image->size()}});
  }
  return nullptr;
}



bool chipSongPath(const std::string& path) {
  std::string rom, recipe, song;
  return split(path, rom, recipe, song);
}

std::shared_ptr<Source> openChipSong(const std::shared_ptr<Source>& image, const std::string& path, const std::string& game) {
  // The last few are kept: a player opens the same song more than once.
  struct Kept { std::string key; std::shared_ptr<const std::vector<uint8_t>> bytes; };
  static std::mutex lock;
  static std::deque<Kept> kept;
  struct Bytes : Source {
    explicit Bytes(std::shared_ptr<const std::vector<uint8_t>> b) : bytes(std::move(b)) {}
    int64_t size() const override { return int64_t(bytes->size()); }
    bool read(int64_t offset, void* to, size_t length) override {
      if (offset < 0 || uint64_t(offset) + length > bytes->size()) return false;
      std::memcpy(to, bytes->data() + offset, length);
      return true;
    }
    std::shared_ptr<const std::vector<uint8_t>> bytes;
  };
  const std::string key = game + "|" + path;
  {
    std::lock_guard guard(lock);
    for (const Kept& k : kept) if (!game.empty() && k.key == key) return std::make_shared<Bytes>(k.bytes);
  }
  std::string rom, recipe, song;
  ChipSong s;
  if (!split(path, rom, recipe, song) || !songFrom(song, s)) return nullptr;
  if (hasSuffix(rom, ".gba")) {
    // (The whole game plays it: what to do stands in front of it.)
    struct Joined : Source {
      Joined(std::string h, std::shared_ptr<Source> r) : head(std::move(h)), rest(std::move(r)) {}
      int64_t size() const override { return int64_t(head.size()) + rest->size(); }
      bool read(int64_t offset, void* to, size_t length) override {
        auto* out = static_cast<uint8_t*>(to);
        if (!liesIn(offset, length, size())) return false;
        if (offset < int64_t(head.size())) {
          const size_t n = std::min(length, head.size() - size_t(offset));
          std::memcpy(out, head.data() + offset, n);
          out += n, offset += int64_t(n), length -= n;
        }
        return !length || rest->read(offset - int64_t(head.size()), out, length);
      }
      std::shared_ptr<std::vector<uint8_t>> pages() override { return rest->pages(); }
      std::string head;
      std::shared_ptr<Source> rest;
    };
    return image ? std::make_shared<Joined>("GBASONG " + recipe + " " + song + "\n", image) : nullptr;
  }
  std::shared_ptr<const std::vector<uint8_t>> bytes;
  if (recipe == "xgm") {
    const auto whole = wholeOf(image);
    if (!whole || s.number < 0 || s.number > 0x10000) return nullptr;
    bytes = std::make_shared<const std::vector<uint8_t>>(xgmVgm(*whole, uint32_t(s.number) << 8));
  } else if (hasSuffix(rom, ".sfc")) {
    SnesRecipe r;
    const auto whole = recipeFrom(recipe, r) ? wholeOf(image) : nullptr;
    if (!whole) return nullptr;
    SnesMachine machine(whole);
    if (!machine.ok()) return nullptr;
    constexpr double kFade = 8;  // (as everything else is faded)
    bytes = std::make_shared<const std::vector<uint8_t>>(snesSong(machine, r, snesSongOf(s), s.loop >= 0 ? 2 * s.seconds - s.loop : s.seconds, kFade, "Song " + std::to_string(s.number), machine.title()));
  } else {
    ChipRecipe r;
    auto machine = recipeFrom(recipe, r) ? machineFor(rom, wholeOf(image), modeOf(rom, r)) : nullptr;
    if (!machine) return nullptr;
    chipRight(r, machine->clocksASecond(), s);  // (a name from an older list: it went round a little too early)
    listed(r, s);
    bytes = std::make_shared<const std::vector<uint8_t>>(chipSong(*machine, r, s));
  }
  if (bytes->empty()) return nullptr;
  std::lock_guard guard(lock);
  kept.push_back({key, bytes});
  if (kept.size() > 6) kept.pop_front();
  return std::make_shared<Bytes>(bytes);
}

std::unique_ptr<GbaSongPlayer> openGbaSong(const std::shared_ptr<Source>& file) {
  // The game at the moment before its songs, for the last few: the next song of it begins at once.
  struct Kept { std::string key; std::vector<uint8_t> state; };
  static std::mutex lock;
  static std::deque<Kept> kept;
  char head[400] = {};
  if (!file || !file->read(0, head, size_t(std::min<int64_t>(sizeof head - 1, file->size())))) return nullptr;
  const char* end = static_cast<const char*>(std::memchr(head, '\n', sizeof head));
  char recipeSaid[200], songSaid[80];
  GbaRecipe recipe;
  ChipSong s;
  if (!end || std::sscanf(head, "GBASONG %199s %79s", recipeSaid, songSaid) != 2 || !recipeFrom(recipeSaid, recipe) || !songFrom(songSaid, s)) return nullptr;
  const int64_t from = end + 1 - head;
  auto pages = file->pages();
  auto rom = std::make_shared<std::vector<uint8_t>>(size_t(file->size() - from));
  if (rom->size() < 0x4000 || rom->size() > (32u << 20) || !file->read(from, rom->data(), rom->size())) return nullptr;
  auto player = std::make_unique<GbaSongPlayer>(rom);
  if (!player->machine.ok()) return nullptr;
  if (pages) player->pages = pages, player->machine.used(pages->data());
  uint64_t print = rom->size();
  for (size_t i = 0; i < rom->size(); i += 4096 - 4) { uint32_t v; std::memcpy(&v, rom->data() + std::min(i, rom->size() - 4), 4); print = (print ^ v) * 1099511628211ull; }
  const std::string key = std::to_string(print) + "@" + std::to_string(recipe.at);
  std::vector<uint8_t> there;
  {
    std::lock_guard guard(lock);
    if (!pages) for (const Kept& k : kept) if (k.key == key) there = k.state;  // (else all of the way there has to be seen)
  }
  const bool known = !there.empty();
  if (!gbaBegin(player->machine, recipe, uint32_t(s.number), &there)) return nullptr;
  if (!known) {
    std::lock_guard guard(lock);
    kept.push_back({key, std::move(there)});
    if (kept.size() > 3) kept.pop_front();
  }
  player->seconds = s.seconds, player->loop = s.loop;
  return player;
}

namespace {

// What was found, measured and listed: each tune once.
void gbaList(GbaMachine& machine, GbaFinds& finds, const std::string& path, const std::function<bool()>& still, std::vector<Track>& tracks) {
  size_t place = 0;
  std::vector<GbaSong> had;
  for (size_t i = 0; i < finds.recipes.size(); ++i) {
    std::vector<uint8_t> there;
    for (GbaSong& found : finds.songs[i]) {
      if (scanStopped()) return;
      gbaMeasure(machine, finds.recipes[i], found, still, &there);
    }
    // (Most of them as long a round as each other: one tune, played otherwise every time.)
    std::vector<GbaSong>& songs = finds.songs[i];
    auto round = [](const GbaSong& a, const GbaSong& b) { return a.loop >= 0 && b.loop >= 0 && std::fabs((a.seconds - a.loop) - (b.seconds - b.loop)) < 0.07; };
    for (const GbaSong a : songs) {
      const auto n = size_t(std::count_if(songs.begin(), songs.end(), [&](const GbaSong& b) { return round(a, b); }));
      if (n < 6 || n * 2 < songs.size()) continue;
      songs.erase(std::remove_if(songs.begin(), songs.end(), [&](const GbaSong& b) { return b.number != a.number && round(a, b); }), songs.end());
      break;
    }
    for (GbaSong& found : songs) {
      if (std::any_of(had.begin(), had.end(), [&](const GbaSong& h) { return h.same(found); })) continue;
      had.push_back(found);
      ChipSong s;
      s.number = int(found.number), s.loop = found.loop < 0 ? -1 : std::round(found.loop * 1000) / 1000;
      s.seconds = std::min(660.0, std::round(std::max(0.05, found.seconds) * 1000) / 1000);
      if (s.loop >= s.seconds) s.loop = -1;
      s.music = found.notes && (s.loop >= 0 ? s.seconds - s.loop >= 3 : s.seconds >= 7.5);
      tracks.push_back(trackOf(path, recipeText(finds.recipes[i]), s, place++));
    }
  }
}

void gbaTracks(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  const auto whole = wholeOf(container.open(entry));
  if (!whole) return;
  GbaMachine machine(whole);
  if (!machine.ok()) return;
  static const double budget = std::getenv("CHIPTIME") ? std::clamp(std::atof(std::getenv("CHIPTIME")), 30.0, 1200.0) : 120.0;
  const double until = worked() + budget, last = until + 120;
  const std::function<bool()> more = [&] { return !scanStopped() && worked() < until; };
  const std::function<bool()> still = [&] { return !scanStopped() && worked() < last; };
  // (CHIPSAY=1, for the test tool: the search tells what it does.)
  static const bool tell = std::getenv("CHIPSAY") != nullptr;
  const std::function<void(const std::string&)> say = [](const std::string& line) { std::fprintf(stderr, "%s\n", line.c_str()); };
  GbaFinds finds = gbaSearch(machine, more, tell ? say : nullptr);
  gbaList(machine, finds, entry.path, still, tracks);
}

// What was found, measured and listed.
void snesList(SnesMachine& machine, SnesFinds& finds, const std::string& path, const std::function<bool()>& still, std::vector<Track>& tracks) {
  std::vector<const SnesSong*> there;
  for (size_t i = 0; i < finds.recipes.size(); ++i) {
    const std::string said = recipeText(finds.recipes[i]);
    SnesRecipe recipe;
    if (!recipeFrom(said, recipe)) continue;
    for (SnesSong& found : finds.songs[i]) {
      // (Hundreds of sets are no songs any more but data read as such; and every song takes a while to measure.)
      if (scanStopped() || tracks.size() >= 600 || (!still() && !tracks.empty())) return;
      snesMeasure(machine, recipe, found, still);
      ChipSong s;
      s.number = found.number, s.after = found.before, s.loop = found.loop;
      s.seconds = std::clamp(std::round(found.seconds * 1000) / 1000, 0.5, 660.0);
      s.music = found.notes && (s.loop >= 0 ? s.seconds - s.loop >= 3 : s.seconds >= 7.5);
      // (The same song again: from another set, or asked for by a number that only points into it.)
      if (s.music && s.loop >= 0) {
        if (std::any_of(there.begin(), there.end(), [&](const SnesSong* t) { return found.same(*t); })) continue;
        there.push_back(&found);
      }
      tracks.push_back(trackOf(path, said, s));
    }
  }
}

void snesTracks(Container& container, const Entry& entry, std::vector<Track>& tracks) {
  const auto whole = wholeOf(container.open(entry));
  if (!whole) return;
  SnesMachine machine(whole);
  if (!machine.ok()) return;
  // (CHIPTIME=<seconds>: a longer search, for the study on a computer.)
  static const double budget = std::getenv("CHIPTIME") ? std::clamp(std::atof(std::getenv("CHIPTIME")), 30.0, 1200.0) : 120.0;
  const double until = worked() + budget, last = until + std::max(120.0, budget / 3);
  const std::function<bool()> more = [&] { return !scanStopped() && worked() < until; };
  const std::function<bool()> still = [&] { return !scanStopped() && worked() < last; };
  static const bool tell = std::getenv("CHIPSAY") != nullptr;
  const std::function<void(const std::string&)> say = [](const std::string& line) { std::fprintf(stderr, "%s\n", line.c_str()); };
  SnesFinds finds = snesSearch(machine, more, tell ? say : nullptr, still);
  snesList(machine, finds, entry.path, still, tracks);
}

} // namespace

// Machines whose games leave little to go by (home computers, the 7800, the Lynx) give two kinds of long lists: one tune with
// an effect over it under four and more numbers, all with the same short round, of which one stays; and numbers past the end
// of the list, that play on and on without going round. Where those take over, the list ends; its first song always stays.
// far (Commodore 64, Lynx): numbers may also mean nothing at all, or be places in memory rather than songs.
void looseEnds(std::vector<ChipSong>& songs, bool far) {
  const auto music = [](const ChipSong& s) { return s.notes && (s.loop >= 0 ? s.seconds - s.loop >= 3 || s.loop >= 20 : s.seconds >= 7.5); };
  std::vector<uint8_t> gone(songs.size());
  std::map<int, std::vector<size_t>> rounds;
  for (size_t k = 0; k < songs.size(); ++k) if (const double r = songs[k].seconds - songs[k].loop; songs[k].loop >= 0 && r >= 2 && r <= 12) rounds[int(std::lround(r * 500))].push_back(k);
  for (const auto& [r, first] : rounds) {
    std::vector<size_t> all = first;
    if (const auto next = rounds.find(r + 1); next != rounds.end()) all.insert(all.end(), next->second.begin(), next->second.end());
    if (all.size() < 4) continue;
    std::sort(all.begin(), all.end());
    size_t keep = all[0];
    bool sung = false;
    for (const size_t k : all) if (music(songs[k]) && (!sung || songs[k].loop < songs[keep].loop)) keep = k, sung = true;
    for (const size_t k : all) gone[k] |= k != keep;
  }
  std::vector<size_t> left;
  for (size_t k = 0; k < songs.size(); ++k) if (!gone[k] && music(songs[k])) left.push_back(k);
  const auto endless = [&](size_t k) { return songs[k].loop < 0 && songs[k].seconds >= 170; };
  if (std::count_if(left.begin(), left.end(), endless) >= 4) {
    double score = 0, best = 0;
    size_t stop = 1;
    for (size_t k = 0; k < left.size(); ++k) if ((score += endless(left[k]) ? -1.5 : 1) > best) best = score, stop = k + 1;
    const int last = songs[left[stop - 1]].number;
    for (size_t k = 0; k < songs.size(); ++k) gone[k] |= songs[k].number > last;
  }
  if (far) {
    // Five and more equally long that don't go round: one tune whatever the number, the first stays.
    std::map<long, std::vector<size_t>> same;
    for (size_t k = 0; k < songs.size(); ++k) if (!gone[k] && songs[k].loop < 0 && songs[k].seconds > 5 && songs[k].seconds < 170) same[std::lround(songs[k].seconds)].push_back(k);
    for (const auto& [length, first] : same) {
      std::vector<size_t> all;
      for (const size_t k : first) if (!gone[k]) all.push_back(k);
      if (const auto next = same.find(length + 1); next != same.end()) for (const size_t k : next->second) if (!gone[k]) all.push_back(k);
      std::sort(all.begin(), all.end());
      if (all.size() >= 5) for (size_t i = 1; i < all.size(); ++i) gone[all[i]] = 1;
    }
    // Eight and more, far apart and without a common step: only what goes round for a good while is a song.
    left.clear();
    for (size_t k = 0; k < songs.size(); ++k) if (!gone[k] && music(songs[k])) left.push_back(k);
    int step = 0, low = 0, high = 0, near = 0;
    if (!left.empty()) low = high = songs[left[0]].number;
    for (const size_t k : left) step = std::gcd(step, songs[k].number - low), high = std::max(high, songs[k].number), near += songs[k].number - low <= 16;
    if (left.size() >= 8 && step < 4 && high - low + 1 > int(left.size()) * 3) {
      std::vector<size_t> keep;
      for (const size_t k : left) if ((songs[k].loop >= 0 && songs[k].seconds - songs[k].loop >= 14) || (near >= 4 && songs[k].number - low <= 16 && songs[k].seconds < 170)) keep.push_back(k);
      if (keep.empty()) keep.push_back(left[0]);
      for (const size_t k : left) gone[k] |= std::find(keep.begin(), keep.end(), k) == keep.end();
    }
  }
  for (size_t k = songs.size(); k-- > 0;) if (gone[k]) songs.erase(songs.begin() + long(k));
}

// Does the game play for a while when nobody presses anything?
static bool playsAlone(ChipMachine& m) {
  m.still(false), m.sit(kNobody, 0), m.power();
  uint8_t registers[64] = {};
  for (const ChipWrite& w : m.standing()) if (w.where < 64) registers[w.where] = w.value;
  int best = 0, first = 0, last = -9, notes = 0;
  for (int second = 0; second < 60 && best < 12 && !m.lost() && !scanStopped(); ++second) {
    m.writes().clear();
    m.run(m.clock() + uint64_t(m.clocksASecond()), nullptr);
    int n = 0;
    for (const ChipWrite& w : m.writes()) if (m.note(w, registers) && !m.silent(registers)) ++n;
    if (!n) continue;
    if (second - last > 4) first = second, notes = 0;
    last = second, notes += n;
    if (notes >= 16) best = last - first + 1;
  }
  m.writes().clear();
  return best >= 12;
}

static void searchedTracks(Container& container, const Entry& entry, std::vector<Track>& tracks, const std::vector<uint32_t>& barred, int who = 0) {
  if (hasSuffix(entry.path, ".sfc")) return snesTracks(container, entry, tracks);
  if (hasSuffix(entry.path, ".gba")) return gbaTracks(container, entry, tracks);
  const std::string rom = lowerCase(entry.path);
  const auto bytes = wholeOf(container.open(entry));
  if (bytes && hasSuffix(rom, ".md")) {
    // Homebrew: its songs are files of their own.
    const std::vector<XgmSong> songs = xgmSongs(*bytes);
    if (std::any_of(songs.begin(), songs.end(), [](const XgmSong& x) { return xgmChipSong(x).music; })) {
      for (size_t i = 0; i < songs.size(); ++i) tracks.push_back(xgmTrack(entry.path, songs[i], i));
      return;
    }
  }
  int pal = bytes ? palOf(container, rom, *bytes) : 0;
  const auto make = [&](int mode) {
    auto m = machineFor(rom, bytes, mode);
    if (m) m->sit(who, 0);
    return m;
  };
  auto machine = make(pal);
  if (!machine) return;
  const size_t before = tracks.size();
  const auto sounds = [&](ChipMachine& m, int hands) {
    size_t n = 0;
    m.sit(hands, 0);
    m.power();
    while (m.clock() < uint64_t(45 * m.clocksASecond()) && n < 400 && !m.lost() && !scanStopped()) {
      m.run(m.clock() + uint64_t(60 * m.clocksAFrame()), nullptr);
      n += m.writes().size();
      m.writes().clear();
    }
    return n >= 400;
  };
  // A Genesis game that never sounds: some want the finer points of the console, or a European one though their head does not
  // say so.
  bool late = false;
  if (hasSuffix(rom, ".md") || hasSuffix(rom, ".32x")) {
    const auto plain = make(1 | pal);
    if (plain && !sounds(*plain, 0)) {
      for (int more : {kLate, kLate | 4}) {
        if (late || scanStopped()) break;
        const auto other = make(1 | pal | more);
        if (other && sounds(*other, 0)) late = true, pal |= more;
      }
      if (late) machine = make(pal);
    }
  }
  // A Commodore 64's disk that loads nothing that sounds: the loaders are clocked for one kind of console, and "(USA, Europe)" does
  // not say for which.
  if (hasSuffix(rom, ".d64") && !sounds(*machine, 0) && !scanStopped()) {
    auto other = make(pal ^ 4);
    if (other && sounds(*other, 0)) pal ^= 4, machine = std::move(other);
  }
  // (CHIPTIME=<seconds>: a longer search, for the study on a computer; the Genesis's are slow.)
  static const double budget = std::getenv("CHIPTIME") ? std::clamp(std::atof(std::getenv("CHIPTIME")), 30.0, 1200.0) : 120.0;
  double until = worked() + budget;
  const std::function<bool()> more = [&] { return !scanStopped() && worked() < until; };
  // (CHIPSAY=1, for the test tool: the search tells what it does.)
  static const bool tell = std::getenv("CHIPSAY") != nullptr;
  const std::function<void(const std::string&)> say = [](const std::string& line) { std::fprintf(stderr, "%s\n", line.c_str()); };
  const std::function<double()> left = [&] { return std::max(0.0, (until - worked()) / budget); };
  ChipFinds finds;
  int mode = 0;
  if (twoMinds(rom)) {
    // (A sound program that takes orders: no search.)
    auto main = make(1 | pal);
    if (main) finds = chipOrders(*main, more, tell ? say : nullptr);
    if (!finds.recipes.empty()) mode = 1, machine = std::move(main), until += budget;
  }
  auto musicOf = [](const ChipFinds& f) {
    size_t n = 0;
    for (const auto& songs : f.songs) for (const ChipSong& s : songs) n += s.music;
    return n;
  };
  ChipFinds quick;
  std::unique_ptr<ChipMachine> its;
  if (!mode && twoMinds(rom)) {
    // The Z80 plays and the 68000 tells it what: the function that does so is found quickly. (A third of the time.)
    its = make(1 | pal);
    if (its) quick = chipTold(*its, more, tell ? say : nullptr, left);
    if (musicOf(quick) >= 8) mode = 1, finds = std::move(quick), machine = std::move(its), until = std::max(until, worked() + budget / 2);
    else until = std::max(until, worked() + budget * 0.65);
  }
  const bool board = boardFile(rom);
  if (board) finds = chipNumbers(*machine, more, tell ? say : nullptr);
  if (hasSuffix(rom, ".fds")) finds = chipDisk(*machine, more, tell ? say : nullptr, left);
  else if (!mode && !board) finds = chipSearch(*machine, more, tell ? say : nullptr, left, barred);
  // An Atari 2600 game has its tunes woven into its course.
  if ((hasSuffix(rom, ".a26") || hasSuffix(rom, ".v20")) && !scanStopped()) {
    until = std::max(until, worked() + budget / 4);
    ChipFinds own = chipOwnTunes(*machine, {{1, 100}, {2, 120}, {3, 120}, {0, 240}}, more, tell ? say : nullptr);
    // (What was found by asking may be any place in its tones: more songs than a cartridge of this size has are none.)
    size_t all = 0;
    for (const auto& songs : finds.songs) all += songs.size();
    if (musicOf(own) >= musicOf(finds) || musicOf(finds) > 12 || all > 30) finds = std::move(own);
  }
  // An Atari ST may play recordings, often for its title.
  if (hasSuffix(rom, ".st") && musicOf(finds) < 4 && !scanStopped()) {
    until = std::max(until, worked() + budget / 4);
    ChipFinds own = atariStRecordings(*machine, more, tell ? say : nullptr);
    for (size_t i = 0; i < own.recipes.size(); ++i) finds.recipes.push_back(own.recipes[i]), finds.songs.push_back(own.songs[i]);
  }
  // A game that never sounds. On Sega's 8-bit machines it may wait for the beam or for a line's interrupt right before the
  // picture's; on a Game Boy for one of the finer points of the console, or for another button.
  const bool boy = hasSuffix(rom, ".gb");
  if (finds.recipes.empty() && (boy || hasSuffix(rom, ".sms") || hasSuffix(rom, ".gg") || hasSuffix(rom, ".sg")) && !scanStopped()) {
    auto other = sounds(*machine, 0) ? nullptr : make(pal | kLate);
    for (int hands = 0; other && hands < (boy ? 4 : 1) && !scanStopped(); ++hands) {
      if (!sounds(*other, hands)) continue;
      until = worked() + budget;
      if (tell) say(boy ? "and now with the truer machine, hands " + std::to_string(hands) : std::string("and now with the picture's interrupt a line later"));
      finds = chipSearch(*other, more, tell ? say : nullptr, left);
      if (!finds.recipes.empty()) machine = std::move(other), late = true;
    }
  }
  if (!mode && twoMinds(rom)) {
    // The Genesis (and the Neo Geo Pocket): when watching the processor that seemed to play finds little, the other one.
    const auto& musicIn = musicOf;
    mode = hasSuffix(rom, ".md") || hasSuffix(rom, ".32x") ? genesisMode(*machine) : neoGeoPocketMode(*machine);
    if (musicIn(finds) < 3 && !scanStopped()) {
      auto other = make((3 - mode) | pal);
      until = worked() + budget * 0.75;
      if (tell) say("and now with the other processor watched");
      ChipFinds more2 = other ? chipSearch(*other, more, tell ? say : nullptr, left) : ChipFinds{};
      if (musicIn(more2) > musicIn(finds)) finds = std::move(more2), machine = std::move(other), mode = 3 - mode;
    }
    if (musicOf(quick) > musicOf(finds)) finds = std::move(quick), machine = std::move(its), mode = 1;
  }
  until = std::max(until, worked() + budget / 2);  // (how long the songs are takes time of its own)
  size_t sung = 0;
  bool weak = false;
  for (size_t i = 0; i < finds.recipes.size(); ++i) {
    // (As it will be read back from the name.)
    ChipRecipe& recipe = finds.recipes[i];
    if (mode) recipe.playerMapper |= uint64_t((mode | pal) & 7) << kModeShift;
    else recipe.pal = pal;
    recipe.late = late;
    std::string said = recipeText(recipe);
    if (!recipeFrom(said, recipe)) continue;
    std::vector<std::pair<double, uint32_t>> notes;
    const auto measure = [&](const ChipRecipe& how, ChipSong& s) {
      notes.clear();
      if (s.seconds > 1.5) chipMeasure(*machine, how, s, more, 420, &notes);
      else s.seconds += 1.5;
    };
    std::vector<ChipSong> plain = finds.songs[i];
    std::vector<std::map<uint32_t, int>> rounds(plain.size());  // how many of each note, voice by voice, in one round
    std::vector<std::vector<std::pair<double, uint32_t>>> ends(plain.size()), heard(plain.size());  // the notes of those that come to an end; of all
    for (size_t k = 0; k < plain.size(); ++k) {
      if (scanStopped()) return;
      measure(recipe, plain[k]);
      const double turn = plain[k].loop < 0 ? 0 : plain[k].seconds - plain[k].loop;
      if (turn >= 3) for (const auto& [at, note] : notes) if (at > notes.back().first - turn + 0.001) ++rounds[k][note];
      if (plain[k].loop < 0 && plain[k].seconds >= 5 && plain[k].seconds < 170) ends[k] = notes;
      if (turn >= 3) heard[k] = notes;
    }
    // One long list of patterns, where a number is only the place to begin at (many games by Probe and Krisalis): what goes round
    // with the same notes as an earlier one is that tune, begun further on.
    {
      const auto same = [&](size_t a, size_t b) {
        const double x = plain[a].seconds - plain[a].loop, y = plain[b].seconds - plain[b].loop;
        // (To the thousandth as long, from the same place on: the number's upper bits only change a voice.)
        if (machine->loose() && plain[a].loop >= 0 && plain[b].loop >= 0 && y >= 8 && std::fabs(plain[a].seconds - plain[b].seconds) < 0.0005 && std::fabs(plain[a].loop - plain[b].loop) < 0.0005) return true;
        if (rounds[a].size() < 4 || rounds[b].size() < 4 || std::fabs(x - y) > 0.01 + y * 0.0015) return false;
        int all = 0, off = 0;
        for (const auto& [note, n] : rounds[a]) { const auto k = rounds[b].find(note); all += n, off += std::abs(n - (k == rounds[b].end() ? 0 : k->second)); }
        for (const auto& [note, n] : rounds[b]) if (all += n; !rounds[a].count(note)) off += n;
        return all >= 24 && off * 25 <= all;
      };
      // (Those that end: the later one is the last part of the earlier one, but for its first second.)
      const auto tail = [&](size_t a, size_t b) {
        if (ends[a].size() < 16 || ends[b].size() < 16) return false;
        const double long_ = ends[b].back().first - ends[b].front().first - 1;
        if (long_ < 3 || long_ > ends[a].back().first - ends[a].front().first + 0.1) return false;
        std::map<uint32_t, int> count;
        int all = 0, off = 0;
        for (const auto& [at, note] : ends[a]) if (at > ends[a].back().first - long_) ++count[note], ++all;
        for (const auto& [at, note] : ends[b]) if (at > ends[b].back().first - long_) --count[note], ++all;
        for (const auto& [note, n] : count) off += std::abs(n);
        return all >= 24 && off * 20 <= all;
      };
      // (The later one may be the whole tune, and the earlier one the same without its beginning: Rockman World's. What stands
      // before its round is then not what the round ends with.)
      const auto opens = [&](size_t a, size_t b) {
        const double head = plain[a].loop, end = plain[a].seconds;
        if (head < plain[b].loop + 1.5) return false;
        std::map<uint32_t, int> count;
        int all = 0, off = 0;
        for (const auto& [at, note] : heard[a]) {
          if (at < head - 0.05) ++count[note], ++all;
          else if (at >= end - head && at < end - 0.05) --count[note], ++all;
        }
        for (const auto& [note, n] : count) off += std::abs(n);
        return all >= 24 && off * 4 > all;
      };
      std::vector<uint8_t> again(plain.size());
      size_t round = 0, known = 0;
      std::map<int, int> apart;  // how far from its twin
      for (size_t k = 0; k < plain.size(); ++k) {
        round += !rounds[k].empty() || !ends[k].empty();
        for (size_t l = 0; l < k && !again[k]; ++l) {
          if (again[l]) continue;
          if (same(l, k)) again[opens(k, l) ? l : k] = 1, ++apart[plain[k].number - plain[l].number];
          else again[k] = tail(l, k);
        }
      }
      // (Two songs that come again 32 numbers on: the player looks at the lower bits only, and the list is no longer than that.)
      if (machine->loose()) for (const int n : {8, 16, 32, 64, 128}) if (apart.count(n) && apart[n] >= 2) {
        for (size_t k = 0; k < plain.size(); ++k) again[k] |= plain[k].number >= n;
        break;
      }
      for (const uint8_t a : again) known += a;
      if (known >= 4 && known * 4 >= round || (machine->loose() && known)) {
        if (tell) say("  " + std::to_string(known) + " of " + std::to_string(plain.size()) + " are an earlier one begun further on");
        for (size_t k = plain.size(); k-- > 0;) if (again[k]) plain.erase(plain.begin() + long(k)), finds.songs[i].erase(finds.songs[i].begin() + long(k));
      }
    }
    // A function written in C is often told beside the number whether the song goes round (Koei's). When every song of a list
    // comes to an end, it is asked the other way.
    const int flag = recipe.in == 3 ? 7 : recipe.in == 1 ? 3 : 0;
    if (mode == 1 && flag && (recipe.mapper >> 57 & 1) && recipe.registers[flag] <= 1 && std::all_of(recipe.registers + recipe.in + 1, recipe.registers + flag, [](uint8_t v) { return !v; }) &&
        std::none_of(plain.begin(), plain.end(), [](const ChipSong& s) { return s.loop >= 0; })) {
      ChipRecipe other = recipe;
      other.registers[flag] ^= 1;
      std::vector<size_t> longest;
      for (size_t k = 0; k < plain.size(); ++k) if (plain[k].notes && plain[k].seconds >= 15 && plain[k].seconds < 90) longest.push_back(k);
      std::sort(longest.begin(), longest.end(), [&](size_t a, size_t b) { return plain[a].seconds < plain[b].seconds; });
      if (longest.size() > 4) longest.resize(4);
      size_t rounds = 0;
      for (const size_t k : longest) {
        ChipSong s = finds.songs[i][k];
        measure(other, s);
        rounds += s.loop >= 0;
      }
      if (longest.size() >= 3 && rounds >= 3) {
        if (tell) say("they go round when the function is told so");
        recipe = other, said = recipeText(recipe);
        for (size_t k = 0; k < plain.size() && !scanStopped(); ++k) {
          ChipSong s = finds.songs[i][k];
          measure(recipe, s);
          if (s.seconds >= plain[k].seconds * 0.8 || s.loop >= 0) plain[k] = s;
        }
      }
    }
    if (machine->loose()) looseEnds(plain, hasSuffix(rom, ".tap") || hasSuffix(rom, ".crt") || hasSuffix(rom, ".d64") || hasSuffix(rom, ".lnx") || hasSuffix(rom, ".lyx"));
    finds.songs[i] = std::move(plain);
    size_t place = 0;
    for (ChipSong& s : finds.songs[i]) {
      if (scanStopped()) return;
      // A song goes round, or has an end after more than a moment; an alarm goes round too, but quickly.
      // (Twenty seconds of a tune that then holds its last chord for ever are a song too.)
      s.music = s.notes && (s.loop >= 0 ? s.seconds - s.loop >= 3 || s.loop >= 20 : s.seconds >= 7.5);
      sung += s.music, weak = weak || (s.music && recipe.poke);
      s.seconds = std::min(660.0, std::round(s.seconds * 1000) / 1000);
      if (s.after == recipe.quiet) s.after = -1;
      if (tell) say("  " + songText(s));
      tracks.push_back(trackOf(entry.path, said, s, place++));
      if (mode == 1 && !recipe.poke && recipe.in == 8 && bytes) if (std::string name = filedName(*bytes, size_t(s.number)); !name.empty()) tracks.back().title = name;
    }
  }
  // (Commodore 64: only effects? Then once more without the ways they came by, as Giana Sisters' music has a function of its own.)
  // (And then only what it plays by itself: the search may have used up its time before it came to that. The Last Ninja.)
  // (A single tune got by changing a place proves nothing either.)
  if (machine->loose() == 2 && (!sung || (sung == 1 && weak)) && barred.empty() && !scanStopped()) {
    std::vector<uint32_t> ways;
    for (const ChipRecipe& r : finds.recipes) if (!r.free()) ways.push_back(r.where << 4 | uint32_t(r.poke ? r.once ? 14 : 15 : r.in));
    std::vector<Track> others;
    const auto sings = [&] { return std::any_of(others.begin(), others.end(), [](const Track& t) { return t.music; }); };
    if (!ways.empty() && !sung) {
      if (tell) say("no music: once more without " + std::to_string(ways.size()) + " ways");
      searchedTracks(container, entry, others, ways, who);
    }
    if (!sings() && !scanStopped()) {
      if (tell) say("no music: only what it plays by itself");
      others.clear();
      searchedTracks(container, entry, others, {kItself}, who);
    }
    if (sings()) tracks.erase(tracks.begin() + long(before), tracks.end()), tracks.insert(tracks.end(), others.begin(), others.end());
  }
  // Somebody presses the buttons, and that may end a title tune after its first notes. A game without a song: once more, and
  // nobody touches it.
  const auto song = [](const Track& t) { return t.music && (t.loops || double(t.samples) > 12.0 * t.sampleRate); };
  const bool disk = hasSuffix(rom, ".tap") || hasSuffix(rom, ".crt") || hasSuffix(rom, ".d64") || hasSuffix(rom, ".fds") || hasSuffix(rom, ".a26") || board;  // (ways of their own)
  if (!who && barred.empty() && !disk && !scanStopped() && std::none_of(tracks.begin() + long(before), tracks.end(), song) && playsAlone(*machine)) {
    if (tell) say("no song: once more, and nobody presses anything");
    std::vector<Track> others;
    searchedTracks(container, entry, others, {kItself}, kNobody);  // (what it plays by itself, and nothing asked for by number)
    if (std::any_of(others.begin(), others.end(), song)) tracks.insert(tracks.end(), others.begin(), others.end());
  }
}

void chipTracks(Container& container, const Entry& entry, std::vector<Track>& tracks) { searchedTracks(container, entry, tracks, {}); }

// --- The database ---

std::string chipWay(const std::string& path, std::string& song) {
  std::string rom, recipe;
  return split(path, rom, recipe, song) ? "chip " + rom + ":" + recipe + ":" : "";
}

bool followChips(Container& container, const std::string& way, std::vector<Track>& tracks) {
  const size_t one = way.find(':'), two = way.find(':', one + 1);
  if (two == std::string::npos) return false;
  const std::string rom = way.substr(5, one - 5), recipe = way.substr(one + 1, two - one - 1);
  ChipRecipe r;
  SnesRecipe snes;
  GbaRecipe gba;
  if (recipe == "xgm") {
    const auto* entry = container.find(rom);
    const auto whole = entry ? wholeOf(container.open(*entry)) : nullptr;
    if (!whole) return false;
    size_t place = 0;
    for (size_t at = two + 1; at < way.size(); ++place) {
      const size_t end = std::min(way.size(), way.find(',', at));
      ChipSong s;
      XgmSong x;
      if (!songFrom(way.substr(at, end - at), s) || !xgmAt(*whole, uint32_t(s.number) << 8, x)) return false;
      tracks.push_back(xgmTrack(rom, x, place));
      at = end + 1;
    }
    return true;
  }
  if (!container.find(rom) || !(hasSuffix(rom, ".sfc") ? recipeFrom(recipe, snes) : hasSuffix(rom, ".gba") ? recipeFrom(recipe, gba) : recipeFrom(recipe, r))) return false;
  size_t place = 0;
  std::shared_ptr<const std::vector<uint8_t>> cartridge;
  std::string said = recipe;
  double second = 0;
  if (!r.exact) {
    cartridge = wholeOf(container.open(*container.find(rom)));
    const auto machine = cartridge ? machineFor(rom, cartridge, modeOf(rom, r)) : nullptr;
    if (!machine) return false;
    second = machine->clocksASecond();
    ChipRecipe right = r;
    right.exact = true, said = recipeText(right);
  }
  for (size_t at = two + 1; at < way.size(); ++place) {
    const size_t end = std::min(way.size(), way.find(',', at));
    ChipSong s;
    if (!songFrom(way.substr(at, end - at), s)) return false;
    if (second) chipRight(r, second, s);
    tracks.push_back(trackOf(rom, said, s, place));
    if (!r.poke && r.in == 8 && hasSuffix(rom, ".md")) {
      if (!cartridge) cartridge = wholeOf(container.open(*container.find(rom)));
      if (std::string name = cartridge ? filedName(*cartridge, size_t(s.number)) : std::string(); !name.empty()) tracks.back().title = name;
    }
    at = end + 1;
  }
  return true;
}


} // namespace gamemusic
