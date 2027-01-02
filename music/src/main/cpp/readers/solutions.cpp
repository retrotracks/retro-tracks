#include "dos.h"
#include "solutions.h"
#include "answers.h"

#include "../gamemusic/n64_music.h"

#include "Lzma2Dec.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <unordered_map>
#ifdef _WIN32
#include <fstream>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace gamemusic {

// solutions_data.cpp, written by tools/soundtracks/solutions.py
extern const char kSolutionData[];       // LZMA2
extern const size_t kSolutionData_, kSolutionText_;  // packed, unpacked
extern const int kDatabase[5];                       // its version, games, games with music, songs, names

namespace {

std::atomic<bool> gUse{true};

std::vector<std::string> split(const std::string& text, char at) {
  std::vector<std::string> parts;
  size_t from = 0;
  for (size_t to; (to = text.find(at, from)) != std::string::npos; from = to + 1) parts.push_back(text.substr(from, to - from));
  parts.push_back(text.substr(from));
  return parts;
}

int readerOf(const std::string& note) { return note.size() > 1 && note[0] == 'r' ? std::atoi(note.c_str() + 1) : 0; }

bool number(const std::string& text, int64_t most, int base = 10) {
  if (text.empty() || text.size() > 15) return false;
  for (char c : text) if (base == 16 ? !std::isxdigit(static_cast<unsigned char>(c)) : !std::isdigit(static_cast<unsigned char>(c))) return false;
  return std::strtoll(text.c_str(), nullptr, base) <= most;
}

// Is this a line this reader can follow? Lines come from other people too: every place is looked at before it is used,
// and what is not of the known ways is refused as a whole.
bool sound(const std::vector<std::string>& parts) {
  if (parts.size() < 8 || parts.size() > 20 || parts[0].size() != 16 || !number(parts[0].substr(0, 8), INT64_MAX, 16) || !number(parts[0].substr(8), INT64_MAX, 16)) return false;
  if (parts[1].empty() || parts[1].size() > 12 || parts[2].size() > 24 || parts[3].size() > 250 || !number(parts[4], 5000) || !number(parts[5], 5000)) return false;
  if (parts[4] == "0" || parts[6].empty()) return false;
  for (const std::string& way : split(parts[6], '|')) {
    const size_t space = way.find(' ');
    const std::string kind = way.substr(0, space);
    if (way == "scores" || way == "saturn" || way == "dos") continue;
    if (kind == "n64" && way.size() < 4000 && way.find('/') != std::string::npos) continue;  // (told for people: the cartridge is read whole)
    if (space == std::string::npos || way.size() < space + 3) return false;
    const auto in = split(way.substr(space + 1), ':');
    if (in[0].empty() || in[0].size() > 600) return false;
    if (kind == "engine" || kind == "files") {
      if (in.size() != 1) return false;
    } else if (kind == "carved") {
      if (in.size() != 2) return false;
      for (const std::string& place : split(in[1], ',')) {
        const size_t dash = place.find('-'), dot = place.find('.');
        if (dash == std::string::npos || dot == std::string::npos || dot < dash || place.size() - dot > 12 || place.find('/') != std::string::npos) return false;
        if (!number(place.substr(0, dash), int64_t(1) << 40) || !number(place.substr(dash + 1, dot - dash - 1), int64_t(1) << 40)) return false;
      }
    } else if (kind == "notes") {
      if (in.size() != 2) return false;
      for (const std::string& place : split(in[1], ',')) {
        if (place.empty() || place.size() > 400 || std::string("qsnvkhtbcdewm").find(place[0]) == std::string::npos || place.find_first_not_of("0123456789abcdefhkmnqstvw~-#") != std::string::npos) return false;
      }
    } else if (kind == "chip") {
      // What calls the song, then the songs: "m12..50781.1596" (kind and number . after . how long . where it goes round).
      if (in.size() != 3 || in[1].size() > 200 || in[2].size() > 12000 || (split(in[1], '.').size() != 11 && !(in[0] == "rom.md" && in[1] == "xgm") && !(in[0] == "rom.sfc" && (split(in[1], '.').size() == 5 || split(in[1], '.').size() == 7 || split(in[1], '.').size() == 10)) && !((in[0] == "rom.sfc" || in[0] == "rom.gba") && split(in[1], '.').size() == 8)) || (in[1] != "xgm" && in[1].find_first_not_of("0123456789abcdef.") != std::string::npos)) return false;
      for (const std::string& song : split(in[2], ',')) {
        // ("m12=14+27@90..50781.1596": a number that stands for several questions.)
        const size_t from = song.find('='), to = from == std::string::npos ? from : song.find('.', from);
        if (from != std::string::npos && (to == std::string::npos || to - from > 900 || song.find_first_not_of("0123456789abcdef+@^!_", from + 1) < to)) return false;
        const std::string plain = from == std::string::npos ? song : song.substr(0, from) + song.substr(to);
        if (plain.size() < 4 || plain.size() > 60 || (plain[0] != 'm' && plain[0] != 's') || plain.find_first_not_of("0123456789.-", 1) != std::string::npos || split(plain, '.').size() < 3) return false;
      }
    } else if (kind == "raw") {
      if (in.size() != 3) return false;
      char codec = 0;
      int rate = 0, channels = 0, block = 0;
      long long period = 0, skip = 0;
      const int said = std::sscanf(in[1].c_str(), "%c%dx%di%dk%lld+%lld", &codec, &rate, &channels, &block, &period, &skip);
      if (said < 4 || rate < 1000 || rate > 192000 || channels < 1 || channels > 8 || block < 0 || block > (4 << 20) || period < 0 || period > (8 << 20) || skip < 0 || skip > (8 << 20)) return false;
      for (const std::string& place : split(in[2], ',')) {
        const size_t plus = place.find('+'), mark = place.find('#'), end = plus == std::string::npos ? plus : place.find_first_of("ln=st#", plus);  // (its loop and the rest behind its size)
        if (plus == std::string::npos || !number(place.substr(0, plus), int64_t(1) << 40, 16) || !number(place.substr(plus + 1, end == std::string::npos ? end : end - plus - 1), int64_t(1) << 40, 16)) return false;
        if (end != std::string::npos && place.find_first_not_of("0123456789abcdefln=st#-", end) != std::string::npos) return false;
        if (mark != std::string::npos && !number(place.substr(mark + 1), 1000000)) return false;
      }
    } else {
      return false;
    }
  }
  return true;
}

// Lines by print, and by family; a line is only taken apart when its game turns up.
struct Book {
  std::unordered_map<std::string, std::string> lines, families;  // families: the print of the release that gave most
  std::unordered_map<std::string, int> given;                    // the songs of that release
  std::unordered_map<std::string, std::vector<std::string>> moves;  // by print: songs moved by hand
  std::unordered_map<std::string, std::string> names;               // by print: real names of songs (knownNames())
  std::set<std::string> loose;                                      // game codes that only homebrew has
  std::set<std::string> altered;                                    // prints of hacks and pirate copies
  std::unordered_map<std::string, int> players;                     // by print: the older player a game keeps (playerVersion())
  std::unordered_map<std::string, std::string> roms;                // console:crc32 of a cartridge without its file's head -> print
  bool putMove(const std::string& line) {
    const auto parts = split(line, '\t');
    if (line.size() > 2000 || parts.size() < 9 || parts[1].size() != 16 || (parts[4] != "m" && parts[4] != "s" && parts[4] != "j" && parts[4] != "x")) return false;
    auto& mine = moves[parts[1]];
    if (std::find(mine.begin(), mine.end(), line) != mine.end()) return false;
    mine.push_back(line);
    return true;
  }
  bool put(const std::string& line, bool check, std::string* kept = nullptr) {
    const auto parts = split(line, '\t');
    if (check ? !sound(parts) : parts.size() < 8) return false;
    const int music = std::atoi(parts[4].c_str()), reader = readerOf(parts[7]);
    // "Nothing" or "little" said by a reader that knew less is no answer.
    if (music < kLittle && reader < readerFor(parts[1])) return false;
    if (const auto was = lines.find(parts[0]); was != lines.end()) {
      const auto old = split(was->second, '\t');
      const int had = std::atoi(old[4].c_str());
      if (had >= music) return false;
    }
    lines[parts[0]] = line;
    if (parts.size() > 13 && parts[13].size() == 8) {
      std::string& print = roms[parts[1] + ":" + parts[13]];
      if (const auto was = lines.find(print); print.empty() || was == lines.end() || std::atoi(split(was->second, '\t')[4].c_str()) < music) print = parts[0];
    }
    if (parts.size() > 12 && !parts[12].empty()) {
      if (music > given[parts[12]]) given[parts[12]] = music, families[parts[12]] = parts[0];
    }
    if (kept) *kept = line;
    return true;
  }
  void putAll(const std::string& text, bool check, std::vector<std::string>* taken, int* count) {
    for (size_t from = 0; from < text.size();) {
      size_t to = text.find('\n', from);
      if (to == std::string::npos) to = text.size();
      std::string line = text.substr(from, to - from), kept;
      from = to + 1;
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.empty() || line[0] == '#' || line.size() > (4 << 20)) continue;
      if (line.rfind("@name\t", 0) == 0) {
        // (Only from this build: print, seconds, the reader's name, the real one.)
        if (!check && line.size() > 24) names[line.substr(6, 16)] += line.substr(23) + "\n";
        continue;
      }
      if (line.rfind("@hack\t", 0) == 0) {
        if (!check && line.size() == 22) altered.insert(line.substr(6));
        continue;
      }
      if (line.rfind("@loose\t", 0) == 0) {
        if (!check) loose.insert(line.substr(7));
        continue;
      }
      if (line.rfind("@player\t", 0) == 0) {
        if (!check && line.size() > 25) players[line.substr(8, 16)] = std::atoi(line.c_str() + 25);
        continue;
      }
      if (line.rfind("@move\t", 0) == 0) {
        if (!putMove(line)) continue;
        kept = std::move(line);
      } else if (!put(line, check, &kept)) {
        continue;
      }
      if (count) ++*count;
      if (taken) taken->push_back(std::move(kept));
    }
  }
};

bool readBook(Book& book, const void* packed, size_t size, size_t plain) {
  if (!plain || plain > (size_t(512) << 20)) return false;
  std::string text(plain, '\0');
  static const ISzAlloc memory{[](ISzAllocPtr, size_t n) { return std::malloc(n); }, [](ISzAllocPtr, void* p) { std::free(p); }};
  SizeT got = plain, in = size;
  ELzmaStatus status;
  if (Lzma2Decode(reinterpret_cast<Byte*>(text.data()), &got, static_cast<const Byte*>(packed), &in, 40, LZMA_FINISH_ANY, &status, &memory) != SZ_OK || got != plain) return false;
  book.putAll(text, false, nullptr, nullptr);
  return true;
}

// (Read when it is first asked for. When a newer database takes its place it stays in memory: someone may be reading it.)
std::mutex gBookLock;
std::atomic<const Book*> gBook{nullptr};
struct FileBase { const uint8_t* packed = nullptr; size_t size = 0, plain = 0; DatabaseInfo info; } gFile;
const Book& built() {
  if (const Book* book = gBook.load()) return *book;
  std::lock_guard lock(gBookLock);
  if (const Book* book = gBook.load()) return *book;
  auto* book = new Book;
  if (!gFile.packed || !readBook(*book, gFile.packed, gFile.size, gFile.plain)) *book = {}, readBook(*book, kSolutionData, kSolutionData_, kSolutionText_);
  gBook.store(book);
  return *book;
}

// The whole file, for good: as pages of the file where the system can do that.
const uint8_t* wholeFile(const std::string& path, size_t& size) {
#ifdef _WIN32
  std::ifstream in(path, std::ios::binary);
  auto* all = new std::string((std::istreambuf_iterator<char>(in)), {});
  size = all->size();
  return reinterpret_cast<const uint8_t*>(all->data());
#else
  const int file = ::open(path.c_str(), O_RDONLY);
  if (file < 0) return nullptr;
  struct stat about {};
  void* at = ::fstat(file, &about) || about.st_size <= 0 ? MAP_FAILED : ::mmap(nullptr, size_t(about.st_size), PROT_READ, MAP_PRIVATE, file, 0);
  ::close(file);
  size = size_t(about.st_size);
  return at == MAP_FAILED ? nullptr : static_cast<const uint8_t*>(at);
#endif
}

std::mutex gAddedLock;
Book& added() {
  static Book book;
  return book;
}

// Names can hold any sign: the ones that divide a line are written as %XX.
std::string safe(const std::string& text) {
  std::string out;
  for (unsigned char c : text) {
    if (c < 32 || c == '%' || c == '|' || c == ':' || c == 127) {
      char hex[8];
      std::snprintf(hex, sizeof hex, "%%%02X", c);
      out += hex;
    } else {
      out += char(c);
    }
  }
  return out;
}
std::string plain(const std::string& text) {
  std::string out;
  for (size_t i = 0; i < text.size(); ++i) {
    unsigned code = 0;
    if (text[i] == '%' && i + 2 < text.size() && std::sscanf(text.c_str() + i + 1, "%2X", &code) == 1) out += char(code), i += 2;
    else out += text[i];
  }
  return out;
}

std::string patternOf(const std::string& path) {
  const size_t slash = path.find_last_of('/'), from = slash == std::string::npos ? 0 : slash + 1, dot = path.rfind('.');
  // (WayForward: hundreds of volumes with a song in some of them.)
  if (from > 5 && lowerCase(path.substr(from - 5, 5)) == ".vol/") return "*.vol/*" + (dot == std::string::npos || dot < from ? "" : lowerCase(path.substr(dot)));
  return path.substr(0, from) + (dot == std::string::npos || dot < from ? path.substr(from) : "*" + lowerCase(path.substr(dot)));
}

} // namespace

std::string titled(std::string name, bool side) {
  name = name.substr(name.find_last_of('/') + 1);
  const size_t dot = name.rfind('.');
  if (dot != std::string::npos && dot > 0) name.resize(dot);
  if (side && name.size() > 1) name.pop_back();
  std::replace(name.begin(), name.end(), '_', ' ');
  return name;
}

static std::atomic<bool> gDeeply{false};
void searchDeeply(bool on) { gDeeply = on; }
bool searchingDeeply() { return gDeeply; }
void useSolutions(bool on) { gUse = on; }

bool usingSolutions() { return gUse; }

DatabaseInfo databaseInfo() {
  std::lock_guard lock(gBookLock);
  return gFile.packed ? gFile.info : DatabaseInfo{kDatabase[0], kDatabase[1], kDatabase[2], kDatabase[3], kDatabase[4]};
}

// "GMDB", then numbers of 4 bytes: 2 (the kind of file), the ways it needs, its version, games, games with music, songs, names, how long the
// games' lines are (packed, unpacked), how long the finished lists are, and one that is 0; then those two (see answers.cpp).
bool useDatabase(const std::string& path) {
  size_t size = 0;
  const uint8_t* at = wholeFile(path, size);
  auto word = [&](int i) { const uint8_t* p = at + 4 + size_t(i) * 4; return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; };
  if (!at || size < 48 || std::memcmp(at, "GMDB", 4) || word(0) != 2 || word(1) > uint32_t(kWays)) return false;
  FileBase file;
  file.info = {int(word(2)), int(word(3)), int(word(4)), int(word(5)), int(word(6))};
  file.packed = at + 48, file.size = word(7), file.plain = word(8);
  const size_t lists = word(9);
  if (uint64_t(48) + file.size + lists != size || file.info.version <= databaseInfo().version) return false;
  if (!useAnswerLists(at + 48 + file.size, lists)) return false;
  std::lock_guard lock(gBookLock);
  gFile = file;
  gBook.store(nullptr);
  return true;
}

int addSolutions(const std::string& text, std::vector<std::string>* taken, bool anyway) {
  std::lock_guard lock(gAddedLock);
  int count = 0;
  std::vector<std::string> all;
  const Book& base = built();
  added().putAll(text, true, &all, nullptr);
  for (std::string& line : all) {
    if (line[0] == '@') {
      const auto was = base.moves.find(line.substr(6, 16));
      if (was != base.moves.end() && std::find(was->second.begin(), was->second.end(), line) != was->second.end()) continue;
      ++count;
      if (taken) taken->push_back(std::move(line));
      continue;
    }
    // (What this build knows just as well is not news.)
    const auto was = base.lines.find(line.substr(0, 16));
    if (!anyway && was != base.lines.end() && std::atoi(split(was->second, '\t')[4].c_str()) >= std::atoi(split(line, '\t')[4].c_str())) {
      added().lines.erase(line.substr(0, 16));
      continue;
    }
    ++count;
    if (taken) taken->push_back(std::move(line));
  }
  return count;
}

void forgetSolutions() {
  std::lock_guard lock(gAddedLock);
  added() = {};
}

void countSolutions(int& in, int& more) {
  in = int(built().lines.size());
  std::lock_guard lock(gAddedLock);
  more = int(added().lines.size());
}

std::string knownPrint(Container& container) {
  {
    std::lock_guard lock(container.noteLock);
    if (const auto& kept = container.notes["print"]) return *static_cast<const std::string*>(kept.get());
  }
  auto print = std::make_shared<std::string>(gamePrint(container));
  if (!gUse) return *print;
  const Book& book = built();
  bool have = book.lines.count(*print) > 0;
  if (!have) {
    std::lock_guard lock(gAddedLock);
    have = added().lines.count(*print) > 0;
  }
  if (!have) for (const char* rom : {"rom.nes", "rom.sfc", "rom.pce", "rom.sgx", "rom.fds"}) {
    if (!container.find(rom)) continue;
    const GameIdentity id = gameIdentity(container);
    const size_t at = id.ids.find("crc32=");
    const auto found = at == std::string::npos ? book.roms.end() : book.roms.find(id.console + ":" + id.ids.substr(at + 6, 8));
    if (found != book.roms.end()) *print = found->second;
    break;
  }
  std::lock_guard lock(container.noteLock);
  container.notes["print"] = print;
  return *print;
}

const Solution* solutionFor(Container& container) {
  if (!gUse) return nullptr;
  {
    std::lock_guard lock(container.noteLock);
    if (const auto& kept = container.notes["solution"]) {
      const auto* solution = static_cast<const Solution*>(kept.get());
      return solution->print.empty() ? nullptr : solution;
    }
  }
  auto solution = std::make_shared<Solution>();
  const std::string print = knownPrint(container);
  std::string line;
  auto look = [&](const Book& book, const std::string& key) {
    const auto found = book.lines.find(key);
    if (found != book.lines.end()) line = found->second;
    return !line.empty();
  };
  {
    std::lock_guard lock(gAddedLock);
    if (!look(added(), print)) look(built(), print);
  }
  if (line.empty()) {
    // The same game from another region, or another version of it.
    const GameIdentity id = gameIdentity(container);
    if (!id.family.empty()) {
      std::lock_guard lock(gAddedLock);
      for (const Book* book : {static_cast<const Book*>(&added()), &built()}) {
        const auto found = book->families.find(id.family);
        if (found != book->families.end() && look(*book, found->second)) break;
      }
    }
    if (!line.empty()) {
      solution->kin = true;
      // Places inside a file are this release's own; names hold for all of them.
      for (const std::string& way : split(split(line, '\t')[6], '|'))
        if (way != "scores" && way != "saturn" && way != "dos" && way.rfind("engine ", 0) != 0 && way.rfind("files ", 0) != 0 && way.rfind("n64 ", 0) != 0) line.clear();
    }
  }
  if (const auto parts = split(line, '\t'); parts.size() >= 7) {
    solution->print = parts[0], solution->console = parts[1], solution->serial = parts[2], solution->title = parts[3];
    solution->music = std::atoi(parts[4].c_str()), solution->sounds = std::atoi(parts[5].c_str());
    if (!parts[6].empty()) solution->where = split(parts[6], '|');
    if (parts.size() > 7) solution->note = parts[7];
  }
  std::lock_guard lock(container.noteLock);
  container.notes["solution"] = solution;
  return solution->print.empty() ? nullptr : solution.get();
}

bool hasMusicThere(Container& container) {
  if (!gUse) return false;
  const Book& book = built();
  const auto own = book.lines.find(knownPrint(container));
  return own != book.lines.end() && std::atoi(split(own->second, '\t')[4].c_str()) > 0;
}

std::vector<Moved> movedIn(Container& container) {
  std::vector<Moved> out;
  if (!gUse) return out;
  std::vector<std::string> prints = {knownPrint(container)};
  if (const Solution* s = solutionFor(container); s && s->print != prints[0]) prints.push_back(s->print);
  for (const std::string& print : prints) if (out = movedOf(print); !out.empty()) break;
  return out;
}

std::vector<Moved> movedOf(const std::string& print) {
  std::vector<Moved> out;
  std::lock_guard lock(gAddedLock);
  for (const Book* book : {&built(), static_cast<const Book*>(&added())}) {
    const auto found = book->moves.find(print);
    if (found == book->moves.end()) continue;
    for (const std::string& line : found->second) {
      const auto p = split(line, '\t');
      out.push_back(Moved{p[4] != "s", std::atof(p[5].c_str()), p[6], p[7], std::atoi(p[8].c_str()), p[4] == "j", p[4] == "x"});
    }
  }
  return out;
}

int playerVersion(Container& container) {
  // (PLAYER=<n>: all games with that one, to compare before and after a change on the PC.)
  static const int forced = [] { const char* n = std::getenv("PLAYER"); return n ? std::atoi(n) : 0; }();
  if (forced > 0) return forced;
  const Book& book = built();
  if (book.players.empty()) return kNewestPlayer;
  const auto found = book.players.find(knownPrint(container));
  return found == book.players.end() ? kNewestPlayer : found->second;
}

std::string knownNames(const std::string& print) {
  const Book& book = built();
  const auto found = book.names.find(print);
  return found == book.names.end() ? std::string() : found->second;
}

std::string releaseOf(const std::string& print, const std::string& code) {
  const Book& book = built();
  int known = 0;
  std::string title;
  if (const auto own = book.lines.find(print); own != book.lines.end()) known = 1, title = split(own->second, '\t')[3];
  if (book.altered.count(print)) known = 2;
  bool family = false;
  if (const auto kin = book.families.find(code); !code.empty() && kin != book.families.end()) {
    family = !book.loose.count(code);
    if (title.empty()) if (const auto line = book.lines.find(kin->second); line != book.lines.end()) title = split(line->second, '\t')[3];
  }
  return std::to_string(known) + "\t" + (family ? "1" : "0") + "\t" + title;
}

std::string releaseLine(Container& container) {
  GameIdentity id = gameIdentity(container);
  id.print = knownPrint(container);
  return id.print + "\t" + id.family + "\t" + id.region + "\t" + id.version + "\t" + releaseOf(id.print, id.family);
}

bool solutionWants(const Solution& solution, const std::string& path) {
  if (hasSuffix(path, ".n64")) for (const std::string& way : solution.where) if (way.rfind("n64 ", 0) == 0) return true;
  const std::string pattern = "files " + safe(patternOf(path));
  return std::find(solution.where.begin(), solution.where.end(), pattern) != solution.where.end();
}

std::vector<std::string> solutionFiles(const std::string& way) {
  std::vector<std::string> names;
  const auto parts = split(way.substr(7), ':');
  if (parts.size() == 2) for (const std::string& place : split(parts[1], ',')) names.push_back(plain(parts[0]) + "/@" + place);
  return names;
}

std::string innerWay(const std::string& way) { return way.rfind("game ", 0) == 0 ? plain(way.substr(5)) : std::string(); }

bool followSolution(Container& container, const Solution& solution, std::vector<Track>& tracks) {
  for (const std::string& way : solution.where) {
    if (way.rfind("game ", 0) == 0) {  // (a game inside this one: scanAlbum reads it)
    } else if (way.rfind("engine ", 0) == 0) {
      if (!ps2Named(container, tracks)) return false;
    } else if (way == "scores") {
      ps2Scores(container, tracks, container.find("&&systemdata/main.dol") != nullptr);
    } else if (way == "saturn") {
      addSaturn(container, tracks);
    } else if (way.rfind("chip ", 0) == 0) {
      if (!followChips(container, way, tracks)) return false;
    } else if (way.rfind("notes ", 0) == 0) {
      const auto parts = split(way.substr(6), ':');
      if (parts.size() != 2) return false;
      for (const std::string& place : split(parts[1], ',')) {
        if (scanStopped()) return true;
        const size_t mark = place.find('#');
        const std::string path = plain(parts[0]) + "/@score~notes~" + place.substr(0, mark) + ".ps2score";
        const auto score = openScore(container, path);
        if (!score) return false;
        const std::string number = mark == std::string::npos ? std::to_string(tracks.size() + 1) : place.substr(mark + 1);
        scoreTrack(path, score, psxNotes(path) ? psxTitle(container, place, number) : (place[0] == 'a' ? "Song " : "Music ") + number, tracks);
      }
    } else if (way.rfind("heads ", 0) == 0) {
      const auto parts = split(way.substr(6), ':');
      std::vector<int64_t> at;
      if (parts.size() == 2) for (const std::string& place : split(parts[1], ',')) at.push_back(std::strtoll(place.c_str(), nullptr, 16));
      if (at.empty() || !koeiAt(container, plain(parts[0]), at, tracks)) return false;
    } else if (way.rfind("raw ", 0) == 0) {
      const auto parts = split(way.substr(4), ':');
      if (parts.size() != 3) return false;
      const std::string file = plain(parts[0]);
      const Entry* entry = container.find(file);
      RawSound shape;
      long long period = 0, skip = 0;
      const int said = std::sscanf(parts[1].c_str(), "%c%dx%di%dk%lld+%lld", &shape.codec, &shape.rate, &shape.channels, &shape.block, &period, &skip);
      if (!entry || said < 4 || shape.channels < 1 || shape.channels > 8 || shape.rate < 1000 || shape.block < 0) return false;
      if (said == 6) shape.period = period, shape.skip = skip;
      if (shape.codec == 'x') {
        const size_t roles = parts[1].find('@');
        if (roles == std::string::npos || shape.channels != 2 || period < 2 || period > 16 || int64_t(parts[1].size() - roles - 1) != period || shape.block < 512 || shape.block % 16 || skip < 0 || skip % 16 || skip >= shape.block) return false;
        shape.beside = parts[1].substr(roles + 1);
      } else if (shape.codec == 'c' && (shape.channels != 2 || shape.block < 32 || shape.block % 16 || period != shape.block || skip < 16 || skip % 16 || skip > period)) return false;
      else if (shape.codec == 'r' && (shape.channels != 2 || shape.block < 16 || shape.block % 16 || period < 3 || period > 16 || skip < 0 || skip % 100 >= period || skip / 100 >= period)) return false;
      for (const std::string& place : split(parts[2], ',')) {
        unsigned long long at = 0, size = 0;
        int number = 0, used = 0;
        if (std::sscanf(place.c_str(), "%llx+%llx%n", &at, &size, &used) < 2 || !size || at > uint64_t(entry->size) || size > uint64_t(entry->size) - at) return false;
        RawSound sound = shape;
        // (Where it goes round, how many samples it has, "=" its speed is known; "s" a song and "t" speech, heard when it was found.)
        bool known = false;
        const char* about = "";
        for (const char* p = place.c_str() + used; *p;) {
          long long from = 0, to = 0;
          int n = 0;
          if (*p == 'l' && std::sscanf(p, "l%llx-%llx%n", (unsigned long long*)&from, (unsigned long long*)&to, &n) == 2 && n) sound.loopStart = from, sound.loopEnd = to, p += n;
          else if (*p == 'n' && std::sscanf(p, "n%llx%n", (unsigned long long*)&to, &n) == 1 && n) sound.count = to, p += n;
          else if (*p == '#') number = std::atoi(p + 1), p += std::strlen(p);
          else if (*p == '=') known = true, ++p;
          else if (*p == 's' || *p == 't') about = *p == 's' ? "music/film" : "speech/film", ++p;
          else return false;
        }
        if (sound.loopStart > sound.loopEnd || sound.count < 0) return false;
        sound.offset = int64_t(at), sound.size = int64_t(size), sound.guessed = !known && sound.codec != 'q' && sound.codec != 'u';
        if (sound.codec == 'u' && (sound.channels != 1 || sound.period < 1 || sound.period > sound.size || sound.block > 255)) return false;
        if (sound.codec == 'q' && (sound.channels != 2 || sound.period < 4096 || sound.period % 2048 || sound.skip + std::max(sound.block, 1840 * !sound.block) > 2048 || sound.block % 16)) return false;
        // (A film without a picture says itself how long it is: its samples may have 8 bits.)
        if (sound.codec == 'f') {
          const auto film = container.open(*entry);
          if (!film || !filmSound(*film, sound)) return false;
        }
        tracks.push_back(rawTrack(file, sound, (sound.codec == 'q' ? std::string("Film") : file == kWholeDisc ? std::string("Disc") : titled(file, sound.codec == 'y' || sound.codec == 't')) + (number ? " " + std::to_string(number) : "")));
        tracks.back().about = about;
      }
    }
  }
  return true;
}

std::string solutionFormats(const std::vector<Track>& tracks) {
  std::map<std::string, int> count;
  for (const Track& t : tracks) {
    if (!t.music || t.jingle) continue;
    std::string codec = t.codec;
    for (char& c : codec) if (c == '\t' || c == ';' || static_cast<unsigned char>(c) < 32) c = ' ';
    ++count[codec + ", " + std::to_string(t.sampleRate) + " Hz, " + std::to_string(t.channels) + " ch"];
  }
  std::vector<std::pair<std::string, int>> all(count.begin(), count.end());
  std::stable_sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
  std::string out;
  for (size_t i = 0; i < all.size() && i < 6; ++i) out += (i ? "; " : "") + all[i].first + ": " + std::to_string(all[i].second);
  return out;
}

std::string solutionLine(Container& container, const std::vector<Track>& tracks, const std::string& engine) {
  const GameIdentity id = gameIdentity(container);
  std::string where;
  int music = 0;
  bool scores = false, saturn = false;
  std::vector<std::string> order;             // ways, as they turn up
  std::map<std::string, std::string> places;  // of "raw", "heads" and "carved"
  std::map<std::string, int> lists;           // does this file say itself where its songs are?
  auto way = [&](const std::string& text) { if (std::find(order.begin(), order.end(), text) == order.end()) order.push_back(text); };
  if (!engine.empty()) way("engine " + engine);
  for (const Track& t : tracks) {
    music += t.music && !t.jingle;  // (the short tunes are not counted: the numbers stay what they were)
    if (const size_t inner = t.file.find(kInnerGame); inner != std::string::npos) {
      way("game " + safe(t.file.substr(0, t.file.find('/', inner + 7))));
      continue;
    }
    if (!engine.empty()) continue;
    if (t.subsong > 0 && dosSongFile(container, t.file)) {
      way("dos");
      continue;
    }
    std::string path = t.file;
    if (hasSuffix(path, ".eapieces")) path.resize(madeUp(path));
    if (const size_t both = path.rfind(kBothSides); both != std::string::npos) path.resize(both);  // (joined again when it is read)
    size_t mark = madeUp(path);
    // (A song kept as a recording in a Nintendo 64 cartridge: the cartridge is read whole for it.)
    if (mark != std::string::npos && mark >= 4 && path.compare(mark - 4, 4, ".n64") == 0) path.resize(mark), mark = std::string::npos;
    if (mark == std::string::npos && hasSuffix(path, ".n64")) {
      if (!order.empty()) continue;
      const Entry* entry = container.find(path);
      auto source = entry ? container.open(*entry) : nullptr;
      const auto rom = source ? n64Rom(*source) : nullptr;
      way(rom ? "n64 " + n64Found(*rom) : "files " + safe(patternOf(path)));
      continue;
    }
    if (mark == std::string::npos) {
      way("files " + safe(patternOf(path)));
      continue;
    }
    const std::string file = path.substr(0, mark), rest = path.substr(mark + 2);
    char text[80];
    RawSound sound;
    if (std::string song, key = chipWay(path, song); !key.empty()) {
      way(key);
      std::string& list = places[key];
      list += (list.empty() ? "" : ",") + song;
    } else if (hasSuffix(rest, ".ps2score") && rest.rfind("score~notes~", 0) == 0) {
      const std::string key = "notes " + safe(file) + ":";
      way(key);
      std::string& list = places[key];
      list += (list.empty() ? "" : ",") + rest.substr(12, rest.size() - 12 - 9) + "#" + ((rest[12] == 'v' || rest[12] == 'h' || rest[12] == 't' || rest[12] == 'c' || rest[12] == 'd' || rest[12] == 'e' || rest[12] == 'w') && (t.title.rfind(' ') == std::string::npos || !std::isdigit(static_cast<unsigned char>(t.title.back()))) ? "0" : t.title.substr(t.title.rfind(' ') + 1));
    } else if (hasSuffix(rest, ".ps2score")) {
      if (!scores) scores = true, way("scores");
    } else if (rest.rfind("film~", 0) == 0) {
      way("files " + safe(patternOf(file)));  // (its films are looked at again when it has few songs: filmSongs)
    } else if (hasSuffix(rest, ".satseq")) {
      if (!saturn) saturn = true, way("saturn");
    } else if (hasSuffix(rest, ".genh") && rawFrom(rest, sound) && (sound.codec == 'd' || sound.codec == 'h' || sound.codec == 'i' || sound.codec == 'l' || sound.codec == 'k')) {
      // (GameCube sound from a game's own kind of file: that file is read again, which gives every song back whole.)
      way("files " + safe(patternOf(file)));
    } else if (hasSuffix(rest, ".genh") && rawFrom(rest, sound) && sound.codec == 'p' && sound.count > 0 && !sound.guessed) {
      // Koei's songs with a head each: the file is read again if it says itself where they are, else where the heads lie is kept.
      auto& listed = lists.try_emplace(file, -1).first->second;
      std::vector<Track> none;
      if (listed < 0) listed = container.find(file) && koeiStreams(container, *container.find(file), none);
      if (listed) {
        way("files " + safe(patternOf(file)));
        continue;
      }
      std::snprintf(text, sizeof text, "%llx", static_cast<unsigned long long>(sound.offset - 0x800));
      way("heads " + safe(file) + ":");
      std::string& list = places["heads " + safe(file) + ":"];
      list += (list.empty() ? "" : ",") + std::string(text);
    } else if (hasSuffix(rest, ".genh") && rawFrom(rest, sound)) {
      std::snprintf(text, sizeof text, ":%c%dx%di%d", sound.codec, sound.rate, sound.channels, sound.block);
      std::string key = "raw " + safe(file) + text;
      if (sound.period) key += "k" + std::to_string(sound.period) + "+" + std::to_string(sound.skip);
      if (sound.codec == 'x') key += "@" + sound.beside;
      key += ":";
      const size_t space = t.title.rfind(' ');
      const int number = space == std::string::npos || titled(file) == t.title || titled(file, true) == t.title ? 0 : std::atoi(t.title.c_str() + space + 1);
      std::string place;
      std::snprintf(text, sizeof text, "%llx+%llx", static_cast<unsigned long long>(sound.offset), static_cast<unsigned long long>(sound.size)), place = text;
      if (sound.codec == 'm' || sound.codec == 'c' || (sound.codec == 'p' && (sound.loopStart >= 0 || !sound.guessed))) {
        if (sound.loopStart >= 0) std::snprintf(text, sizeof text, "l%llx-%llx", static_cast<unsigned long long>(sound.loopStart), static_cast<unsigned long long>(sound.loopEnd)), place += text;
        if (sound.count > 0) std::snprintf(text, sizeof text, "n%llx", static_cast<unsigned long long>(sound.count)), place += text;
        if (!sound.guessed) place += "=";
      }
      if (t.about == "music/film" || t.about == "speech/film") place += t.about[0] == 'm' ? "s" : "t";
      if (number) place += "#" + std::to_string(number);
      way(key);
      std::string& list = places[key];
      list += (list.empty() ? "" : ",") + place;
    } else if (hasSuffix(file, ".bytes") && rest.rfind("000000000000-", 0) == 0) {
      // (A Unity file read whole under the name it had, Melody of Memory's .sab.bytes: the file itself, named as the
      // game names it.)
      const Entry* own = container.find(file);
      way("files " + safe(patternOf(own ? own->path : file)));
    } else {
      const std::string key = "carved " + safe(file) + ":";
      const std::string place = rest.substr(0, rest.find('/'));
      way(key);
      std::string& list = places[key];
      if (("," + list + ",").find("," + place + ",") == std::string::npos) list += (list.empty() ? "" : ",") + place;
    }
  }
  for (const std::string& one : order) {
    const auto list = places.find(one);
    where += (where.empty() ? "" : "|") + one + (list == places.end() ? "" : list->second);
  }
  // (Title, languages and disc are for whoever keeps the line: they only stand in the name of the file.)
  return id.print + "\t" + id.console + "\t" + id.serial + "\t\t" + std::to_string(music) + "\t" + std::to_string(int(tracks.size()) - music) + "\t" + where + "\tr" + std::to_string(readerFor(id.console)) + "\t" +
         id.region + "\t\t" + id.version + "\t\t" + id.family + "\t" + id.ids + "\t\t" + solutionFormats(tracks);
}

} // namespace gamemusic
