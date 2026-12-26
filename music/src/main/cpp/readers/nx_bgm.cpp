// See nx_bgm.h. The file is BYML (Nintendo's binary form of YAML) packed with Zstandard and a dictionary the game keeps
// in Pack/ZsDic.pack.zs. Each piece of music is a graph: Asset (a sound file; `Duration` says when the next one starts
// while its tail still sounds), Switch, Random, Fork (several at once), Wait, WriteProperty, IncrementProperty, Callback.
// "End" ways are taken when a node is through; "Playing" ones at once, or when the game changes something.
#include "nx_bgm.h"

#include <zstd.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>

namespace gamemusic {
namespace {

using Bytes = std::vector<uint8_t>;

Bytes unpackZs(const Bytes& in, const Bytes* dictionary) {
  if (in.empty()) return {};
  const unsigned long long size = ZSTD_getFrameContentSize(in.data(), in.size());
  if (size == ZSTD_CONTENTSIZE_ERROR || size == ZSTD_CONTENTSIZE_UNKNOWN || size > (64u << 20)) return {};
  Bytes out(static_cast<size_t>(size));
  ZSTD_DCtx* context = ZSTD_createDCtx();
  const size_t got = ZSTD_decompress_usingDict(context, out.data(), out.size(), in.data(), in.size(), dictionary ? dictionary->data() : nullptr, dictionary ? dictionary->size() : 0);
  ZSTD_freeDCtx(context);
  if (ZSTD_isError(got)) return {};
  out.resize(got);
  return out;
}

Bytes whole(Container& container, const std::string& path, int64_t most) {
  const Entry* entry = container.find(path);
  if (!entry || entry->size < 8 || entry->size > most) return {};
  auto source = container.open(*entry);
  Bytes data(static_cast<size_t>(entry->size));
  if (!source || !source->read(0, data.data(), data.size())) return {};
  return data;
}

struct Reader {
  const Bytes& d;
  bool big;
  uint32_t u32(size_t at) const { return at + 4 > d.size() ? 0 : big ? be32(&d[at]) : uint32_t(d[at] | d[at + 1] << 8 | d[at + 2] << 16) | uint32_t(d[at + 3]) << 24; }
  uint32_t u16(size_t at) const { return at + 2 > d.size() ? 0 : big ? uint32_t(d[at] << 8 | d[at + 1]) : uint32_t(d[at] | d[at + 1] << 8); }
  std::string text(size_t at) const {
    std::string s;
    while (at < d.size() && d[at] && s.size() < 512) s += char(d[at++]);
    return s;
  }
};

// The file of that name in a SARC archive.
Bytes fromSarc(const Bytes& d, const std::string& name) {
  if (d.size() < 0x20 || std::memcmp(d.data(), "SARC", 4)) return {};
  const Reader r{d, d[6] == 0xFE};
  const size_t head = r.u16(4), data = r.u32(12), count = r.u16(head + 6), nodes = head + 12, names = nodes + 16 * count + 8;
  for (size_t i = 0; i < count; ++i) {
    const size_t node = nodes + 16 * i, from = data + r.u32(node + 8), to = data + r.u32(node + 12);
    if (r.text(names + (r.u32(node + 4) & 0xFFFFFF) * 4) == name && from <= to && to <= d.size()) return Bytes(d.begin() + std::ptrdiff_t(from), d.begin() + std::ptrdiff_t(to));
  }
  return {};
}

struct Value {
  enum Kind { None, Number, Text, Binary, List, Map } kind = None;
  double number = 0;
  std::string text;
  Bytes binary;
  std::vector<Value> list;
  std::vector<std::pair<std::string, Value>> map;
  const Value* get(const char* key) const {
    for (const auto& [k, v] : map) if (k == key) return &v;
    return nullptr;
  }
  std::string str(const char* key) const {
    const Value* v = get(key);
    return v && v->kind == Text ? v->text : std::string();
  }
  double num(const char* key, double otherwise = 0) const {
    const Value* v = get(key);
    return v && v->kind == Number ? v->number : otherwise;
  }
};

class Byml {
public:
  explicit Byml(const Bytes& d) : r_{d, d.size() > 2 && d[0] == 'B'} {}
  bool parse(Value& root) {
    const Bytes& d = r_.d;
    if (d.size() < 16 || !((d[0] == 'B' && d[1] == 'Y') || (d[0] == 'Y' && d[1] == 'B'))) return false;
    table(r_.u32(4), keys_), table(r_.u32(8), texts_);
    return node(r_.u32(12), root, 0) && root.kind == Value::Map;
  }

private:
  void table(size_t at, std::vector<std::string>& out) {
    if (!at) return;
    const size_t n = count(at);
    // (Real lists hold some thousand words. A damaged file, small when packed, could name millions of endless ones.)
    size_t letters = 0;
    for (size_t i = 0; i < n && at + 4 + 4 * i + 4 <= r_.d.size() && letters < (32u << 20); ++i) {
      out.push_back(r_.text(at + r_.u32(at + 4 + 4 * i)));
      letters += out.back().size() + 32;
    }
  }
  size_t count(size_t at) const { return r_.big ? r_.u32(at) & 0xFFFFFF : r_.u32(at) >> 8; }
  bool value(uint8_t type, uint32_t raw, Value& v, int depth) {
    float f;
    switch (type) {
      case 0xA0:
        v.kind = Value::Text;
        if (raw < texts_.size()) v.text = texts_[raw];
        return true;
      case 0xA1: {
        const size_t n = r_.u32(raw), from = size_t(raw) + 4;
        if (from + n > r_.d.size() || (bytes_ += n) > (64u << 20)) return false;
        v.kind = Value::Binary, v.binary.assign(r_.d.begin() + std::ptrdiff_t(from), r_.d.begin() + std::ptrdiff_t(from + n));
        return true;
      }
      case 0xC0: case 0xC1: return node(raw, v, depth + 1);
      case 0xD0: case 0xD3: v.kind = Value::Number, v.number = raw; return true;
      case 0xD1: v.kind = Value::Number, v.number = int32_t(raw); return true;
      case 0xD2: std::memcpy(&f, &raw, 4), v.kind = Value::Number, v.number = f; return true;
      default: return true;  // (64-bit numbers and nothing at all: not needed)
    }
  }
  bool node(size_t at, Value& v, int depth) {
    if (depth > 24 || at + 4 > r_.d.size() || ++nodes_ > 400000) return false;
    const uint8_t type = r_.d[at];
    const size_t n = count(at);
    if ((values_ += n) > 1000000) return false;
    if (type == 0xC0) {
      const size_t values = at + 4 + ((n + 3) & ~size_t(3));
      if (values + 4 * n > r_.d.size()) return false;
      v.kind = Value::List, v.list.resize(n);
      for (size_t i = 0; i < n; ++i) if (!value(r_.d[at + 4 + i], r_.u32(values + 4 * i), v.list[i], depth)) return false;
      return true;
    }
    if (type != 0xC1 || at + 4 + 8 * n > r_.d.size()) return false;
    v.kind = Value::Map, v.map.resize(n);
    for (size_t i = 0; i < n; ++i) {
      const size_t e = at + 4 + 8 * i;
      const uint32_t word = r_.u32(e), key = r_.big ? word >> 8 : word & 0xFFFFFF;
      if (key < keys_.size()) v.map[i].first = keys_[key];
      if (!value(r_.d[e + 3], r_.u32(e + 4), v.map[i].second, depth)) return false;
    }
    return true;
  }
  Reader r_;
  std::vector<std::string> keys_, texts_;
  int nodes_ = 0;
  size_t values_ = 0, bytes_ = 0;
};

// What a rule compares: a number or a word.
struct Known {
  bool word = false;
  double number = 0;
  std::string text;
};
using Knowns = std::map<int, Known>;

// A condition: a small tree of four-byte steps (0 and, 1 or, 2 <, 3 <=, 4 >, 5 >=, 6 ==, 7 !=, 8 one of this music's own
// values, 9 one of the game's, 10 a word, 11 a number).
class Condition {
public:
  explicit Condition(const Bytes& d) : d_(d) {}
  bool holds(const Knowns& own, const Knowns& game) const {
    int left = 4096;  // (steps: in a damaged one a step may name itself)
    return d_.size() < 12 || test(0, own, game, 0, left);
  }
  // Which of the game's values it compares with which words, and which of the music's own with which numbers.
  void words(std::map<int, std::set<std::string>>& of, std::map<int, std::set<int>>& numbers) const {
    int left = 4096;
    if (d_.size() >= 12) gather(0, of, numbers, 0, left);
  }

private:
  size_t at(int step) const { return size_t(d_[4]) + 4 * size_t(step); }
  bool ok(size_t p) const { return p + 4 <= d_.size(); }
  Known leaf(int step, const Knowns& own, const Knowns& game) const {
    const size_t p = at(step);
    Known k;
    if (!ok(p)) return k;
    const size_t to = p + size_t(d_[p + 2] | d_[p + 3] << 8);
    if (d_[p] == 8 || d_[p] == 9) {
      const Knowns& from = d_[p] == 8 ? own : game;
      const auto it = from.find(d_[p + 2]);
      return it == from.end() ? k : it->second;
    }
    if (d_[p] == 10) {
      k.word = true;
      for (size_t i = to; i < d_.size() && d_[i]; ++i) k.text += char(d_[i]);
    } else if (d_[p] == 11 && to + 4 <= d_.size()) {
      float f;
      std::memcpy(&f, &d_[to], 4);
      k.number = f;
    }
    return k;
  }
  bool test(int step, const Knowns& own, const Knowns& game, int depth, int& left) const {
    const size_t p = at(step);
    if (!ok(p) || depth > 32 || --left < 0) return false;
    const int a = d_[p + 1], b = d_[p + 2];
    if (d_[p] == 0) return test(a, own, game, depth + 1, left) && test(b, own, game, depth + 1, left);
    if (d_[p] == 1) return test(a, own, game, depth + 1, left) || test(b, own, game, depth + 1, left);
    if (d_[p] > 7) return false;
    const Known x = leaf(a, own, game), y = leaf(b, own, game);
    if (x.word || y.word) return d_[p] == 6 ? x.text == y.text : d_[p] == 7 ? x.text != y.text : false;
    switch (d_[p]) {
      case 2: return x.number < y.number;
      case 3: return x.number <= y.number;
      case 4: return x.number > y.number;
      case 5: return x.number >= y.number;
      case 6: return x.number == y.number;
      default: return x.number != y.number;
    }
  }
  void gather(int step, std::map<int, std::set<std::string>>& of, std::map<int, std::set<int>>& numbers, int depth, int& left) const {
    const size_t p = at(step);
    if (!ok(p) || depth > 32 || d_[p] > 7 || --left < 0) return;
    const int a = d_[p + 1], b = d_[p + 2];
    if (d_[p] < 2) return gather(a, of, numbers, depth + 1, left), gather(b, of, numbers, depth + 1, left);
    const size_t x = at(a);
    const Known y = leaf(b, {}, {});
    if (ok(x) && d_[x] == 9 && y.word && !y.text.empty()) of[d_[x + 2]].insert(y.text);
    if (ok(x) && d_[x] == 8 && !y.word && d_[p] == 6 && y.number == std::floor(y.number) && y.number > 0 && y.number < 10) numbers[d_[x + 2]].insert(int(y.number));
  }
  const Bytes& d_;
};

struct Edge {
  int to = -1;
  bool end = false;
  Bytes condition;
};
enum class Kind { Pass, Asset, Switch, Random, Fork, Wait, Write, Add };
struct Node {
  Kind kind = Kind::Pass;
  std::string file;  // the sound's name
  std::vector<Edge> edges;
  double duration = -1, fade = 0, volume = 1, offset = 0;
  bool endless = false, byGame = false;  // byGame: how loud it is, the game says
  int property = -1;
  Known value;
  uint32_t together = 0;  // files with the same number keep time with each other
};
struct Piece {
  std::string name, user;
  std::vector<Node> nodes;
  Knowns own;
  int start = 0;
};

Known known(const Value* v) {
  Known k;
  if (v && v->kind == Value::Text) k.word = true, k.text = v->text;
  else if (v && v->kind == Value::Number) k.number = v->number;
  return k;
}

int propertyOf(const Value* v) { return v && v->kind == Value::Text && v->text.size() > 1 && v->text[0] == '%' ? std::atoi(v->text.c_str() + 1) : -1; }

double seconds(const Value* v, double beat) {
  if (!v || v->kind != Value::Map) return 0;
  return v->num("Value") * (v->str("Type") == "Beat" ? beat : 1);
}

std::string plain(std::string name) {
  if (name.rfind("BGM_", 0) == 0) name = name.substr(4);
  while (!name.empty() && name.back() == '_') name.pop_back();
  std::replace(name.begin(), name.end(), '_', ' ');
  return name;
}

// The game's names for its values are kept as numbers: how many seconds ago day or night began, and in how many it ends.
constexpr uint32_t kSince = 0xEFD6A262, kUntil = 0xB8DD2A3F;
constexpr double kLong = 1000;

constexpr int kStates = 16;  // songs a piece of music can have
constexpr double kFade = 8, kLongest = 360, kShortest = 120;

} // namespace

struct NxRules::Data {
  std::string folder;  // where the sounds are
  std::vector<Piece> pieces;
  Knowns game;
  int since = -1, until = -1;
  std::vector<std::vector<std::vector<int>>> layered;  // [group][version]: which of `files` sound together
  std::vector<std::string> layerNames;
  std::vector<std::string> files;
  std::set<int> inLayers;  // pieces that are nothing but those layers

  std::string path(const std::string& name) const { return folder + name + ".bwav"; }

  // The states of the game a piece asks about: each a set of the game's values, with a name.
  struct State {
    std::string name;
    Knowns game, own;
  };
  std::vector<State> states(const Piece& piece) const {
    std::map<int, std::set<std::string>> words;
    std::map<int, std::set<int>> numbers;
    for (const Node& n : piece.nodes) for (const Edge& e : n.edges) {
      std::map<int, std::set<int>> asked;
      if (!e.condition.empty()) Condition(e.condition).words(words, asked);
      // (Asked at a crossing; what a sound waits for while it plays comes later in the game.)
      if (n.kind == Kind::Switch) for (const auto& [index, said] : asked) numbers[index].insert(said.begin(), said.end());
    }
    std::vector<State> all{{"", game, {}}};
    // One thing is changed at a time: what is usual for this value goes for all other states too (a fight by day).
    auto add = [&](int index, const State& usual, std::vector<State> more) {
      for (State& s : all) s.game[index] = usual.game.at(index);
      for (State& s : more) all.push_back(std::move(s));
    };
    auto called = [](State& s, const std::string& w) { s.name += (s.name.empty() ? "" : ", ") + w; };
    for (const auto& [index, said] : words) {
      if (said.count(piece.name)) {
        for (State& s : all) s.game[index] = Known{true, 0, piece.name};
        continue;
      }
      // (Another piece's name: whether that one is wanted now. It is not.)
      if (std::any_of(said.begin(), said.end(), [](const std::string& w) { return w.rfind("BGM_", 0) == 0; })) continue;
      State usual;
      std::vector<State> more;
      const bool hours = said.count("Day") > 0;
      std::vector<std::string> order(said.begin(), said.end());
      std::stable_partition(order.begin(), order.end(), [](const std::string& w) { return w == "Normal"; });
      if (hours) order = {"Day", "Night", "Morning", "Evening"};
      for (const std::string& w : order) {
        State v = all.front();
        v.game[index] = Known{true, 0, hours && w != "Night" ? "Day" : w};
        if (w == "Morning") v.game[since] = Known{};
        if (w == "Evening") v.game[until] = Known{};
        if (w != "Normal" && w != "Day") called(v, w);
        if (&w == &order.front()) usual = v;
        else more.push_back(std::move(v));
      }
      add(index, usual, std::move(more));
    }
    for (const auto& [index, said] : numbers) {
      // (Values the rules count with themselves are theirs.)
      if (std::any_of(piece.nodes.begin(), piece.nodes.end(), [i = index](const Node& n) { return n.property == i; })) continue;
      for (int number : said) {
        State v = all.front();
        v.own[index] = Known{false, double(number), {}};
        called(v, "part " + std::to_string(number + 1));
        all.push_back(std::move(v));
      }
    }
    if (all.size() > size_t(kStates)) all.resize(size_t(kStates));
    return all;
  }
  bool read(const Value& root);
  void findLayers();
};

bool NxRules::Data::read(const Value& root) {
  const Value* music = root.get("BGM");
  if (!music || music->kind != Value::Map) return false;
  if (const Value* all = root.get("GlobalProperty")) for (size_t i = 0; i < all->list.size(); ++i) {
    const uint32_t called = uint32_t(int64_t(all->list[i].num("NameHash")));
    game[int(i)] = known(all->list[i].get("InitializeValue"));
    if (called == kSince || called == kUntil) (called == kSince ? since : until) = int(i), game[int(i)] = Known{false, kLong, {}};
  }
  for (const auto& [name, said] : music->map) {
    pieces.emplace_back();  // (its place is part of its songs' numbers)
    Piece& p = pieces.back();
    p.name = name, p.user = said.str("SLinkUserName");
    const Value* nodes = said.get("Node");
    if (!nodes) continue;
    const double tempo = said.num("BgmDefaultTempo", 120), beat = tempo > 0 ? 60 / tempo : 0.5;
    if (const Value* own = said.get("Property")) for (size_t i = 0; i < own->list.size(); ++i) p.own[int(i)] = known(own->list[i].get("InitializeValue"));
    std::map<std::string, int> places;
    for (size_t i = 0; i < nodes->list.size(); ++i) places[nodes->list[i].str("Name")] = int(i);
    for (size_t i = 0; i < nodes->list.size(); ++i) {
      const Value& v = nodes->list[i];
      const std::string type = v.str("Type");
      Node n;
      n.kind = type == "Asset" ? Kind::Asset : type == "Switch" || type == "Start" ? Kind::Switch : type == "Random" ? Kind::Random : type == "Fork" ? Kind::Fork : type == "Wait" ? Kind::Wait : type == "WriteProperty" ? Kind::Write : type == "IncrementProperty" ? Kind::Add : Kind::Pass;
      if (type == "Start") p.start = int(i);
      if (n.kind == Kind::Asset) {
        n.file = v.str("Key");
        n.endless = v.num("IsDurationInfinity") != 0;
        if (v.num("IsDurationAuto") == 0 && v.get("Duration")) n.duration = seconds(v.get("Duration"), beat);
        n.offset = seconds(v.get("StartOffset"), beat);
        n.fade = std::fabs(seconds(v.get("FadeOutTime"), beat));
        n.byGame = propertyOf(v.get("NodeVolume")) >= 0;
        n.volume = n.byGame ? 1 : v.num("NodeVolume", 1);
        n.together = uint32_t(int64_t(v.num("SyncGroupHash")));
      } else if (n.kind == Kind::Wait) {
        n.duration = seconds(v.get("WaitTime"), beat), n.endless = v.num("IsInfinity") != 0;
      } else if (n.kind == Kind::Write || n.kind == Kind::Add) {
        n.property = propertyOf(v.get("TargetProperty")), n.value = known(v.get("Value"));
      }
      if (const Value* edges = v.get("Transition")) for (const Value& way : edges->list) {
        const auto to = places.find(way.str("DestinationNode"));
        if (to == places.end()) continue;
        Edge e;
        e.to = to->second, e.end = way.str("Type") == "End";
        if (const Value* c = way.get("ConditionBin")) e.condition = c->binary;
        n.edges.push_back(std::move(e));
      }
      p.nodes.push_back(std::move(n));
    }
  }
  findLayers();
  return !pieces.empty();
}

// Files that keep time with each other and whose loudness the game sets as you move about: Lost Woods' eight versions, one
// for each room, and Ganon's Tower's, one for each floor. Each is fuller than the last and holds what that one held, so
// only one of a row is heard at a time (all at once would double the instruments). A row is the files with the same name
// but for the number behind it; what has no number (the ocarina that leads through the Lost Woods) goes with every one.
void NxRules::Data::findLayers() {
  using Together = std::pair<uint32_t, std::string>;
  std::map<Together, std::set<std::string>> groups;
  std::map<Together, std::set<int>> from;
  for (size_t i = 0; i < pieces.size(); ++i) for (const Node& n : pieces[i].nodes) {
    if (n.kind == Kind::Asset && n.together && n.byGame) groups[{n.together, pieces[i].user}].insert(n.file), from[{n.together, pieces[i].user}].insert(int(i));
  }
  for (const auto& [number, names] : groups) {
    if (names.size() < 3) continue;
    std::map<std::string, std::vector<std::string>> rows;
    std::vector<std::string> always;
    for (const std::string& name : names) {
      size_t cut = name.size();
      while (cut && std::isdigit(static_cast<unsigned char>(name[cut - 1]))) --cut;
      if (cut < name.size() && cut && name[cut - 1] == '_') rows[name.substr(0, cut)].push_back(name);
      else always.push_back(name);
    }
    size_t versions = 0;
    for (auto& [row, all] : rows) std::sort(all.begin(), all.end()), versions = std::max(versions, all.size());
    if (versions < 2) continue;
    std::string title = *names.begin();
    for (const std::string& name : names) while (name.compare(0, title.size(), title)) title.pop_back();
    if (!names.count(title)) title = title.substr(0, title.rfind('_') + 1);
    auto place = [&](const std::string& name) {
      const auto it = std::find(files.begin(), files.end(), name);
      if (it != files.end()) return int(it - files.begin());
      files.push_back(name);
      return int(files.size()) - 1;
    };
    std::vector<std::vector<int>> group;
    for (size_t v = 0; v < versions && v < size_t(kStates); ++v) {
      std::vector<int> set;
      for (const std::string& name : always) set.push_back(place(name));
      for (const auto& [row, all] : rows) set.push_back(place(all[std::min(v, all.size() - 1)]));
      group.push_back(std::move(set));
    }
    layered.push_back(std::move(group)), layerNames.push_back(plain(title));
    for (int i : from[number]) {
      const auto& nodes = pieces[size_t(i)].nodes;
      if (std::all_of(nodes.begin(), nodes.end(), [&](const Node& n) { return n.kind != Kind::Asset || n.together == number.first; })) inLayers.insert(i);
    }
  }
}

// One walk through a piece: voices that each stand at a node at some time.
struct NxWalk::State {
  const NxRules::Data* data = nullptr;
  NxSoundOf sound;
  const Piece* piece = nullptr;
  Knowns own, game;
  struct Voice {
    double at;
    int node;
    int order;
  };
  std::vector<Voice> voices;
  std::vector<NxCue> ready;  // layers: all there from the start
  std::map<int, std::vector<int>> bags;
  std::map<int, int> last;
  uint32_t chance = 0x2545F491;
  int orders = 0;
  bool random = false, several = false;
  std::map<std::string, double> visited;  // node and values, for telling when it goes round
  double roundFrom = -1, roundTo = -1;

  uint32_t dice() {
    chance ^= chance << 13, chance ^= chance >> 17, chance ^= chance << 5;
    return chance;
  }
  bool holds(const Edge& e) const { return e.condition.empty() || Condition(e.condition).holds(own, game); }
  void go(double at, int node) {
    voices.push_back({at, node, ++orders});
    several |= voices.size() > 1;
  }

  // A random choice as a shuffled hand of cards: every piece is heard before one comes again, and none twice in a row.
  int draw(int node, const std::vector<int>& choices) {
    random = true;
    auto& bag = bags[node];
    if (bag.empty()) {
      bag = choices;
      for (size_t i = bag.size(); i > 1; --i) std::swap(bag[i - 1], bag[dice() % i]);
      if (bag.size() > 1 && last.count(node) && bag.back() == last[node]) std::swap(bag.back(), bag.front());
    }
    const int to = bag.back();
    bag.pop_back();
    last[node] = to;
    return to;
  }

  bool next(NxCue& cue) {
    if (!ready.empty()) {
      cue = ready.front();
      ready.erase(ready.begin());
      return true;
    }
    for (int steps = 0; steps < 4000 && !voices.empty(); ++steps) {
      const auto first = std::min_element(voices.begin(), voices.end(), [](const Voice& a, const Voice& b) { return a.at != b.at ? a.at < b.at : a.order < b.order; });
      const Voice v = *first;
      voices.erase(first);
      if (v.node < 0 || size_t(v.node) >= piece->nodes.size()) continue;
      const Node& n = piece->nodes[size_t(v.node)];
      switch (n.kind) {
        case Kind::Fork:
          for (const Edge& e : n.edges) if (holds(e)) go(v.at, e.to);
          continue;
        case Kind::Random: {
          std::vector<int> choices;
          for (const Edge& e : n.edges) if (holds(e)) choices.push_back(e.to);
          if (!choices.empty()) go(v.at, draw(v.node, choices));
          continue;
        }
        case Kind::Write: own[n.property] = n.value; break;
        case Kind::Add: own[n.property].number += 1; break;
        case Kind::Wait: {
          const auto now = std::find_if(n.edges.begin(), n.edges.end(), [&](const Edge& e) { return !e.end && holds(e); });
          const auto then = std::find_if(n.edges.begin(), n.edges.end(), [&](const Edge& e) { return e.end && holds(e); });
          if (now != n.edges.end()) go(v.at, now->to);
          else if (!n.endless && then != n.edges.end()) go(v.at + std::max(0.0, n.duration), then->to);
          continue;
        }
        case Kind::Asset: {
          if (!several && !random && roundFrom < 0) {
            std::string key = std::to_string(v.node);
            for (const auto& [i, k] : own) key += "|" + (k.word ? k.text : std::to_string(k.number));
            const auto [it, fresh] = visited.emplace(key, v.at);
            if (!fresh) roundFrom = it->second, roundTo = v.at;
          }
          const std::string path = data->path(n.file);
          const NxSound s = sound(path);
          cue = NxCue{path, v.at + n.offset, n.volume, -1, 0, s.loopEnd > s.loopStart};
          const auto end = std::find_if(n.edges.begin(), n.edges.end(), [&](const Edge& e) { return e.end && holds(e); });
          if (end != n.edges.end() && !n.endless && (n.duration >= 0 || !cue.loops)) {
            const double through = v.at + (n.duration >= 0 ? n.duration : s.seconds);
            if (cue.loops) cue.until = through, cue.fade = std::max(0.03, n.fade);
            if (through > v.at) go(std::max(through, v.at + 0.02), end->to);  // (always some way on)
          }
          return true;
        }
        default: break;
      }
      // Switch and the rest: the first way that is open.
      const auto way = std::find_if(n.edges.begin(), n.edges.end(), [&](const Edge& e) { return holds(e); });
      if (way != n.edges.end()) go(v.at, way->to);
      else if (v.node == piece->start && !n.edges.empty()) go(v.at, n.edges.front().to);
    }
    return false;
  }
};

NxWalk::NxWalk() : state_(std::make_unique<State>()) {}
NxWalk::~NxWalk() = default;
bool NxWalk::next(NxCue& cue) { return state_->next(cue); }
NxRules::~NxRules() = default;

bool nxRulesFile(const std::string& path) {
  const size_t at = path.rfind("Sound/Bgm/bgm.Product.");
  return at != std::string::npos && (at == 0 || path[at - 1] == '/') && hasSuffix(path, ".byml.zs");
}

std::shared_ptr<NxRules> NxRules::of(Container& container, const Entry& entry) {
  if (!nxRulesFile(entry.path)) return nullptr;
  const std::string root = entry.path.substr(0, entry.path.rfind("Sound/Bgm/"));
  const Bytes packed = whole(container, entry.path, 8 << 20);
  Bytes rulesText = unpackZs(packed, nullptr);
  if (rulesText.empty()) {
    const Bytes dictionary = fromSarc(unpackZs(whole(container, root + "Pack/ZsDic.pack.zs", 8 << 20), nullptr), "zs.zsdic");
    if (!dictionary.empty()) rulesText = unpackZs(packed, &dictionary);
  }
  Value value;
  if (rulesText.empty() || !Byml(rulesText).parse(value)) return nullptr;
  auto rules = std::make_shared<NxRules>();
  rules->data_ = std::make_unique<Data>();
  rules->data_->folder = root + "Sound/Resource/Stream/";
  return rules->data_->read(value) ? rules : nullptr;
}

// A song's number: the piece's place times sixteen and its state's; layers come after all pieces.
std::unique_ptr<NxWalk> NxRules::walk(int number, const NxSoundOf& sound) const {
  if (number < 1) return nullptr;
  const size_t which = size_t(number - 1) / kStates, state = size_t(number - 1) % kStates;
  auto walk = std::unique_ptr<NxWalk>(new NxWalk());
  NxWalk::State& s = *walk->state_;
  s.data = data_.get(), s.sound = sound;
  if (which >= data_->pieces.size()) {
    const size_t group = which - data_->pieces.size();
    if (group >= data_->layered.size() || state >= data_->layered[group].size()) return nullptr;
    for (int i : data_->layered[group][state]) {
      const std::string path = data_->path(data_->files[size_t(i)]);
      const NxSound heard = sound(path);
      s.ready.push_back(NxCue{path, 0, 1, -1, 0, heard.loopEnd > heard.loopStart});
    }
    return walk;
  }
  s.piece = &data_->pieces[which];
  const auto states = data_->states(*s.piece);
  if (state >= states.size() || s.piece->nodes.empty()) return nullptr;
  s.own = s.piece->own, s.game = states[state].game;
  for (const auto& [i, k] : states[state].own) s.own[i] = k;
  s.go(0, s.piece->start);
  return walk;
}

std::vector<std::string> NxRules::parts() const {
  std::vector<std::string> out;
  for (const auto& piece : data_->pieces) {
    std::set<std::string> used;
    for (const Node& n : piece.nodes) if (n.kind == Kind::Asset && !n.file.empty()) used.insert(n.file);
    if (used.size() > 1) for (const std::string& file : used) out.push_back(data_->path(file));
  }
  return out;
}

NxSong NxRules::song(int number, const NxSoundOf& sound) const {
  NxSong song;
  auto walk = this->walk(number, sound);
  if (!walk) return song;
  NxWalk::State& s = *walk->state_;
  const size_t which = size_t(number - 1) / kStates, state = size_t(number - 1) % kStates;
  std::string title;
  if (!s.piece) {
    const size_t group = which - data_->pieces.size();
    title = data_->layerNames[group] + " (" + std::to_string(state + 1) + " of " + std::to_string(data_->layered[group].size()) + ")";
  } else {
    title = plain(s.piece->name);
    const std::string name = data_->states(*s.piece)[state].name;
    if (!name.empty()) title += " (" + name + ")";
  }
  std::set<std::string> heard;
  double end = 0, lastNew = 0;
  bool forever = false, cut = false;
  NxCue cue, only;
  for (int cues = 0; cues < 600 && s.next(cue); ++cues) {
    const NxSound f = sound(cue.file);
    if (f.seconds <= 0) return song;  // a file that is not there
    if (cue.start > kLongest) {
      cut = true;
      break;
    }
    if (heard.insert(cue.file).second) song.files.push_back(cue.file), lastNew = cue.start + std::min(f.seconds, 60.0);
    if (s.roundFrom >= 0) break;
    const bool round = cue.loops && cue.until < 0;
    if (round) forever = true, only = cue;
    end = std::max(end, round ? cue.start + f.loopEnd : cue.until >= 0 ? cue.until + cue.fade : cue.start + f.seconds);
  }
  if (song.files.size() < 2) return song;
  if (s.roundFrom >= 0) {
    song.loopStart = s.roundFrom, song.loopEnd = s.roundTo;
  } else if (forever && s.voices.empty() && !cut) {
    // It comes to rest on a file that goes round by itself.
    const NxSound f = sound(only.file);
    song.loopStart = only.start + f.loopStart, song.loopEnd = only.start + f.loopEnd;
  } else if (!s.voices.empty() || cut) {
    // It never comes round the same: until every file was heard, two minutes at least.
    song.play = std::clamp(lastNew, kShortest, kLongest) + kFade, song.fade = kFade;
  } else {
    song.play = end;
  }
  if (song.loopEnd > song.loopStart) {
    const double twice = song.loopStart + 2 * (song.loopEnd - song.loopStart);
    song.play = (twice <= 600 ? twice : song.loopEnd) + kFade, song.fade = kFade;
  }
  song.number = number, song.title = title;
  return song;
}

std::vector<NxSong> NxRules::songs(const NxSoundOf& sound) const {
  std::vector<NxSong> all;
  auto same = [&](int a, int b) {
    auto x = walk(a, sound), y = walk(b, sound);
    NxCue p, q;
    for (int i = 0; i < 60; ++i) {
      const bool more = x->next(p);
      if (more != y->next(q)) return false;
      if (!more) return true;
      if (p.file != q.file || p.start != q.start) return false;
    }
    return true;
  };
  for (size_t i = 0; i < data_->pieces.size() + data_->layered.size(); ++i) {
    if (data_->inLayers.count(int(i))) continue;
    const bool piece = i < data_->pieces.size();
    const size_t states = piece ? data_->states(data_->pieces[i]).size() : data_->layered[i - data_->pieces.size()].size();
    const size_t from = all.size();
    for (size_t s = 0; s < states; ++s) {
      NxSong song = this->song(int(i) * kStates + int(s) + 1, sound);
      if (song.title.empty() || song.play < 20) continue;
      // (A state that changes nothing.)
      if (std::any_of(all.begin() + std::ptrdiff_t(from), all.end(), [&](const NxSong& t) { return t.files == song.files && same(t.number, song.number); })) continue;
      all.push_back(std::move(song));
    }
    // The one with nothing said is by day, where there is one by night.
    const auto ends = [](const std::string& s, const char* what) { return hasSuffix(s, what); };
    if (piece && all.size() > from && all[from].title == plain(data_->pieces[i].name) && std::any_of(all.begin() + std::ptrdiff_t(from), all.end(), [&](const NxSong& s) { return ends(s.title, "(night)") || ends(s.title, "(evening)") || ends(s.title, "(morning)"); })) all[from].title += " (Day)";
  }
  // Two places with the same music (the Fishing Pond plays Kakariko Village's): once, for the one the files are named after.
  auto named = [&](const NxSong& s) {
    const size_t which = size_t(s.number - 1) / kStates;
    return which < data_->pieces.size() && s.files.front().compare(data_->folder.size(), data_->pieces[which].name.size(), data_->pieces[which].name) == 0;
  };
  std::vector<bool> gone(all.size());
  for (size_t a = 0; a < all.size(); ++a) for (size_t b = a + 1; b < all.size() && !gone[a]; ++b) {
    if (gone[b] || all[a].files != all[b].files || !same(all[a].number, all[b].number)) continue;
    gone[named(all[b]) && !named(all[a]) ? a : b] = true;
  }
  std::vector<NxSong> once;
  for (size_t i = 0; i < all.size(); ++i) if (!gone[i]) once.push_back(std::move(all[i]));
  return once;
}

} // namespace gamemusic
