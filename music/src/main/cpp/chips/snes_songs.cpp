// Finding the songs of a Super Nintendo game (see snes_songs.h).
#include "snes_songs.h"
#include "watch.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <map>
#include <set>
#include <unordered_map>

namespace gamemusic {

namespace {

constexpr double kSecond = SnesMachine::kClocks;
constexpr uint64_t kFrame = uint64_t(kSecond / 60.1);

uint64_t mix(uint64_t h, uint64_t v) { return (h ^ v) * 0x9E3779B97F4A7C15ull ^ (h >> 29); }

// What was heard after something was asked for.
struct Heard {
  bool back = false;
  std::vector<SnesNote> notes;  // times from the asking on
  uint64_t print = 0;
  int kinds = 0, voices = 0;
  double span = 0;              // from the first note to the last, in seconds
};

uint32_t tone(const SnesNote& n) { return uint32_t(n.voice) << 16 | uint32_t(n.pitch) << 8 | n.sample; }

// The first notes of every voice, whenever they came.
uint64_t printOf(const std::vector<SnesNote>& notes, double seconds) {
  std::array<uint64_t, 8> h{};
  std::array<int, 8> n{};
  for (const SnesNote& x : notes) {
    if (double(x.time) > seconds * kSecond || n[x.voice & 7] >= 6) continue;
    h[x.voice & 7] = mix(h[x.voice & 7] + 1, uint64_t(x.pitch) << 8 | x.sample), ++n[x.voice & 7];
  }
  uint64_t all = 0;
  for (const uint64_t v : h) all = mix(all, v);
  return all;
}

std::vector<SnesNote> fresh(const Heard& h, const Heard& hum);

class Asker {
public:
  Asker(SnesMachine& machine, const std::function<bool()>& wanted) : m(machine), more(wanted) {}

  SnesMachine& m;
  const std::function<bool()>& more;

  // The game as it stands at that moment.
  const std::vector<uint8_t>& at(uint16_t fill, uint64_t time) {
    auto& s = states_[{fill, time}];
    if (s.empty()) {
      // (From the nearest one before it.)
      const std::vector<uint8_t>* from = nullptr;
      uint64_t best = 0;
      for (const auto& [k, v] : states_) if (k.first == fill && k.second + 64 < time && k.second > best && !v.empty()) best = k.second, from = &v;
      if (from) m.back(*from);
      else m.power(fill);
      // (A little early: no call comes less than 40 clocks after another, and a record made before this machine kept time a few
      // clocks better would otherwise stand at the call after its own. Contra III, Mortal Kombat II, Bahamut Lagoon.)
      m.run(time > 36 ? time - 36 : time), m.keep(s);
    }
    return s;
  }
  void forget() { states_.clear(); }

  // Puts the machine where the recipe asks; the number has not been handed over yet.
  bool stand(const SnesRecipe& r) {
    const std::vector<uint8_t>& here = at(r.fill, r.at);
    if (r.bank < 0) { m.back(here); return !m.lost(); }
    const auto key = std::make_pair(uint64_t(r.bankAt) << 24 ^ r.bankWhich, r.bank);
    auto it = banks_.find(key);
    if (it == banks_.end()) {
      if (banks_.size() > 24) banks_.clear();
      std::vector<uint8_t> s;
      m.back(at(r.fill, r.bankAt));
      m.argument(r.bankWhich, uint8_t(r.bank));
      // (More than a byte: the place of the set's list, in two bytes. Gradius III, Axelay.)
      if (r.bank > 255) m.argumentHigh(r.bankWhich, uint8_t(r.bank >> 8));
      if (m.finish(uint64_t(10 * kSecond))) m.runSound(m.clock() + uint64_t(0.05 * kSecond)), m.keep(s);
      it = banks_.emplace(key, std::move(s)).first;
    }
    if (it->second.empty()) return false;
    // (Both told to one and the same call: first the set, then the song, by calling once more. Super Punch-Out.)
    if (r.loud >= 0 && r.bankAt == r.at) { m.back(it->second), m.backRegisters(here); return true; }
    m.back(here), m.backSound(it->second);
    return true;
  }

  // Asks for a number and leaves the machine right after it.
  bool hand(const SnesRecipe& r, const SnesSong& s) {
    if (!stand(r)) return false;
    if (s.before >= 0) {
      m.argument(r.which, uint8_t(s.before));
      if (r.loud >= 0) m.argument(r.with, uint8_t(r.loud));
      if (!m.finish(uint64_t(r.most / 1000.0 * kSecond))) return false;
      m.runSound(m.clock() + uint64_t(0.4 * kSecond));
      m.backRegisters(at(r.fill, r.at));
    }
    std::vector<uint8_t> asked;
    if (exact && r.which < SnesMachine::kSaid) m.keep(asked);
    m.argument(r.which, uint8_t(s.number));
    if (r.loud >= 0) m.argument(r.with, uint8_t(r.loud));
    m.notes.clear(), m.begun = 0, from = m.clock();
    if (!m.finish(uint64_t(r.most / 1000.0 * kSecond))) return false;
    if (r.after) m.run(m.clock() + uint64_t(r.after) * kFrame);
    settle();
    if (!asked.empty() && !m.lost()) begin(r, s, asked);
    return !m.lost();
  }
  bool exact = false;  // the song is to be kept: from its very beginning
  double cut = 0;      // seconds that would have been missing, for the last song asked for

  // The game may wait for a long time in that function while the song plays already (Final Fantasy: Mystic Quest: 2.5 seconds, then
  // it tells one thing more). The song begins where the last thing before its first note was told: when the sound chip alone plays
  // the same from there on. Otherwise right after the last thing told at all.
  void begin(const SnesRecipe& r, const SnesSong& s, const std::vector<uint8_t>& asked) {
    cut = 0;
    const uint64_t end = m.clock(), beyond = end + uint64_t(2 * kSecond);
    if (end < from + uint64_t(0.12 * kSecond) || m.notes.empty()) return;
    std::vector<uint8_t> late;
    const std::vector<SnesNote> notes = m.notes;
    const uint32_t begun = m.begun;
    m.keep(late);
    m.back(asked), m.argument(r.which, uint8_t(s.number));
    if (r.loud >= 0) m.argument(r.with, uint8_t(r.loud));
    m.notes.clear(), m.begun = 0, m.ports.clear(), m.listenPorts = true;
    struct Then { std::vector<uint8_t> state; std::vector<SnesNote> notes; uint32_t begun = 0; uint64_t at = 0; } first, last;
    const auto now = [&](Then& t) { m.keep(t.state), t.notes = m.notes, t.begun = m.begun, t.at = m.clock(); };
    std::vector<SnesNote> all;  // everything after `first`
    int since = 99;
    while (m.clock() + kFrame / 2 < beyond && !m.lost()) {
      const uint64_t said = m.said;
      const size_t had = m.notes.size();
      m.run(std::min(m.clock() < end ? end : beyond, m.clock() + kFrame));
      if (first.at) all.insert(all.end(), m.notes.begin() + long(std::min(had, m.notes.size())), m.notes.end());
      if (m.said != said) {
        since = 0, m.notes.clear(), m.begun = 0;
        // (What sounded before a great deal more was sent is not this song yet.)
        if (all.empty() || m.wrote > 60) now(first), all.clear();
      } else ++since;
      m.wrote = 0;
      if (since <= 2 && m.clock() <= end) {
        now(last);
        if (since && all.empty()) now(first);
      }
    }
    m.listenPorts = false, m.ports.clear();
    const bool lost = m.lost();
    const auto take = [&](const Then& t) { m.back(t.state), m.notes = t.notes, m.begun = t.begun, cut = double(end - t.at) / kSecond, from = t.at; };
    if (!lost && !first.state.empty() && all.size() >= 4 && end >= first.at + uint64_t(0.1 * kSecond)) {
      m.back(first.state), m.notes.clear();
      m.runSound(beyond);
      size_t same = 0;
      for (const SnesNote& a : all) {
        for (const SnesNote& b : m.notes) {
          if (b.voice != a.voice || b.pitch != a.pitch || b.sample != a.sample || std::abs(int(b.loud) - int(a.loud)) > 3) continue;
          if (std::llabs(int64_t(b.time) - int64_t(a.time)) > int64_t(kFrame * 2)) continue;
          ++same;
          break;
        }
      }
      if (same * 20 >= all.size() * 19 && m.notes.size() * 19 <= all.size() * 20) { take(first); return; }
    }
    if (!lost && !last.state.empty() && end >= last.at + uint64_t(0.1 * kSecond)) take(last);
    else m.back(late), m.notes = notes, m.begun = begun;
  }
  uint64_t from = 0;
  int waited = 0;  // pictures, for the last song asked for

  // The game may still be sending the song's instruments when its function is back (Final Fantasy: Mystic Quest): then it goes on
  // until they are there. One that sends all the time is left alone.
  void settle() {
    std::vector<uint8_t> was, sent;
    const std::vector<SnesNote> notes = m.notes;
    std::vector<SnesNote> notesThen;
    const uint32_t begun = m.begun;
    uint32_t begunThen = 0;
    waited = 0;
    m.keep(was);
    m.wrote = 0, m.ports.clear(), m.listenPorts = true;
    int quiet = 0;
    for (int frames = 1; frames <= 300 && quiet < (waited ? 6 : 1) && !m.lost(); ++frames) {
      m.wrote = 0;
      m.run(m.clock() + kFrame);
      if (m.wrote < 24) { ++quiet; continue; }
      quiet = 0, waited = frames;
      m.keep(sent), notesThen = m.notes, begunThen = m.begun;
    }
    m.listenPorts = false, m.ports.clear();
    if (!waited || quiet < 6 || m.lost()) m.back(was), m.notes = notes, m.begun = begun, waited = 0;
    else m.back(sent), m.notes = notesThen, m.begun = begunThen;
  }

  // `same`: what another number brought; nothing comes back (back = false) as soon as this is seen to be just that.
  // `hum`: what plays anyway; when nothing else is heard in half the time, the rest is not waited for.
  Heard ask(const SnesRecipe& r, int number, double seconds, int before = -1, const Heard* same = nullptr, const Heard* hum = nullptr) {
    SnesSong s;
    s.number = number, s.before = before;
    Heard h;
    h.back = hand(r, s);
    if (!h.back) return h;
    from = std::max(from, m.notes.empty() ? m.clock() : from);
    if (same) {
      const double first = std::min(1.6, seconds / 3);
      m.runSound(from + uint64_t(first * kSecond));
      Heard early = h;
      heard(early, first);
      size_t n = 0;
      while (n < same->notes.size() && double(same->notes[n].time) < first * kSecond) ++n;
      bool equal = early.notes.size() + 1 >= n && n + 1 >= early.notes.size() && n > 0;
      for (size_t i = 0; equal && i + 1 < std::min(n, early.notes.size()); ++i) equal = tone(early.notes[i]) == tone(same->notes[i]);
      if (equal) { h.back = false; return h; }
    }
    if (hum) {
      m.runSound(from + uint64_t(seconds / 2 * kSecond));
      Heard early = h;
      if (fresh(heard(early, seconds / 2), *hum).size() < 2) return *hum;
    }
    m.runSound(from + uint64_t(seconds * kSecond));
    return heard(h, seconds);
  }
  // The same moment when nothing is asked for.
  Heard hum(const SnesRecipe& r, double seconds) {
    Heard h;
    h.back = stand(r);
    m.notes.clear(), from = m.clock();
    m.runSound(from + uint64_t(seconds * kSecond));
    return heard(h, seconds);
  }

private:
  std::map<std::pair<uint16_t, uint64_t>, std::vector<uint8_t>> states_;
  std::map<std::pair<uint64_t, int>, std::vector<uint8_t>> banks_;

  Heard& heard(Heard& h, double seconds) {
    h.notes = m.notes;
    std::set<uint32_t> kinds, voices;
    for (SnesNote& n : h.notes) n.time = n.time > from ? n.time - from : 0, kinds.insert(tone(n)), voices.insert(n.voice);
    h.kinds = int(kinds.size()), h.voices = int(voices.size());
    if (!h.notes.empty()) h.span = double(h.notes.back().time - h.notes.front().time) / kSecond;
    h.print = printOf(h.notes, seconds * 0.8);
    return h;
  }
};

// What of it is new, when something played before.
std::vector<SnesNote> fresh(const Heard& h, const Heard& hum) {
  if (hum.notes.size() < 3) return h.notes;
  std::unordered_map<uint32_t, std::vector<uint64_t>> was;
  for (const SnesNote& n : hum.notes) was[tone(n)].push_back(n.time);
  // (It may have gone on for a moment longer, or less, before the one was listened to than before the other.)
  std::map<int, int> votes;
  constexpr double kBin = 0.01 * kSecond;
  for (size_t i = 0; i < h.notes.size() && i < 60; ++i) {
    for (const uint64_t t : was[tone(h.notes[i])]) {
      const double by = double(h.notes[i].time) - double(t);
      if (std::fabs(by) < 0.9 * kSecond) ++votes[int(std::floor(by / kBin))];
    }
  }
  auto near = [&](int bin) { int n = 0; for (int b = bin - 1; b <= bin + 1; ++b) if (const auto v = votes.find(b); v != votes.end()) n += v->second; return n; };
  int shift = 0, most = near(0);
  for (const auto& [bin, n] : votes) if (near(bin) > most + 2) most = near(bin), shift = bin;
  std::vector<SnesNote> left;
  for (const SnesNote& n : h.notes) {
    bool same = false;
    for (const uint64_t t : was[tone(n)]) same = same || std::fabs(double(t) + (shift ? (shift + 0.5) * kBin : 0) - double(n.time)) < 0.03 * kSecond;
    if (!same) left.push_back(n);
  }
  return left;
}
// The moments, 20 thousandths of a second each, in which a note begins.
std::set<int> begins(const std::vector<SnesNote>& notes) {
  std::set<int> out;
  for (const SnesNote& n : notes) out.insert(int(double(n.time) / kSecond * 50));
  return out;
}
// How far two of them agree: 0 is chance, 1 the same rhythm.
double agree(const std::set<int>& a, const std::set<int>& b, double seconds) {
  auto covers = [&](const std::set<int>& x, const std::set<int>& y, double& chance) {
    std::set<int> wide;
    for (const int v : y) wide.insert(v - 1), wide.insert(v), wide.insert(v + 1);
    chance = double(wide.size()) / (seconds * 50);
    int n = 0;
    for (const int v : x) n += int(wide.count(v));
    return x.empty() ? 0.0 : double(n) / double(x.size());
  };
  double ca = 0, cb = 0;
  const double same = std::min(covers(a, b, ca), covers(b, a, cb)), chance = std::max(ca, cb);
  return chance > 0.9 ? 0 : (same - chance) / (1 - chance);
}
// Every four notes in a row of a voice: two songs share next to none, one song begun at two places most of them.
std::set<uint64_t> phrases(const std::vector<SnesNote>& notes) {
  std::array<std::vector<uint32_t>, 8> voices;
  for (const SnesNote& n : notes) voices[n.voice & 7].push_back(uint32_t(n.pitch) << 8 | n.sample);
  std::set<uint64_t> out;
  for (const auto& v : voices) for (size_t i = 0; i + 4 <= v.size(); ++i) {
    if (std::set<uint32_t>(v.begin() + int64_t(i), v.begin() + int64_t(i) + 4).size() >= 3) out.insert(uint64_t(v[i]) << 48 ^ uint64_t(v[i + 1]) << 32 ^ uint64_t(v[i + 2]) << 16 ^ v[i + 3]);
  }
  return out;
}
// Different numbers brought these. Are they one song, begun at other places or with something else on top? Or notes of any
// height whatever, all from one sample: that is data which is no music.
bool noSongs(const std::vector<const std::vector<SnesNote>*>& all, double seconds) {
  int pairs = 0, alike = 0, sung = 0, shared = 0, plain = 0;
  std::vector<std::set<int>> when;
  std::vector<std::set<uint64_t>> what;
  for (const auto* notes : all) {
    when.push_back(begins(*notes)), what.push_back(phrases(*notes));
    std::set<int> samples;
    size_t low = 0;
    for (const SnesNote& n : *notes) samples.insert(n.sample), low += n.pitch < 14;
    plain += samples.size() == 1 && low * 4 > notes->size();
  }
  if (all.size() >= 6 && plain * 2 > int(all.size())) return true;
  for (size_t i = 0; i < all.size(); ++i) for (const size_t by : {1, 2, 3, 7, 12}) if (i + by < all.size()) {
    if (when[i].size() >= 8 && when[i + by].size() >= 8) ++pairs, alike += agree(when[i], when[i + by], seconds) > 0.5;
    const auto &a = what[i], &b = what[i + by];
    if (a.size() < 4 || b.size() < 4) continue;
    size_t both = 0;
    for (const uint64_t p : a) both += b.count(p);
    ++sung, shared += both * 5 >= std::min(a.size(), b.size());
  }
  return (pairs >= 6 && alike * 10 > pairs * 4) || (sung >= 6 && shared * 2 > sung);
}
bool tune(const std::vector<SnesNote>& notes) {
  std::set<uint32_t> kinds;
  for (const SnesNote& n : notes) kinds.insert(tone(n));
  return notes.size() >= 7 && kinds.size() >= 4 && double(notes.back().time - notes.front().time) > 1.1 * kSecond;
}
// Music, not an effect: it still goes on after `seconds`.
bool lasting(const std::vector<SnesNote>& notes, double seconds) {
  if (!tune(notes) || double(notes.back().time) < 0.7 * seconds * kSecond) return false;
  std::set<int> voices, parts;
  for (const SnesNote& n : notes) voices.insert(n.voice), parts.insert(int(double(n.time) / kSecond / (seconds / 4)));
  return voices.size() >= 2 && parts.size() >= 3;
}

std::string named(uint32_t which) {
  char text[24];
  if (which >= SnesMachine::kOther) std::snprintf(text, sizeof text, "function %06x", which & 0xFFFFFF);  // (and what is told first)
  else if (which >= SnesMachine::kSaid) std::snprintf(text, sizeof text, "port %u said %02x", which >> 8 & 3, which & 255);
  else std::snprintf(text, sizeof text, which < 8 ? "register %x" : "memory %x", which < 8 ? which : which - 8);
  return text;
}

} // namespace


// `still`: the last step goes on as long as this says so, when the time for the others is up.
SnesFinds snesSearch(SnesMachine& m, const std::function<bool()>& more, const std::function<void(const std::string&)>& say, const std::function<bool()>& still, const std::vector<SnesSign>* signs) {
  SnesFinds finds;
  Asker asker(m, more);
  auto tell = [&](const char* format, auto... values) {
    if (!say) return;
    char line[300];
    std::snprintf(line, sizeof line, format, values...);
    say(line);
  };

  // First: the game runs by itself, and everything that is told to the sound chip is written down.
  uint16_t fill = 0x55;
  std::vector<SnesNote> notes;
  std::vector<SnesCall> calls;
  std::unordered_map<uint32_t, SnesMachine::Rare> rare;
  for (const double seconds : {70.0, 170.0}) {
    for (const uint16_t f : {uint16_t(0x55), uint16_t(0), uint16_t(0x155), uint16_t(0x100)}) {
      m.power(f);
      m.calls.clear(), m.notes.clear(), m.rare.clear(), m.watching = m.listRare = true;
      for (double t = 1; t <= seconds && !m.lost() && more(); ++t) m.run(uint64_t(t * kSecond));
      m.watching = m.listRare = false;
      if (m.notes.size() > notes.size() || (m.notes.size() == notes.size() && m.calls.size() > calls.size())) notes = m.notes, calls = m.calls, fill = f, rare.swap(m.rare);
      if (notes.size() >= 40) break;
    }
    if (notes.size() >= 40) break;
  }
  // (A game that is only quiet while nobody plays may still have told the sound chip which song it wants.)
  if (calls.empty() || (notes.size() < 8 && std::count_if(calls.begin(), calls.end(), [](const SnesCall& c) { return c.told; }) < 3)) {
    tell("silent: %d notes, %d calls", int(notes.size()), int(calls.size()));
    if (say) say("  " + m.where());
    return finds;
  }

  // How much of what is heard after a moment was not heard right before it.
  auto news = [&](uint64_t time) {
    const uint64_t window = uint64_t(2.5 * kSecond);
    auto first = [&](uint64_t t) { return std::lower_bound(notes.begin(), notes.end(), t, [](const SnesNote& n, uint64_t v) { return n.time < v; }); };
    std::set<uint32_t> before, after;
    for (auto i = first(time > window ? time - window : 0), e = first(time); i != e; ++i) before.insert(tone(*i));
    for (auto i = first(time), e = first(time + window); i != e; ++i) if (!before.count(tone(*i))) after.insert(tone(*i));
    return int(after.size());
  };

  // Last: where no number brings songs, those the game plays by itself while nobody touches it.
  auto asPlayed = [&]() {
    int had = 0;
    for (const auto& songs : finds.songs) had += int(std::count_if(songs.begin(), songs.end(), [](const SnesSong& s) { return s.notes; }));
    if (had >= 5) return;
    // Each moment something new began: the first call that told the chip about it.
    std::vector<std::pair<int, size_t>> moments;
    for (size_t i = 0; i < calls.size(); ++i) {
      if (!calls[i].told) continue;
      const int n = news(calls[i].time);
      if (n < 5) continue;
      if (!moments.empty() && calls[i].time < calls[moments.back().second].time + uint64_t(3 * kSecond)) {
        if (n > moments.back().first) moments.back() = {n, i};
      } else {
        moments.push_back({n, i});
      }
    }
    std::vector<std::vector<SnesNote>> found;
    int added = 0;
    for (const auto& [n, i] : moments) {
      if (added >= 8 || !(still ? still() : more())) break;
      SnesRecipe r;
      r.fill = fill, r.at = calls[i].time, r.which = 0;
      for (const int after : {6, 45, 120, 240}) {
        r.after = after;
        m.back(asker.at(fill, r.at));
        SnesSong s;
        s.number = m.argument(0);
        const Heard h = asker.ask(r, s.number, 12);
        if (!h.back || !lasting(h.notes, 12)) continue;
        bool other = true;
        const auto mine = phrases(h.notes);
        for (const auto& had : found) {
          const auto theirs = phrases(had);
          size_t both = 0;
          for (const uint64_t p : mine) both += theirs.count(p);
          if (both * 4 >= std::max<size_t>(1, std::min(mine.size(), theirs.size()))) other = false;
        }
        if (!other) break;
        s.print = h.print, s.notes = true;
        found.push_back(h.notes);
        finds.recipes.push_back(r), finds.songs.push_back({s}), ++added;
        break;
      }
    }
    if (added) tell("  %d tunes the game plays by itself", added);
  };

  bool hinted = false;
  // The functions, each with the moments it was followed by something new.
  struct Place { uint32_t function; std::vector<std::pair<int, size_t>> moments; int calls = 0; uint32_t most = 0; };
  std::map<uint32_t, Place> byFunction;
  for (size_t i = 0; i < calls.size(); ++i) {
    Place& p = byFunction[calls[i].function];
    p.function = calls[i].function, ++p.calls, p.most = std::max(p.most, calls[i].told);
    const int n = news(calls[i].time);
    if (n >= 4) p.moments.push_back({n, i});
  }
  std::vector<Place*> places;
  for (auto& [f, p] : byFunction) {
    if (p.moments.empty()) continue;
    std::stable_sort(p.moments.begin(), p.moments.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    places.push_back(&p);
  }
  // (The one before the most news first; called seldom before called all the time.)
  std::stable_sort(places.begin(), places.end(), [](const Place* a, const Place* b) { return a->moments[0].first * 8 - std::min(a->calls, 60) > b->moments[0].first * 8 - std::min(b->calls, 60); });
  tell("%d notes, %d calls of %d functions, %d before something new", int(notes.size()), int(calls.size()), int(byFunction.size()), int(places.size()));

  // Second: which of them is told the number of a song, and where.
  struct Way { SnesRecipe recipe; int tunes = 0; uint32_t function = 0; bool address = false; };
  std::vector<Way> ways;
  std::set<std::pair<uint32_t, uint32_t>> tried;  // function and argument
  int looked = 0;
  (void)signs;
  for (const Place* p : places) {
    if (hinted || !more() || ++looked > 24) break;
    for (size_t k = 0; k < std::min<size_t>(2, p->moments.size()); ++k) {
      const SnesCall& call = calls[p->moments[k].second];
      SnesRecipe r;
      r.fill = fill, r.at = call.time;
      const std::vector<uint8_t>& here = asker.at(fill, call.time);
      // What it reads, and which of that changes what the chip is told.
      m.back(here);
      m.said = 0, m.ports.clear(), m.listenPorts = true;
      m.follow(700);
      const bool back = m.finish(uint64_t(6 * kSecond));
      m.listenPorts = false;
      const uint64_t base = m.said;
      const std::vector<uint32_t> read = m.read;
      const uint64_t cost = m.clock() - call.time;
      if (!back) continue;
      r.most = uint32_t(std::min(10000.0, 400 + double(cost) / kSecond * 3000));
      const uint64_t most = uint64_t(r.most / 1000.0 * kSecond);
      std::vector<uint32_t> arguments{0, 1, 2}, spoken;
      if (m.ports.size() <= 48) {
        for (const uint32_t w : m.ports) if (std::find(spoken.begin(), spoken.end(), SnesMachine::kSaid | w) == spoken.end()) spoken.push_back(SnesMachine::kSaid | w);
      }
      const bool loads = m.ports.size() > 300;
      for (const uint32_t a : read) arguments.push_back(8 + a);
      if (cost > uint64_t(0.2 * kSecond) && arguments.size() > 200) arguments.resize(200);
      std::vector<uint32_t> matters;
      for (const uint32_t a : arguments) {
        if (!more() || matters.size() >= 24) break;
        for (const int by : {1, 6}) {
          m.back(here);
          m.argument(a, uint8_t(m.argument(a) + by));
          m.said = 0, m.listenPorts = true;
          m.finish(most);
          m.listenPorts = false;
          if (m.said == base) continue;
          matters.push_back(a);
          break;
        }
      }
      if (spoken.size() <= 10) matters.insert(matters.end(), spoken.begin(), spoken.end());
      tell("  %06x at %.2f: %d calls, %u told, reads %d, %d matter, took %.3f s", p->function, double(call.time) / kSecond, p->calls, call.told, int(read.size()), int(matters.size()), double(cost) / kSecond);
      const double listen = 8;
      const Heard hum = asker.hum(r, listen);
      for (const int after : {0, 6, 45}) {
        if (after > 6 && !loads) break;
        r.after = after;
        // What comes of it with the number the game gave.
        m.back(here);
        r.which = 0;  // (A as it was: nothing is changed)
        const Heard usual = asker.ask(r, m.argument(0), listen);
        bool found = false;
        const size_t before = ways.size();
        for (const uint32_t a : matters) {
          if (!more()) break;
          if (a >= 8 && !tried.insert({a << 2 | uint32_t(after > 0) | uint32_t(after > 6) << 1, uint32_t(call.time / kFrame)}).second) continue;
          r.which = a;
          r.loud = -1;
          std::vector<Heard> tunes;
          std::vector<int> theirs;
          int asked = 0;
          // (Its neighbours first: they are the likeliest to be songs too.)
          m.back(here);
          const int own = m.argument(a);
          std::vector<int> probe;
          for (const int v : {own + 1, own - 1, own + 2, own - 2, own + 4, 1, 2, 3, 5, own + 3, 8, 11, 14, 18, 24}) {
            if (v >= 0 && v < 256 && v != own && std::find(probe.begin(), probe.end(), v) == probe.end()) probe.push_back(v);
          }
          for (const int v : probe) {
            if (++asked > 7 && tunes.empty()) break;
            if (tunes.size() >= 10) break;
            Heard h = asker.ask(r, v, listen, -1, &usual);
            if (!h.back) continue;
            // New against what played before, against what the game's own number brings, and against the other numbers'.
            h.notes = fresh(h, hum);
            if (!lasting(h.notes, listen) || !lasting(fresh(h, usual), listen)) continue;
            bool other = true;
            for (const Heard& t : tunes) other = other && lasting(fresh(h, t), listen);
            if (other) tunes.push_back(std::move(h)), theirs.push_back(v);
          }
          if (tunes.empty()) continue;
          if (tunes.size() >= 4) {
            std::vector<const std::vector<SnesNote>*> all;
            for (const Heard& t : tunes) all.push_back(&t.notes);
            if (noSongs(all, listen)) { tell("    %s after %d: %d tunes that are one", named(a).c_str(), after, int(tunes.size())); continue; }
          }
          tell("    %s after %d: %d tunes", named(a).c_str(), after, int(tunes.size()));
          // Nothing but silent notes? Then the game turns the volume up later on: what it says here is to be loud at once.
          auto mute = [](const std::vector<SnesNote>& notes) {
            size_t n = 0;
            for (const SnesNote& note : notes) n += !note.loud;
            return notes.size() >= 4 && n * 20 > notes.size() * 17;
          };
          if (tunes.size() >= 2 && mute(tunes[0].notes) && mute(tunes[1].notes)) {
            for (const uint32_t b : matters) {
              if (b == a || r.loud >= 0 || !more()) continue;
              r.with = b;
              for (const int volume : {0xFF, 0x7F}) {
                r.loud = volume;
                const Heard h = asker.ask(r, theirs[0], listen);
                if (h.back && h.notes.size() * 2 > tunes[0].notes.size() && !mute(h.notes) && fresh(h, tunes[0]).size() * 3 < h.notes.size()) break;
                r.loud = -1;
              }
            }
            tell(r.loud >= 0 ? "    silent; loud with %s = %02x" : "    silent, whatever is said (%s, %d)", named(r.with).c_str(), r.loud);
          }
          ways.push_back({r, int(tunes.size()), p->function}), found = found || tunes.size() >= 2;
        }
        // (Tunes from three places next to each other: where the song lies, an address, not its number. Super Mario RPG, NBA Jam.
        // Looked further, and only taken when there is nothing else.)
        for (size_t i = before; i < ways.size(); ++i) {
          int beside = 0;
          for (size_t j = before; j < ways.size(); ++j) beside += ways[j].tunes >= 5 && ways[j].recipe.which >= 8 && ways[i].recipe.which >= 8 && ways[j].recipe.which + 5 >= ways[i].recipe.which && ways[i].recipe.which + 5 >= ways[j].recipe.which;
          ways[i].address = beside >= 3;
        }
        if (found) break;
      }
    }
    int best = 0;
    for (const Way& w : ways) if (!w.address) best = std::max(best, w.tunes);
    if (best >= 8 || (best >= 5 && looked >= 6)) break;
  }
  // Or the number is only written down by one function, and the music sent later by another, once a picture (Konami: Super
  // Castlevania IV): a function called now and then, after which something else is sent when its number is another.
  int found = 0;
  for (const Way& w : ways) if (!w.address) found = std::max(found, w.tunes);
  // Or a number lies there and counts only once a flag is set (Super Punch-Out: the song in 322, taken when the top bit of 326 is
  // set). What is read only with the flag on is the number then.
  struct Flagged { SnesRecipe recipe; uint32_t function; };
  std::vector<Flagged> flagged;  // those that brought anything at all
  if (found < 4 && !hinted) {
    std::set<std::pair<uint64_t, uint64_t>> pairs;
    // Functions called all the time, those that look at the least first; where something new began and a while after each set was
    // brought (the songs there are may not be in the sound chip before).
    std::vector<uint64_t> after;
    for (const SnesCall& c : calls) if (c.told > 300 && (after.empty() || c.time > after.back() + uint64_t(1.5 * kSecond))) after.push_back(c.time);
    struct Spot { size_t reads; const Place* p; const SnesCall* call; };
    std::vector<Spot> spots;
    for (const Place* p : places) {
      if (p->calls < 100) continue;
      std::vector<const SnesCall*> moments{&calls[p->moments[0].second]};
      for (size_t i = after.size(); i-- > 0 && moments.size() < 5;) {
        for (const SnesCall& c : calls) if (c.function == p->function && c.time > after[i] + uint64_t(1.2 * kSecond)) { moments.push_back(&c); break; }
      }
      m.back(asker.at(fill, moments[0]->time));
      m.follow(700);
      if (!m.finish(uint64_t(kSecond)) || m.read.empty() || m.read.size() > 200) continue;
      for (const SnesCall* c : moments) spots.push_back({m.read.size(), p, c});
    }
    std::stable_sort(spots.begin(), spots.end(), [](const Spot& a, const Spot& b) { return a.reads < b.reads; });
    std::set<uint32_t> functions;
    for (const Spot& spot : spots) {
      const Place* p = spot.p;
      if (!more() || found >= 4) break;
      if (functions.insert(p->function).second && functions.size() > 3) break;
      const SnesCall& call = *spot.call;
      const std::vector<uint8_t>& here = asker.at(fill, call.time);
      const auto reads = [&](uint64_t most) {
        m.follow(700);
        return m.finish(most) ? std::set<uint32_t>(m.read.begin(), m.read.end()) : std::set<uint32_t>();
      };
      m.back(here);
      const uint64_t begin = m.clock();
      const std::set<uint32_t> usual = reads(uint64_t(kSecond));
      const uint64_t most = (m.clock() - begin) * 3 + uint64_t(0.05 * kSecond);
      if (usual.empty() || usual.size() > 200) continue;
      SnesRecipe r;
      r.fill = fill, r.at = call.time, r.most = 1000, r.after = 6;  // (it may be told only the next time round)
      const double listen = 8;
      const Heard hum = asker.hum(r, listen);
      for (const uint32_t flag : usual) {
        if (!more()) break;
        for (const int on : {0x80, 1, 0xFF}) {
          m.back(here);
          if (m.argument(8 + flag)) break;  // (It is on already, or no flag.)
          m.argument(8 + flag, uint8_t(on));
          const std::set<uint32_t> then = reads(most);
          std::vector<uint32_t> news;
          for (const uint32_t a : then) if (!usual.count(a)) news.push_back(a);
          if (news.empty() || news.size() > 10) continue;
          bool any = false;
          for (const uint32_t a : news) {
            if (!more() || !pairs.insert({call.time / uint64_t(0.5 * kSecond), uint64_t(flag) << 24 | a}).second) continue;
            r.which = 8 + a, r.with = 8 + flag, r.loud = on;
            std::vector<Heard> tunes;
            int asked = 0;
            std::set<uint64_t> brought;
            // (The songs may all have high numbers: 60 and up there.)
            for (const int v : {1, 2, 4, 6, 9, 12, 20, 32, 48, 64, 80, 96, 98, 100, 104, 108, 112, 120, 128, 129, 131, 134, 144, 160}) {
              if (!more()) break;
              if (++asked > 10 && (a != news[0] && tunes.empty())) break;
              Heard h = asker.ask(r, v, listen);
              if (!h.back) continue;
              h.notes = fresh(h, hum);
              if (!h.notes.empty()) brought.insert(h.print);
              if (!lasting(h.notes, listen)) continue;
              bool other = true;
              for (const Heard& t : tunes) other = other && lasting(fresh(h, t), listen);
              if (other) tunes.push_back(std::move(h));
            }
            if (brought.size() >= 3 && std::none_of(flagged.begin(), flagged.end(), [&](const Flagged& f) { return f.recipe.which == r.which && f.recipe.with == r.with; })) flagged.push_back({r, p->function});
            if (tunes.size() < 2) continue;
            std::vector<const std::vector<SnesNote>*> all;
            for (const Heard& t : tunes) all.push_back(&t.notes);
            if (tunes.size() >= 4 && noSongs(all, listen)) continue;
            tell("  %s with %s = %02x at %.2f (%06x): %d tunes", named(r.which).c_str(), named(r.with).c_str(), on, double(call.time) / kSecond, p->function, int(tunes.size()));
            ways.push_back({r, int(tunes.size()), p->function}), found = std::max(found, int(tunes.size())), any = true;
          }
          if (any) break;
        }
      }
    }
  }
  if (found < 8 && !hinted) {
    std::vector<uint64_t> sent;  // when much was sent
    for (const SnesCall& c : calls) if (c.told > 300 && (sent.empty() || c.time > sent.back() + uint64_t(0.3 * kSecond))) sent.push_back(c.time);
    std::vector<SnesCall> quiet, early;
    std::map<std::pair<uint64_t, uint32_t>, uint64_t> sending;  // when what an early one asks for was sent
    for (const auto& [f, r] : rare) {
      if (r.count > 60) continue;
      int taken = 0;
      for (const SnesCall& c : r.first) {
        if (taken >= 2 || c.time < uint64_t(0.5 * kSecond)) continue;
        for (const uint64_t t : sent) if (c.time <= t && t - c.time < uint64_t(0.7 * kSecond)) { quiet.push_back(c), ++taken; break; }
      }
      // (A tune may fade out before the next one is sent: Fire Emblem, Thracia 776.)
      if (taken || r.count > 12) continue;
      for (const SnesCall& c : r.first) {
        if (taken >= 2 || c.time < uint64_t(0.5 * kSecond)) continue;
        for (const uint64_t t : sent) if (c.time <= t && t - c.time < uint64_t(3 * kSecond)) { early.push_back(c), sending[{c.time, c.function}] = t, ++taken; break; }
      }
    }
    std::sort(quiet.begin(), quiet.end(), [](const SnesCall& a, const SnesCall& b) { return a.time < b.time; });
    // (The nearest to what was sent first.)
    std::sort(early.begin(), early.end(), [&](const SnesCall& a, const SnesCall& b) { return sending[{a.time, a.function}] - a.time < sending[{b.time, b.function}] - b.time; });
    const size_t near = quiet.size();
    quiet.insert(quiet.end(), early.begin(), early.end());
    tell("  %d functions, %d calls right before much was sent", int(rare.size()), int(near));
  if (quiet.size() > near) tell("  %d more a while before", int(quiet.size() - near));
    int tests = 0, better = 0;
    std::set<uint32_t> done;
    for (size_t q = 0; q < quiet.size(); ++q) {
      const SnesCall& c = quiet[q];
      if (!more() || ++tests > 200 || better >= 3 || (q >= near && better)) break;
      if (done.count(c.function)) continue;
      const uint64_t wait = q >= near ? sending[{c.time, c.function}] - c.time : 0;
      const std::vector<uint8_t> here = asker.at(fill, c.time);
      const uint64_t until = c.time + wait + uint64_t(1.6 * kSecond);
      const auto saying = [&](int which, int by, size_t& much) {
        m.back(here), m.said = 0, m.wrote = 0, m.ports.clear(), m.listenPorts = true;
        if (which >= 0) m.argument(uint32_t(which), uint8_t(m.argument(uint32_t(which)) + by));
        m.run(until);
        m.listenPorts = false, much = size_t(m.wrote);
        return m.lost() ? uint64_t(0) : m.said;
      };
      size_t usual = 0, other = 0, third = 0;
      const uint64_t base = saying(-1, 0, usual);
      if (!base || usual < 300) continue;
      for (int which = 0; which < 3 && more(); ++which) {
        const uint64_t two = saying(which, 2, other), four = saying(which, 4, third);
        if (!two || !four || two == base || four == base || two == four || other < 60 || third < 60) continue;
        SnesRecipe r;
        r.fill = fill, r.at = c.time, r.which = uint32_t(which), r.most = 1000;
        std::vector<Heard> tunes;
        for (int after : {100, 220}) {  // (it may take the game seconds to send it all)
          after += int(wait / kFrame);
          r.after = after, tunes.clear();
          m.back(here);
          const int own = m.argument(uint32_t(which));
          const Heard mine = asker.ask(r, own, 7);
          if (!mine.back) break;
          int asked = 0;
          for (const int v : {own + 2, own - 2, own + 4, own - 4, own + 6, own + 1, own - 1, own + 3, 2, 4, 8, 12, 16, 20, 5, 9, 11}) {
            if (v < 0 || v > 255 || v == own || tunes.size() >= 10 || (++asked > 8 && tunes.empty())) continue;
            Heard h = asker.ask(r, v, 7);
            if (!h.back || !lasting(h.notes, 7) || !lasting(fresh(h, mine), 7)) continue;
            bool another = true;
            for (const Heard& t : tunes) another = another && lasting(fresh(h, t), 7);
            if (another) tunes.push_back(std::move(h));
          }
          tell("  %06x at %.2f (%llx), %s = %02x: sends other things, %d tunes after %d", c.function, double(c.time) / kSecond, static_cast<unsigned long long>(c.time), named(uint32_t(which)).c_str(), own, int(tunes.size()), after);
          if (tunes.size() >= 3) break;
        }
        if (tunes.size() < 3) continue;
        ways.push_back({r, int(tunes.size()) + 4, c.function}), done.insert(c.function), ++better;
        break;
      }
    }
  }
  // (An address counts as next to nothing where a number was found.)
  const bool numbers = std::any_of(ways.begin(), ways.end(), [](const Way& w) { return !w.address && w.tunes >= 4; });
  for (Way& w : ways) if (w.address && numbers) w.tunes = 1;
  std::stable_sort(ways.begin(), ways.end(), [](const Way& a, const Way& b) { return a.tunes * 4 - std::min(a.recipe.after, 8) / 3 > b.tunes * 4 - std::min(b.recipe.after, 8) / 3; });

  // The sound program looks a song up in a list: for the number n it reads the place B + d * n. What is asked for beyond
  // the end of that list sounds too, but is no song. The list ends where the first of the things it points to begins.
  auto beyond = [&](const SnesRecipe& r, const std::vector<SnesSong>& songs) {
    struct Asked { int number; bool tune; std::vector<uint8_t> read; };
    std::vector<Asked> asked;
    const int tunes = int(std::count_if(songs.begin(), songs.end(), [](const SnesSong& s) { return s.notes; }));
    int at = 0;
    for (const SnesSong& s : songs) {
      if (!s.notes || (at++ % std::max(1, tunes / 14))) continue;
      if (!more() || !asker.stand(r)) break;
      Asked a{s.number, true, {}};
      m.touch(&a.read);
      SnesSong one = s;
      one.before = -1;
      m.argument(r.which, uint8_t(s.number)), m.notes.clear();
      bool back = m.finish(uint64_t(r.most / 1000.0 * kSecond));
      if (back && r.after) m.run(m.clock() + uint64_t(r.after) * kFrame);
      if (back) m.runSound(m.clock() + uint64_t(0.12 * kSecond));
      m.touch(nullptr);
      if (back) asked.push_back(std::move(a));
    }
    int last = 256;
    if (asked.size() < 6) return last;
    // How many of them read each place.
    std::vector<uint8_t> many(0x10000);
    for (const Asked& a : asked) for (size_t i = 0; i < 0x10000; ++i) many[i] = uint8_t(many[i] + a.read[i]);
    struct List { int base, step, fits; };
    std::vector<List> lists;
    const size_t half = asked.size() / 2;
    for (const int step : {2, 1, 3, 4, 5, 6, 8}) {
      for (int place = 0x100; place < 0x10000; ++place) {
        if (!asked[0].read[size_t(place)] || many[size_t(place)] * 3 > int(asked.size())) continue;
        const int base = place - step * asked[0].number;
        int fits = 0, own = 0;
        for (size_t i = 0; i < asked.size(); ++i) {
          const int p = base + step * asked[i].number;
          if (p < 0x100 || p > 0xFFFE || !asked[i].read[size_t(p)]) { if (i < half) break; continue; }
          ++fits, own += many[size_t(p)] * 3 <= int(asked.size());
        }
        if (fits >= int(asked.size()) - int(asked.size()) / 4 && own * 10 >= fits * 7) lists.push_back({base, step, fits});
      }
    }
    if (lists.empty()) return last;
    // Two bytes that say where the song is: next to each other, or in two lists.
    m.back(asker.at(r.fill, r.at));
    if (!asker.stand(r)) return last;
    const int first = songs.front().number;
    auto end = [&](int low, int high, int step) {
      int limit = 0x10000, below = 0, above = 0, lowest = 0x10000;
      if (step == 1 && high != low) limit = std::max(low, high) > std::min(low, high) ? std::max(low, high) + std::min(asked[0].number, first) : limit;
      for (int v = std::min(asked[0].number, first); v < 256; ++v) {
        const int a = low + step * v, b = high + step * v;
        if (std::max(a, b) > 0xFFFF || (step == 1 ? std::min(a, b) : std::max(a, b)) >= limit) return v;
        const int to = m.soundMemory(uint16_t(a)) | m.soundMemory(uint16_t(b)) << 8;
        if (to < 0x200) continue;  // (a number without a song)
        if (to > std::max(a, b)) {
          if (step != 1 || to > std::max(low, high)) limit = std::min(limit, to), ++above;
        } else {
          // (The list lies behind the songs: one that points elsewhere is none of it.)
          if (below >= 4 && !above && to < lowest - 0x1800) return v;
          ++below, lowest = std::min(lowest, to);
        }
      }
      return 256;
    };
    for (const List& l : lists) {
      if (l.step >= 2) {
        for (const List& k : lists) if (k.step == l.step && k.base == l.base + 1) last = std::min(last, end(l.base, k.base, l.step));
      } else {
        for (const List& k : lists) if (k.step == 1 && std::abs(k.base - l.base) >= 4) last = std::min(last, end(l.base, k.base, 1));
      }
    }
    tell("    its list: %d candidates, first at %04x every %d; ends before %d", int(lists.size()), lists[0].base, lists[0].step, last);
    return last;
  };

  // Third: every number, at the best way's moment.
  std::set<uint64_t> known;
  // (A slow song has few notes in six seconds. How long it goes on tells it from an effect later.)
  auto slow = [](const std::vector<SnesNote>& own) {
    std::set<uint32_t> kinds;
    for (const SnesNote& n : own) kinds.insert(tone(n));
    return own.size() >= 3 && kinds.size() >= 2 && double(own.back().time - own.front().time) > 2.5 * kSecond;
  };
  std::map<int, std::vector<SnesNote>> rhythm;  // the notes of the songs asked for last
  std::set<int> sure;  // (SNESHAND: numbers with a ! were listened to; they are taken as they are)
  auto enumerate = [&](const SnesRecipe& r, const std::vector<int>& numbers, int patience) {
    rhythm.clear();
    std::vector<SnesSong> songs;
    const double seconds = 6;
    const Heard hum = asker.hum(r, seconds);
    if (!hum.back) return songs;
    int asked = 0;
    int good = -1;
    std::vector<Heard> heard;
    std::vector<int> again;
    auto add = [&](int v, int before, const Heard& h) {
      const std::vector<SnesNote> own = fresh(h, hum);
      bool other = !own.empty();
      // (A note in every moment is what data sounds like that is no music.)
      const std::set<int> when = begins(own);
      if (double(when.size()) > seconds * 50 * 0.45 && !sure.count(v)) return;
      if (other && tune(own) && !sure.count(v)) {
        Heard mine = h;
        mine.notes = own;
        for (const Heard& t : heard) if (!(other = lasting(fresh(mine, t), seconds) || !lasting(own, seconds))) break;
        if (other) heard.push_back(std::move(mine));
      }
      if (!other || (!known.insert(printOf(own, seconds * 0.8)).second && !sure.count(v))) return;
      SnesSong s;
      s.number = v, s.before = before, s.print = h.print;
      s.notes = tune(own) || sure.count(v);
      if (s.notes && good < 0) good = v;
      s.notes = s.notes || slow(own);
      if (s.notes && when.size() >= 8) rhythm[v] = own;
      songs.push_back(s);
    };
    for (const int v : numbers) {
      if (!more() || (++asked > patience && good < 0)) break;
      const Heard h = asker.ask(r, v, seconds, -1, nullptr, &hum);
      if (!h.back) continue;
      if (h.print == hum.print) { again.push_back(v); continue; }
      add(v, -1, h);
    }
    // What changed nothing may be what was playing already.
    if (good >= 0 && again.size() < 40) {
      const Heard other = asker.ask(r, good, seconds);
      for (const int v : again) {
        const Heard h = asker.ask(r, v, seconds, good);
        if (h.back && h.print != other.print && tune(fresh(h, other))) add(v, good, h);
      }
    }
    std::sort(songs.begin(), songs.end(), [](const SnesSong& a, const SnesSong& b) { return a.number < b.number; });
    if (std::count_if(songs.begin(), songs.end(), [](const SnesSong& s) { return s.notes; }) >= 12) {
      const int last = beyond(r, songs);
      songs.erase(std::remove_if(songs.begin(), songs.end(), [&](const SnesSong& s) { return s.notes && s.number >= last && !sure.count(s.number); }), songs.end());
    }
    return songs;
  };
  auto worth = [](const std::vector<SnesSong>& songs) { return int(std::count_if(songs.begin(), songs.end(), [](const SnesSong& s) { return s.notes; })); };
  size_t best = 0;
  std::vector<int> every(256);
  for (int i = 0; i < 256; ++i) every[size_t(i)] = i;
  for (Way& w : ways) w.recipe.most = 10000;
  // A number may also say how loud, how fast or from where on: then every one of them is the same tune, as long a round as
  // each other. A few of them, measured, tell.
  int measured = 0, goOn = 0;  // how many of them were measured, and how many neither end nor come round
  auto oneTune = [&](const SnesRecipe& r, const std::vector<SnesSong>& songs, int n) {
    measured = goOn = 0;
    // Or it shows at once.
    std::vector<const std::vector<SnesNote>*> all;
    for (const auto& [v, one] : rhythm) all.push_back(&one);
    if (noSongs(all, 6)) return true;
    std::vector<double> rounds;
    int tried = 0, skip = std::max(1, n / 7), at = 0;
    for (const SnesSong& s : songs) {
      if (!s.notes || at++ % skip || tried >= 7 || !more()) continue;
      SnesSong one = s;
      snesMeasure(m, r, one, more), ++tried;
      if (one.loop >= 0) rounds.push_back(one.seconds - one.loop);
      ++measured, goOn += one.loop < 0 && one.seconds > 179;
    }
    size_t most = 0;
    for (const double a : rounds) most = std::max(most, size_t(std::count_if(rounds.begin(), rounds.end(), [&](double b) { return std::fabs(a - b) < 0.05; })));
    return most >= 4 && int(most) * 2 > tried;
  };
  // Where hardly any of them ends or comes round, the number mostly means something else (Fire Emblem 4): then the next place is
  // tried as well, and is taken when its songs do.
  bool doubt = false, doubted = false;
  for (size_t i = 0; i < ways.size() && finds.recipes.size() < 3 && more(); ++i) {
    if (doubt && ways[i].recipe.which == finds.recipes.back().which) continue;
    if (doubt) known.clear();
    if (!finds.recipes.empty() && (ways[i].tunes < ways[0].tunes / 2 || (ways[i].function == ways[i - 1].function && ways[i].recipe.which == ways[i - 1].recipe.which && ways[i].recipe.at == ways[i - 1].recipe.at))) continue;
    std::vector<SnesSong> songs = enumerate(ways[i].recipe, every, 256);
    const int n = worth(songs);
    if (n > 200) { tell("  %s: every number is something else", named(ways[i].recipe.which).c_str()); known.clear(); continue; }
    tell("  all numbers of %s at %.2f after %d: %d tunes, %d others", named(ways[i].recipe.which).c_str(),
         double(ways[i].recipe.at) / kSecond, ways[i].recipe.after, n, int(songs.size()) - n);
    if (songs.empty() || (!finds.recipes.empty() && n < 2)) continue;
    if (n >= 6 && oneTune(ways[i].recipe, songs, n)) { tell("  %s: one tune, only played otherwise", named(ways[i].recipe.which).c_str()); known.clear(); continue; }
    const bool endless = n >= 6 && measured >= 5 && goOn * 4 >= measured * 3;
    if (doubt) {
      if (n < 6 || goOn * 2 > measured) continue;
      tell("  %s instead: its songs come round", named(ways[i].recipe.which).c_str());
      finds.recipes.clear(), finds.songs.clear(), best = 0;
    }
    finds.recipes.push_back(ways[i].recipe), finds.songs.push_back(std::move(songs));
    best = std::max(best, size_t(n));
    if (n >= 6 && !endless) break;
    if (endless) tell("  %d of %d go on for ever: another place?", goOn, measured);
    doubt = endless, doubted |= endless;
  }

  // Fourth: other sets of songs. Many games bring a set into the sound chip and then ask for its songs by number; what
  // brings the sets is a function that tells the chip very much, and either a number somewhere says which one or there is
  // a function of its own for each.
  // (Not where the way of above brings what it needs by itself, or has plenty.)
  if (best >= 6 && !finds.recipes.empty()) {
    uint32_t told = 0;
    for (const Way& w : ways) if (w.recipe.at == finds.recipes.back().at && w.recipe.which == finds.recipes.back().which) {
      for (const SnesCall& c : calls) if (c.function == w.function && c.time == w.recipe.at) told = c.told;
    }
    if (told >= 300 || best >= 45) return asPlayed(), finds;
  }
  struct Load { SnesRecipe recipe; std::vector<int> banks; bool small = false; };
  auto brings = [&](uint64_t time, uint32_t which, int value, uint64_t& said, size_t& much) {
    m.back(asker.at(fill, time));
    m.argument(which, uint8_t(value));
    m.said = 0, m.ports.clear(), m.listenPorts = true;
    m.wrote = 0;
    const bool back = m.finish(uint64_t(5 * kSecond));
    m.listenPorts = false;
    said = m.said, much = size_t(m.wrote);
    return back;
  };
  std::vector<Load> loads;
  std::vector<const Place*> loaders;
  for (const auto& [f, p] : byFunction) if (p.most >= 300) loaders.push_back(&p);
  std::stable_sort(loaders.begin(), loaders.end(), [](const Place* a, const Place* b) { return a->calls < b->calls; });
  std::set<uint64_t> sets;       // everything that was brought, by what was told
  std::set<std::pair<uint64_t, uint32_t>> seen;
  // How a song of a set is asked for: the best way of above, or just what the game said when something new was heard.
  std::vector<SnesRecipe> askers;
  for (const SnesRecipe& r : finds.recipes) askers.push_back(r);
  for (size_t i = 0; i < ways.size() && askers.size() < 4; ++i) if (std::none_of(askers.begin(), askers.end(), [&](const SnesRecipe& r) { return r.which == ways[i].recipe.which; })) askers.push_back(ways[i].recipe);
  // Functions of their own, close to the one that brought what is there. (What the sound program is told first is tried out.)
  std::set<uint32_t> others;
  uint32_t first = 0;
  int firstSays = 0;
  for (size_t l = 0; l < loaders.size() && l < 8 && !askers.empty(); ++l) {
    const uint64_t when = askers[0].at;
    for (const uint32_t f : m.near(loaders[l]->function, 0x90)) {
      if (!more() || loads.size() > 40 || !others.insert(f).second) continue;
      for (const int way : {first ? int(first) : 0, 1, 2, 3, 4}) {
        const int says = way ? firstSays ? firstSays : 0xFF : 0;
        uint64_t said = 0;
        size_t much = 0;
        const uint32_t which = (SnesMachine::kOther | f) + (uint32_t(way) << 25);
        if (!brings(when, which, says, said, much) || much < 300) continue;
        if (sets.insert(said).second) {
          Load one;
          one.recipe.fill = fill, one.recipe.bankAt = when, one.recipe.bankWhich = which, one.banks = {says};
          loads.push_back(one);
          tell("  %s after %02x to port %d brings other songs (%d)", named(which).c_str(), says, way - 1, int(much));
        }
        first = uint32_t(way);
        break;
      }
    }
  }
  std::vector<int> under;  // calls whose sets are known
  // (All songs may be in the sound chip already, and a few bytes say which of them a number means: F-Zero, by the track that is
  // raced on. Looked for where nothing brings much, among what is called hardly ever.)
  for (const size_t least : {size_t(300), size_t(5)}) {
  if (least < 300) {
    if (!loads.empty()) break;
    loaders.clear();
    for (const auto& [f, p] : byFunction) if (p.most >= 5 && p.most < 300 && p.calls <= 8) loaders.push_back(&p);
    std::stable_sort(loaders.begin(), loaders.end(), [](const Place* a, const Place* b) { return a->most > b->most; });
  }
  for (size_t l = 0; l < loaders.size() && l < 8 && more(); ++l) {
    // Its last two calls that brought something.
    std::vector<const SnesCall*> last;
    for (size_t i = calls.size(); i-- > 0 && last.size() < 2;) if (calls[i].function == loaders[l]->function && calls[i].told >= least) last.push_back(&calls[i]);
    for (const SnesCall* call : last) {
      if (!more()) break;
      bool inside = false;
      for (int c = int(call - calls.data()); c >= 0 && !inside; c = calls[size_t(c)].parent) inside = std::find(under.begin(), under.end(), c) != under.end();
      if (inside) continue;
      uint64_t base = 0;
      size_t much = 0;
      m.back(asker.at(fill, call->time));
      m.said = 0, m.ports.clear(), m.listenPorts = true;
      m.follow(500);
      const bool back = m.finish(uint64_t(6 * kSecond));
      m.listenPorts = false;
      base = m.said;
      if (!back) continue;
      sets.insert(base);
      std::vector<uint32_t> places{0, 1, 2};
      for (const uint32_t a : m.read) if (places.size() < 100) places.push_back(8 + a);
      Load other;
      other.recipe.fill = fill, other.recipe.bankAt = call->time;
      for (const uint32_t a : places) {
        if (!more() || loads.size() > 40) break;
        if (a > 2 && !seen.insert({call->time, a}).second) continue;
        m.back(asker.at(fill, call->time));
        const int own = m.argument(a);
        std::set<uint64_t> some, sizes;
        for (const int v : {own + 1, own - 1, own + 3, own + 2, own - 3, 1, 3, 2, 6, 9}) {
          if (some.empty() && v == 1) break;
          uint64_t said = 0;
          if (v >= 0 && v < 256 && v != own && brings(call->time, a, v, said, much) && said != base && much >= least) some.insert(said), sizes.insert(much);
        }
        // (As much every time is the same set with something wrong in it.)
        if (some.size() < 2 || (least == 300 && sizes.size() < 2)) continue;
        Load one = other;
        one.recipe.bankWhich = a;
        int v = 0;
        for (; v < 256 && more() && one.banks.size() < 48; ++v) {
          uint64_t said = 0;
          if (brings(call->time, a, v, said, much) && much >= least && sets.insert(said).second) one.banks.push_back(v);
        }
        // (Every number something else: that was no number but a piece of the data itself.)
        if (one.banks.empty() || (least == 300 && one.banks.size() >= 40 && v < 64)) continue;
        if (least < 300) {
          // (Far beyond the list a number brings something too, but no song.)
          one.small = true;
          if (std::count_if(one.banks.begin(), one.banks.end(), [](int b) { return b < 48; }) >= 3) one.banks.erase(std::remove_if(one.banks.begin(), one.banks.end(), [](int b) { return b >= 48; }), one.banks.end());
          if (one.banks.size() > 24) one.banks.resize(24);
        }
        tell("  %s at %.2f (%06x) brings %d other sets", named(a).c_str(), double(call->time) / kSecond, loaders[l]->function, int(one.banks.size()));
        loads.push_back(one);
        if (one.banks.size() >= 3) { under.push_back(int(call - calls.data())); break; }
      }
    }
  }
  }
  // One and the same place may say which set and, at another time, which song: then the function that brought the set is
  // the one that asks for the song too.
  std::vector<SnesRecipe> same;
  for (const Load& load : loads) {
    const uint32_t a = load.recipe.bankWhich;
    if (a < 3 || a >= SnesMachine::kSaid || load.banks.size() < 3) continue;
    uint32_t function = 0;
    for (const SnesCall& c : calls) if (c.time == load.recipe.bankAt && c.told >= 300) function = c.function;
    std::vector<std::pair<int, uint64_t>> moments;
    for (const SnesCall& c : calls) if (c.function == function && c.told >= 1 && c.told <= 40) moments.push_back({news(c.time), c.time});
    std::stable_sort(moments.begin(), moments.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
    for (size_t i = 0; i < moments.size() && i < 2; ++i) {
      SnesRecipe r;
      r.fill = fill, r.at = moments[i].second, r.which = a, r.after = 6, r.most = 10000;
      if (std::none_of(same.begin(), same.end(), [&](const SnesRecipe& x) { return x.which == r.which && x.at == r.at; })) same.push_back(r);
    }
  }
  // No function is told a song at all? Then what brings a set brings its song as well (Illusion of Gaia: the number of the next
  // map): each of those numbers is asked for, and a tune kept once.
  // A function that is told both, the set and the song (behind a flag): every number in every set.
  int both = 0;
  for (const auto& songs : finds.songs) both += worth(songs);
  for (const Flagged& f : flagged) {
    if (both >= 4) break;
    for (const Load& load : loads) {
      if (!more() || load.banks.size() < 3 || load.recipe.bankWhich >= SnesMachine::kOther) continue;
      if (std::none_of(calls.begin(), calls.end(), [&](const SnesCall& c) { return c.time == load.recipe.bankAt && c.function == f.function; })) continue;
      SnesFinds other;
      int sum = 0, dull = 0;
      for (const int bank : load.banks) {
        if (!more() || (dull > 10 && !sum)) break;
        SnesRecipe r = f.recipe;
        r.at = load.recipe.bankAt, r.bank = bank, r.bankAt = load.recipe.bankAt, r.bankWhich = load.recipe.bankWhich;
        std::vector<SnesSong> songs = enumerate(r, every, 256);
        const int n = worth(songs);
        tell("  set %d of %s, %s: %d tunes, %d others", bank, named(r.bankWhich).c_str(), named(r.which).c_str(), n, int(songs.size()) - n);
        if (!n) { ++dull; continue; }
        sum += n, other.recipes.push_back(r), other.songs.push_back(std::move(songs));
      }
      if (sum > both) finds.recipes = other.recipes, finds.songs = other.songs, both = sum;
    }
    if (both >= 4) return finds;
  }
  // The same where every set seems to have a song or two only: mostly one tune with the instruments of others (Contra III).
  auto wholes = [&](bool anyway = false) {
    int have = 0, inSets = 0, sets = 0;
    for (size_t i = 0; i < finds.songs.size(); ++i) {
      const int n = worth(finds.songs[i]);
      have += n;
      if (finds.recipes[i].bankAt) inSets += n, ++sets;
    }
    const bool thin = sets >= 4 && inSets <= sets * 2;
    if (have >= 10 && !thin && !anyway) return;
    if (anyway) have = 9;
    std::vector<const Load*> big;
    for (const Load& l : loads) if (l.banks.size() >= 4 && l.recipe.bankWhich < SnesMachine::kSaid) big.push_back(&l);
    std::stable_sort(big.begin(), big.end(), [](const Load* x, const Load* y) { return x->banks.size() > y->banks.size(); });
    if (big.size() > 4) big.resize(4);
    for (const Load* l : big) for (const int after : {60, 200, 450}) {
      SnesRecipe r;
      r.fill = fill, r.at = l->recipe.bankAt, r.which = l->recipe.bankWhich, r.after = after, r.most = 10000;
      std::vector<Heard> tunes;
      int asked = 0;
      for (size_t i = 0; i < l->banks.size() && asked < 12 && more(); i += std::max<size_t>(1, l->banks.size() / 12)) {
        Heard h = asker.ask(r, l->banks[i], 7);
        ++asked;
        if (!h.back || !lasting(h.notes, 7)) continue;
        bool another = true;
        for (const Heard& t : tunes) another = another && lasting(fresh(h, t), 7);
        if (another) tunes.push_back(std::move(h));
      }
      tell("  %s at %.2f, after %d: %d tunes of %d", named(r.which).c_str(), double(r.at) / kSecond, after, int(tunes.size()), asked);
      if (tunes.size() < (l->banks.size() >= 40 ? 3u : 4u) || !more()) continue;
      known.clear();
      std::vector<SnesSong> songs = enumerate(r, every, 256);
      const int n = worth(songs);
      tell("  all numbers of it: %d tunes", n);
      if (n > 200 || (thin ? n * 10 < have * 7 : n <= have)) continue;
      finds.recipes = {r}, finds.songs.clear(), finds.songs.push_back(std::move(songs)), have = n;
      // Few songs, far apart: then the "number" is the low half of where the song lies (Fire Emblem, Thracia 776), and the
      // other half, in the byte behind it, says the rest of them.
      std::vector<int> gaps;
      for (size_t i = 0, last = 0; i < finds.songs[0].size(); ++i) {
        if (!finds.songs[0][i].notes) continue;
        if (last) gaps.push_back(finds.songs[0][i].number - finds.songs[0][last - 1].number);
        last = i + 1;
      }
      std::sort(gaps.begin(), gaps.end());
      if (n >= 4 && n <= 24 && gaps.size() >= 3 && gaps[gaps.size() / 2] >= 9 && r.which >= 8) {
        m.back(asker.at(fill, r.at));
        const int own = m.argument(r.which + 1);
        int pages = 0, more_ = 0;
        for (const int way : {1, -1}) for (int hi = own + way, poor = 0; hi >= 0 && hi < 256 && poor < 2 && pages < 40 && more(); hi += way, ++pages) {
          SnesRecipe other = r;
          other.with = r.which + 1, other.loud = hi;
          std::vector<SnesSong> theirs = enumerate(other, every, 100);
          const int k = worth(theirs);
          if (k < 2) { ++poor; continue; }
          poor = 0, more_ += k;
          finds.recipes.push_back(other), finds.songs.push_back(std::move(theirs));
        }
        tell("  the number is half of an address: %d more tunes with the other half", more_);
        if (more_ >= 4) return;
        finds.recipes.resize(1), finds.songs.resize(1);
      }
      if (n >= 10) return;
    }
  };
  // (Doubtful songs from above, and a place that brings very many sets: a set for every song.)
  if (doubted && std::any_of(loads.begin(), loads.end(), [](const Load& l) { return l.banks.size() >= 16 && l.recipe.bankWhich < SnesMachine::kSaid; })) {
    const std::vector<SnesRecipe> before = finds.recipes;
    wholes(true);
    if (finds.recipes.size() == 1 && (before.empty() || finds.recipes[0].at != before[0].at || finds.recipes[0].which != before[0].which)) return asPlayed(), finds;
  }
  if (same.size() > 3) same.resize(3);
  askers.insert(askers.begin(), same.begin(), same.end());
  if (loads.empty() || askers.empty()) return wholes(), asPlayed(), finds;
  std::vector<int> few;
  for (const auto& songs : finds.songs) for (const SnesSong& s : songs) if (s.notes && std::find(few.begin(), few.end(), s.number) == few.end()) few.push_back(s.number);
  for (int v = 1; v <= 64; ++v) if (std::find(few.begin(), few.end(), v) == few.end()) few.push_back(v);
  if (few.size() > 90) few.resize(90);
  std::vector<int> wins(askers.size());
  int dull = 0, sum = 0, done = 0;
  std::set<int> useful;
  for (const Load& load : loads) {
    for (const int bank : load.banks) {
      if (!more() || finds.recipes.size() >= 60 || (dull > 12 && !sum)) break;
      size_t most = 0;
      for (size_t i = 0; i < askers.size(); ++i) {
        if (sum >= 6 && done >= 3 && wins[i] * 4 < *std::max_element(wins.begin(), wins.end())) continue;
        SnesRecipe r = askers[i];
        r.bank = bank, r.bankAt = load.recipe.bankAt, r.bankWhich = load.recipe.bankWhich;
        std::vector<SnesSong> songs = enumerate(r, few, 24);
        // (The effects are the same ones in every small set.)
        if (load.small) songs.erase(std::remove_if(songs.begin(), songs.end(), [](const SnesSong& s) { return !s.notes; }), songs.end());
        const int n = worth(songs);
        if (n >= 4) {
          std::vector<const std::vector<SnesNote>*> all;
          for (const auto& [v, one] : rhythm) all.push_back(&one);
          if (noSongs(all, 6)) { known.clear(); continue; }
        }
        if (n || !songs.empty()) tell("  set %d of %s, %s: %d tunes, %d others", bank, named(r.bankWhich).c_str(), named(r.which).c_str(), n, int(songs.size()) - n);
        if (!n) continue;
        finds.recipes.push_back(r), finds.songs.push_back(std::move(songs));
        wins[i] += n, most = std::max(most, size_t(n));
        for (const SnesSong& s : finds.songs.back()) useful.insert(s.number);
      }
      // (Three sets show which numbers are songs at all.)
      if (most && ++done == 3) few.erase(std::remove_if(few.begin(), few.end(), [&](int v) { return v > 16 && !useful.count(v); }), few.end());
      sum += int(most), dull += most ? 0 : 1;
    }
  }
  return wholes(), asPlayed(), finds;
}

bool SnesSong::same(const SnesSong& other) const {
  if (loop < 0 || other.loop < 0 || std::fabs((seconds - loop) - (other.seconds - other.loop)) > 0.03) return false;
  std::vector<uint32_t> both;
  std::set_intersection(tones.begin(), tones.end(), other.tones.begin(), other.tones.end(), std::back_inserter(both));
  return both.size() * 10 >= std::max(tones.size(), other.tones.size()) * 9;
}

void snesMeasure(SnesMachine& m, const SnesRecipe& recipe, SnesSong& song, const std::function<bool()>& more) {
  Asker asker(m, more);
  asker.exact = true;
  song.seconds = 0, song.loop = -1;
  if (!asker.hand(recipe, song)) return;
  const uint64_t from = asker.from;
  std::vector<std::pair<double, uint32_t>> notes;
  for (const double upto : {40.0, 75.0, 140.0, 260.0, 420.0}) {
    m.runSound(from + uint64_t(upto * kSecond));
    notes.clear();
    std::set<uint32_t> kinds;
    for (const SnesNote& n : m.notes) notes.push_back({n.time > from ? double(n.time - from) / kSecond : 0, tone(n)}), kinds.insert(tone(n));
    std::sort(notes.begin(), notes.end());
    if (notes.size() < 7 || kinds.size() < 3) song.notes = false;
    if (notes.empty()) return;
    const double last = notes.back().first;
    if (upto - last > 8) {  // it has ended
      song.seconds = std::min(upto, last + 2.5);
      return;
    }
    double start = 0, length = 0;
    if (chipRound(notes, start, length)) {
      song.loop = std::max(0.0, std::floor(start * 1000 - 3) / 1000), song.seconds = song.loop + std::round(length * 1000) / 1000;
      for (const auto& [time, t] : notes) if (time >= start - 0.005 && time < start + length - 0.005) song.tones.push_back(t);
      std::sort(song.tones.begin(), song.tones.end());
      return;
    }
    if (!more()) break;
  }
  song.seconds = 180;
}

int snesWaits(SnesMachine& m, const SnesRecipe& recipe, const SnesSong& song, double& cut) {
  const std::function<bool()> always = [] { return true; };
  Asker asker(m, always);
  asker.exact = true;
  if (!asker.hand(recipe, song)) return -1;
  cut = asker.cut;
  return asker.waited;
}

// A game says its noises to the sound chip beside the music, and some go on until it says something else: the cars' engines in
// F-Zero, a river, the wind. A song kept in such a moment would have them under it for ever. Which of the lines can be silent
// without the music noticing: it plays the same notes then, or some more (a noise had taken a voice from it).
static uint8_t noiseLines(SnesMachine& m) {
  // (Only where it was heard to be better. Elsewhere a line can be what keeps the music going: Andre Agassi Tennis.)
  if (m.title().rfind("F-ZERO", 0) != 0 || std::getenv("SNESNOISE")) return 0;
  std::vector<uint8_t> state;
  m.keep(state);
  const std::vector<SnesNote> before = m.notes;
  const uint32_t begun = m.begun;
  const uint64_t from = m.clock();
  const auto heard = [&](uint8_t lines) {
    m.back(state), m.notes.clear();
    m.hush(lines);
    m.runSound(from + 10 * kSecond);
    std::map<uint32_t, std::vector<std::pair<uint64_t, int>>> out;
    for (const SnesNote& n : m.notes) out[tone(n)].push_back({n.time, n.loud});
    return out;
  };
  const auto whole = heard(0);
  size_t all = 0;
  for (const auto& [t, times] : whole) all += times.size();
  const auto fine = [&](uint8_t lines) {
    const auto now = heard(lines);
    size_t count = 0, both = 0, loud = 0, was = 0;  // (a line can hold the loudness too)
    for (const auto& [t, times] : now) {
      count += times.size();
      const auto old = whole.find(t);
      if (old == whole.end()) continue;
      for (const auto& [time, by] : times)
        for (const auto& [o, much] : old->second)
          if ((o > time ? o - time : time - o) < kSecond / 50) { ++both, loud += by, was += much; break; }
    }
    if (std::getenv("SNESSAY")) fprintf(stderr, "lines %d: all %zu count %zu both %zu loud %zu was %zu\n", lines, all, count, both, loud, was);
    return both >= 4 && both * 5 >= count * 4 && both * 2 >= all && loud * 20 >= was * 19;
  };
  uint8_t lines = 0;
  if (all >= 4) {
    if (fine(14)) lines = 14;
    else {
      for (const uint8_t one : {2, 4, 8}) if (fine(one)) lines |= one;
      if (lines & (lines - 1) && !fine(lines)) lines = 0;
    }
  }
  m.back(state), m.notes = before, m.begun = begun;
  return lines;
}

std::vector<uint8_t> snesSong(SnesMachine& m, const SnesRecipe& recipe, const SnesSong& song, double seconds, double fade, const std::string& name, const std::string& game) {
  const std::function<bool()> always = [] { return true; };
  Asker asker(m, always);
  asker.exact = !std::getenv("SNESLATE");
  if (!asker.hand(recipe, song)) return {};
  m.hush(noiseLines(m));
  return m.spc(seconds, fade, name, game);
}


} // namespace gamemusic
