// Which game is this? What a disc or cartridge says of itself: its number, region and version, and two numbers made from
// what is on it, one for this very release and one shared by the same game's other releases. Nothing here looks at the
// name of the file, which can say anything.
#include "boards.h"
#include "../chips/snes.h"
#include "identity.h"

#include <zlib.h>

#include <algorithm>
#include <cstring>
#include <fstream>

namespace gamemusic {

namespace {

struct Hash {
  uint64_t value = 1469598103934665603u;
  void add(const void* data, size_t size) {
    for (size_t i = 0; i < size; ++i) value = (value ^ static_cast<const uint8_t*>(data)[i]) * 1099511628211u;
  }
  std::string text() const {
    char out[20];
    std::snprintf(out, sizeof out, "%016llx", static_cast<unsigned long long>(value));
    return out;
  }
};

bool insideAnother(Container& container, const std::string& path) {
  for (size_t at = path.find('/'); at != std::string::npos; at = path.find('/', at + 1)) if (container.find(path.substr(0, at))) return true;
  return false;
}

// Only what the disc itself lists: which archives can be looked into changes as this reader learns.
std::vector<const Entry*> ownFiles(Container& container) {
  std::vector<const Entry*> own;
  // (&&systemdata/: the disc's own program, shown by this reader as a file, which the disc does not list.)
  for (const Entry& e : container.files())
    if (madeUp(e.path, true) == std::string::npos && e.path.rfind("&&systemdata/", 0) != 0 && !insideAnother(container, e.path)) own.push_back(&e);
  std::sort(own.begin(), own.end(), [](const Entry* a, const Entry* b) { return a->path < b->path; });
  return own;
}

std::string textOf(Container& container, const char* name, size_t most) {
  const Entry* e = container.find(name);
  auto source = e ? container.open(*e) : nullptr;
  std::string text(source ? size_t(std::min<int64_t>(source->size(), int64_t(most))) : 0, 0);
  if (text.empty() || !source->read(0, text.data(), text.size())) text.clear();
  return text;
}

std::string only(const std::string& text) {
  std::string out;
  for (char c : text) if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '.') out += c;
  return out;
}

// "SLUS_210.07;1" reads SLUS-21007, the way it is printed on the disc.
std::string sonyNumber(const std::string& name) {
  std::string letters, digits;
  for (char c : name) {
    if (std::isalpha(static_cast<unsigned char>(c)) && digits.empty()) letters += char(std::toupper(static_cast<unsigned char>(c)));
    else if (std::isdigit(static_cast<unsigned char>(c))) digits += c;
    else if (c == ';') break;
  }
  return letters.size() == 4 && digits.size() == 5 ? letters + "-" + digits : only(name);
}

std::string sonyRegion(const std::string& serial) {
  if (serial.size() < 4) return {};
  const std::string two = serial.substr(0, 2);
  if (two != "SL" && two != "SC" && two != "UL" && two != "UC" && two != "BL" && two != "BC" && two != "NP") return {};
  switch (serial[2]) {
    case 'U': return "USA";
    case 'E': return "Europe";
    case 'P': case 'J': return "Japan";
    case 'K': return "Korea";
    case 'A': return "Asia";
    default: return {};
  }
}

// The last letter of a Nintendo game code.
std::string nintendoRegion(char c) {
  switch (c) {
    case 'E': case 'N': return "USA";
    case 'J': return "Japan";
    case 'P': case 'X': case 'Y': case 'Z': return "Europe";
    case 'D': return "Germany";
    case 'F': return "France";
    case 'I': return "Italy";
    case 'S': return "Spain";
    case 'H': return "Netherlands";
    case 'U': return "Australia";
    case 'K': case 'Q': case 'T': return "Korea";
    case 'B': return "Brazil";
    case 'C': return "China";
    case 'A': case 'O': case 'W': return "World";
    default: return {};
  }
}

std::string hex(const uint8_t* data, size_t size) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  for (size_t i = 0; i < size; ++i) out += digits[data[i] >> 4], out += digits[data[i] & 15];
  return out;
}

void addId(GameIdentity& id, const std::string& one) { id.ids += (id.ids.empty() ? "" : ";") + one; }

void fromSector(const std::vector<uint8_t>& b, GameIdentity& id);

void wholeCrc(Container& container, const char* name, int64_t skip, GameIdentity& id, int64_t most = 16 << 20) {
  const Entry* e = container.find(name);
  auto source = e && e->size <= most && e->size > skip ? container.open(*e) : nullptr;
  std::vector<uint8_t> all(source ? size_t(e->size - skip) : 0);
  if (all.empty() || !source->read(skip, all.data(), all.size())) return;
  char text[20];
  std::snprintf(text, sizeof text, "crc32=%08lx", static_cast<unsigned long>(crc32(0, all.data(), uInt(all.size()))));
  addId(id, text);
}

// The beginning of the game's own file, for what the list of files does not show.
void fromFile(const std::string& path, GameIdentity& id) {
  std::ifstream in(path, std::ios::binary);
  std::vector<uint8_t> b(0x400);
  in.read(reinterpret_cast<char*>(b.data()), std::streamsize(b.size()));
  if (in.gcount() < 0x200) return;
  auto is = [&](size_t at, const char* what, size_t n) { return std::memcmp(&b[at], what, n) == 0; };
  if (is(0, "MComprHD", 8) && b[15] == 5) {
    // The SHA-1 of everything in it, before packing: the same for every CHD made of one disc. Made with "createdvd" it is
    // the SHA-1 of the .iso, as Redump lists it.
    addId(id, (b[62] == 0x08 && b[63] == 0 ? "sha1=" : "chd=") + hex(&b[64], 20));
    return;
  }
  // GameCube and Wii: the disc's first bytes, which WIA and RVZ keep a copy of.
  for (const size_t at : {size_t(0), size_t(0x58), size_t(0x200)}) {
    const bool wii = is(at + 0x18, "\x5D\x1C\x9E\xA3", 4), cube = is(at + 0x1C, "\xC2\x33\x9F\x3D", 4);
    if (!wii && !cube) continue;
    id.console = wii ? "wii" : "gc", id.serial = only(std::string(reinterpret_cast<const char*>(&b[at]), 6));
    if (id.serial.size() >= 4) id.region = nintendoRegion(id.serial[3]), id.family = id.console + ":" + id.serial.substr(0, 3);
    id.version = "1." + std::to_string(b[at + 7]);
    return;
  }
  if (extensionOf(path) == "nds" && is(0xC0, "\x24\xFF\xAE\x51", 4)) {
    id.console = "nds", id.serial = only(std::string(reinterpret_cast<const char*>(&b[12]), 4));
    if (id.serial.size() == 4) id.region = nintendoRegion(id.serial[3]), id.family = "nds:" + id.serial.substr(0, 3);
    id.version = "1." + std::to_string(b[0x1E]);
    return;
  }
  fromSector(b, id);
}

// Saturn and Dreamcast, from the first sector (behind 16 bytes in a raw one).
void fromSector(const std::vector<uint8_t>& b, GameIdentity& id) {
  auto is = [&](size_t at, const char* what, size_t n) { return std::memcmp(&b[at], what, n) == 0; };
  for (const size_t at : {size_t(0), size_t(16)}) {
    if (is(at, "SEGA SEGASATURN", 15)) {
      id.console = "saturn", id.serial = only(std::string(reinterpret_cast<const char*>(&b[at + 0x20]), 10)), id.version = only(std::string(reinterpret_cast<const char*>(&b[at + 0x2B]), 5));
    } else if (is(at, "SEGA SEGAKATANA", 15)) {
      id.console = "dreamcast", id.serial = only(std::string(reinterpret_cast<const char*>(&b[at + 0x40]), 10)), id.version = only(std::string(reinterpret_cast<const char*>(&b[at + 0x4B]), 5));
    }
  }
}

} // namespace

std::string gamePrint(Container& container) {
  Hash hash;
  if (const auto dos = container.notes.find("dos"); dos != container.notes.end() && dos->second) {
    const std::string& signs = *static_cast<const std::string*>(dos->second.get());
    hash.add(signs.data(), signs.size());
    return hash.text();
  }
  if (const auto disk = container.notes.find("amiga"); disk != container.notes.end() && disk->second) {
    const std::string& sign = *static_cast<const std::string*>(disk->second.get());
    hash.add(sign.data(), sign.size());
    return hash.text();
  }
  auto own = ownFiles(container);
  // (A C64 disk or cassette under its second name, for loading it another way, is no file of its own.)
  own.erase(std::remove_if(own.begin(), own.end(), [](const Entry* e) { return e->path.rfind("rom.on.", 0) == 0; }), own.end());
  if (own.empty()) return {};
  for (const Entry* e : own) {
    const std::string name = lowerCase(e->path) + ":" + std::to_string(e->size) + ":" + std::to_string(e->offset) + "\n";
    hash.add(name.data(), name.size());
  }
  if (own.size() <= 3) {
    // A cartridge is one file: what is in it has to say which.
    for (const Entry* e : own) {
      auto source = container.open(*e);
      uint8_t piece[4096], mark[4] = {};
      // An N64 cartridge comes in three byte orders (.z64, .v64, .n64): one game all the same, told as in a .z64.
      const bool n64 = e->path == "rom.n64" && source && source->read(0, mark, 4);
      const int step = n64 && mark[0] == 0x37 ? 1 : n64 && mark[0] == 0x40 ? 3 : 0;
      for (int64_t at : {int64_t(0), e->size / 2, e->size - int64_t(sizeof piece)}) {
        if (!source || at < 0 || !source->read(at, piece, sizeof piece)) continue;
        if (step == 1) for (size_t i = 0; i < sizeof piece; i += 2) std::swap(piece[i], piece[i + 1]);
        if (step == 3) for (size_t i = 0; i < sizeof piece; i += 4) std::reverse(piece + i, piece + i + 4);
        hash.add(piece, sizeof piece);
      }
      // (Atari 2600 games may be smaller than such a piece.)
      if (source && e->path == "rom.a26" && e->size < int64_t(sizeof piece) && source->read(0, piece, size_t(e->size))) hash.add(piece, size_t(e->size));
    }
  }
  return hash.text();
}

GameIdentity gameIdentity(Container& container) {
  GameIdentity id;
  id.print = gamePrint(container);
  if (container.notes.count("dos") || container.notes.count("amiga")) {
    id.console = !container.notes.count("amiga") ? "dos" : std::strcmp(container.format(), "Jaguar") == 0 ? "jaguar" : "amiga";
    return id;
  }
  if (const std::string boot = textOf(container, "SYSTEM.CNF", 512); !boot.empty()) {
    id.console = boot.find("BOOT2") != std::string::npos ? "ps2" : "psx";
    const size_t from = boot.find("cdrom");
    if (from != std::string::npos) {
      const size_t end = boot.find_first_of(";\r\n", from), name = boot.find_last_of(":\\/", end - 1);
      if (end != std::string::npos && name != std::string::npos && name >= from) id.serial = sonyNumber(boot.substr(name + 1, end - name - 1));
    }
    id.region = sonyRegion(id.serial);
    if (const size_t at = boot.find("VER"); at != std::string::npos) {
      const size_t is = boot.find('=', at), end = boot.find_first_of("\r\n", at);
      if (is != std::string::npos && is < end) id.version = only(boot.substr(is + 1, (end == std::string::npos ? boot.size() : end) - is - 1));
    }
  } else if (const Entry* disk = container.find("rom.n64"); disk && disk->size == 0x3DEC800) {
    // A 64DD disk: its code and version stand in the fifteenth block of the system's part.
    id.console = "n64dd";
    char b[5] = {};
    if (auto source = container.open(*disk); source && source->read(0x43670, b, sizeof b)) {
      for (int i = 0; i < 4; ++i) if (std::isalnum(uint8_t(b[i]))) id.serial += b[i];
      if (id.serial.size() == 4) id.region = nintendoRegion(id.serial[3]), id.family = "n64dd:" + id.serial.substr(0, 3);
      id.version = "1." + std::to_string(uint8_t(b[4]));
      std::vector<uint8_t> all(size_t(disk->size));
      if (source->read(0, all.data(), all.size())) {
        char text[20];
        std::snprintf(text, sizeof text, "crc32=%08lx", static_cast<unsigned long>(crc32(0, all.data(), uInt(all.size()))));
        addId(id, text);
      }
    }
  } else if (const std::string rom = textOf(container, "rom.n64", 0x40); rom.size() == 0x40) {
    id.console = "n64";
    // Read as it lies: the three byte orders of N64 dumps differ in their first byte.
    const int order = uint8_t(rom[0]) == 0x80 ? 0 : uint8_t(rom[0]) == 0x37 ? 1 : 3;
    auto at = [&](int i) { return rom[size_t(i ^ order)]; };
    for (int i = 0x3B; i <= 0x3E; ++i) if (std::isalnum(uint8_t(at(i)))) id.serial += at(i);
    if (id.serial.size() == 4) id.region = nintendoRegion(id.serial[3]), id.family = "n64:" + id.serial.substr(0, 3);
    id.version = "1." + std::to_string(uint8_t(at(0x3F)));
    const Entry* e = container.find("rom.n64");
    if (auto source = e->size <= (64 << 20) ? container.open(*e) : nullptr) {
      // Its CRC-32 in the cartridge's own order, as No-Intro lists it.
      std::vector<uint8_t> all(size_t(e->size) & ~size_t(3));
      if (source->read(0, all.data(), all.size())) {
        if (order == 1) for (size_t i = 0; i + 1 < all.size(); i += 2) std::swap(all[i], all[i + 1]);
        else if (order == 3) for (size_t i = 0; i + 3 < all.size(); i += 4) std::swap(all[i], all[i + 3]), std::swap(all[i + 1], all[i + 2]);
        char text[20];
        std::snprintf(text, sizeof text, "crc32=%08lx", static_cast<unsigned long>(crc32(0, all.data(), uInt(all.size()))));
        addId(id, text);
      }
    }
  } else if (const std::string head = textOf(container, "rom.gb", 0x150); head.size() == 0x150) {
    auto at = [&](int i) { return uint8_t(head[size_t(i)]); };
    id.console = at(0x143) & 0x80 ? "gbc" : "gb";
    // Four letters behind the title since the Color; before that, the title is all there is.
    std::string code;
    if (at(0x143) & 0x80) for (int i = 0x13F; i <= 0x142; ++i) if (std::isupper(at(i)) || std::isdigit(at(i))) code += char(at(i));
    std::string title;
    for (int i = 0x134; i < (code.size() == 4 ? 0x13F : 0x143) && at(i); ++i) if (std::isalnum(at(i))) title += char(std::tolower(at(i)));
    if (code.size() == 4) id.serial = code, id.region = nintendoRegion(code[3]);
    if (id.region.empty()) id.region = at(0x14A) ? "" : "Japan";
    if (!title.empty()) id.family = id.console + ":" + title;
    id.version = "1." + std::to_string(at(0x14C));
    wholeCrc(container, "rom.gb", 0, id);
  } else if (container.find("rom.md") || container.find("rom.32x")) {
    const char* rom = container.find("rom.md") ? "rom.md" : "rom.32x";
    // The Genesis (and the 32X): its serial ("GM 00001009-00") and regions in its head, and the whole file's CRC-32.
    const std::string head = textOf(container, rom, 0x200);
    id.console = rom[4] == 'm' ? "genesis" : "32x";
    if (head.size() == 0x200) {
      for (size_t i = 0x183; i < 0x18E; ++i) if (std::isalnum(uint8_t(head[i])) || head[i] == '-') id.serial += head[i];
      while (!id.serial.empty() && id.serial.back() == '-') id.serial.pop_back();
      for (size_t i = 0x1F0; i < 0x1F3; ++i) if (std::isalpha(uint8_t(head[i]))) id.region += head[i];
    }
    wholeCrc(container, rom, 0, id);
  } else if (const Entry* virtualBoy = container.find("rom.vb")) {
    // Its code and version stand near the end, before the processor's own table of ways in.
    id.console = "vb";
    char h[5] = {};
    if (auto source = container.open(*virtualBoy); source && source->read(virtualBoy->size - 0x205, h, sizeof h)) {
      for (int i = 0; i < 4; ++i) if (std::isupper(uint8_t(h[i])) || std::isdigit(uint8_t(h[i]))) id.serial += h[i];
      if (id.serial.size() == 4) id.region = nintendoRegion(id.serial[3]), id.family = "vb:" + id.serial.substr(0, 3);
      id.version = "1." + std::to_string(uint8_t(h[4]));
    }
    wholeCrc(container, "rom.vb", 0, id);
  } else if (const Entry* swan = container.find("rom.ws")) {
    // Its last ten bytes: the maker, whether it needs the Color, the game's number, its version.
    id.console = "ws";
    uint8_t h[10] = {};
    if (auto source = container.open(*swan); source && source->read(swan->size - 10, h, sizeof h)) {
      if (h[1] & 1) id.console = "wsc";
      char text[16];
      std::snprintf(text, sizeof text, "%02X%02X", h[0], h[2]);
      id.serial = text, id.version = "1." + std::to_string(h[3] & 0x7F);
    }
    wholeCrc(container, "rom.ws", 0, id);
  } else if (const Entry* pocket = container.find("rom.ngp")) {
    // Its head: the game's number (0x20), its version, whether it is for the Color, its name.
    id.console = "ngp";
    uint8_t h[16] = {};
    if (auto source = container.open(*pocket); source && source->read(0x20, h, sizeof h)) {
      if (h[3] == 0x10) id.console = "ngpc";
      char text[16];
      std::snprintf(text, sizeof text, "%02X%02X", h[1], h[0]);
      id.serial = text, id.version = "1." + std::to_string(h[2]);
    }
    wholeCrc(container, "rom.ngp", 0, id);
  } else if (const auto& files = container.files(); files.size() == 1 && boardFile(files[0].path)) {
    id.console = files[0].path == "neogeo.brd" ? "neogeo" : "arcade";
    wholeCrc(container, files[0].path.c_str(), 0, id, 64 << 20);  // (of the sound processor's program and samples: the same in most of a game's sets)
  } else if (container.find("rom.avr")) {
    id.console = "arduboy";
    wholeCrc(container, "rom.avr", 0, id);
  } else if (container.find("rom.p8")) {
    id.console = "pico8";
    wholeCrc(container, "rom.p8", 0, id);  // (of the cart's memory: the same for the picture and the text of it)
  } else if (const Entry* card = container.find("rom.pce") ? container.find("rom.pce") : container.find("rom.sgx")) {
    id.console = card->path == "rom.pce" ? "pce" : "sgx";
    wholeCrc(container, card->path.c_str(), card->size % 0x2000 == 512 ? 512 : 0, id);  // (without what a copier put in front)
  } else if (const auto& one = container.files(); (one.size() == 1 || (one.size() == 2 && one[1].path.rfind("rom.on.", 0) == 0)) && homeMachine(one[0].path)) {
    const HomeMachine& home = *homeMachine(one[0].path);
    id.console = home.console;
    const std::string front = home.head ? textOf(container, home.file, home.head) : std::string();
    wholeCrc(container, home.file, home.head && front.find(home.mark) != std::string::npos ? home.head : 0, id);
  } else if (container.find("rom.msx") || container.find("rom.col")) {
    id.console = container.find("rom.msx") ? "msx" : "coleco";
    wholeCrc(container, container.find("rom.msx") ? "rom.msx" : "rom.col", 0, id);
  } else if (container.find("rom.sms") || container.find("rom.gg") || container.find("rom.sg")) {
    // Sega's 8-bit cartridges: the whole file's CRC-32 is what No-Intro lists.
    const char* name = container.find("rom.sms") ? "rom.sms" : container.find("rom.gg") ? "rom.gg" : "rom.sg";
    id.console = name[4] == 's' && name[5] == 'm' ? "sms" : name[4] == 'g' ? "gg" : "sg1000";
    wholeCrc(container, name, 0, id);
  } else if (const std::string disk = textOf(container, "rom.fds", 16); disk.size() == 16) {
    id.console = "fds";
    wholeCrc(container, "rom.fds", disk.compare(0, 4, "FDS\x1A") == 0 ? 16 : 0, id);  // (No-Intro lists disks without fwNES's 16 bytes)
  } else if (const std::string ines = textOf(container, "rom.nes", 16); ines.size() == 16) {
    id.console = "nes";
    wholeCrc(container, "rom.nes", 16, id);  // (without the 16 bytes a dumper put in front, as No-Intro lists it)
  } else if (const std::string cart = textOf(container, "rom.gba", 0xC0); cart.size() == 0xC0 && uint8_t(cart[0xB2]) == 0x96) {
    id.console = "gba";
    std::string code, title;
    for (size_t i = 0xAC; i < 0xB0; ++i) if (std::isupper(uint8_t(cart[i])) || std::isdigit(uint8_t(cart[i]))) code += cart[i];
    for (size_t i = 0xA0; i < 0xAC && cart[i]; ++i) if (std::isalnum(uint8_t(cart[i]))) title += char(std::tolower(uint8_t(cart[i])));
    if (code.size() == 4) id.serial = code, id.region = nintendoRegion(code[3]);
    if (code.size() == 4) id.family = "gba:" + code.substr(0, 3);
    else if (!title.empty()) id.family = "gba:" + title;
    id.version = "1." + std::to_string(uint8_t(cart[0xBC]));
    wholeCrc(container, "rom.gba", 0, id);
  } else if (const Entry* cartridge = container.find("rom.sfc")) {
    id.console = "snes";
    const size_t skip = snesCopier(size_t(cartridge->size));
    std::vector<uint8_t> all(size_t(cartridge->size));
    const auto source = container.open(*cartridge);
    const int64_t at = source && source->read(0, all.data(), all.size()) ? snesHeader(all.data() + skip, all.size() - skip) : -1;
    if (at >= 0) {
      // Four letters in front of the title in later games; before that, the title is all there is.
      const uint8_t* h = all.data() + skip + at;
      std::string code, title;
      if (h[0x1A] == 0x33) for (int i = -14; i < -10; ++i) if (std::isupper(h[i]) || std::isdigit(h[i])) code += char(h[i]);
      for (int i = 0; i < 21; ++i) if (std::isalnum(h[i])) title += char(std::tolower(h[i]));
      static const char* const regions[] = {"Japan", "USA", "Europe", "Sweden", "Finland", "Denmark", "France", "Netherlands", "Spain", "Germany", "Italy", "China", "Indonesia", "South Korea", "", "Canada", "Brazil", "Australia"};
      if (code.size() == 4) id.serial = code;
      if (h[0x19] < 18) id.region = regions[h[0x19]];
      if (!title.empty()) id.family = "snes:" + title;
      id.version = "1." + std::to_string(h[0x1B]);
    }
    wholeCrc(container, "rom.sfc", int(skip), id);
  } else if (const std::string umd = textOf(container, "UMD_DATA.BIN", 64); !umd.empty()) {
    id.console = "psp", id.serial = only(umd.substr(0, umd.find('|'))), id.region = sonyRegion(id.serial);
  }
  if (id.family.empty()) {
    // The same game sold elsewhere: mostly the same names on the disc, other sizes and another program.
    Hash names;
    int count = 0;
    for (const Entry* e : ownFiles(container)) {
      const std::string name = lowerCase(e->path.substr(e->path.find_last_of('/') + 1));
      if (name == "system.cnf" || (name.size() > 5 && name[0] == 's' && (name[1] == 'l' || name[1] == 'c') && (name[4] == '_' || name[4] == '-') && std::isdigit(static_cast<unsigned char>(name[5])))) continue;
      const std::string line = lowerCase(e->path) + "\n";
      names.add(line.data(), line.size()), ++count;
    }
    if (count >= 8) id.family = names.text();
  }
  const auto path = container.notes.find("path");
  if (path != container.notes.end() && path->second) fromFile(*static_cast<const std::string*>(path->second.get()), id);
  if (const auto image = id.console.empty() ? container.image() : nullptr) {
    std::vector<uint8_t> b(0x200);
    if (image->read(0, b.data(), b.size())) fromSector(b, id);
  }
  return id;
}

} // namespace gamemusic
