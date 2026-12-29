// Finding the songs of a Game Boy Advance game that mixes them itself (see gba_songs.h).
#include "gba_songs.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

namespace gamemusic {

namespace {

constexpr double kSecond = GbaMachine::kClocks;
constexpr int kSlice = 1024;                                     // samples: 31 thousandths of a second
constexpr double kSlices = double(GbaMachine::kRate) / kSlice;   // in a second
constexpr int kBands = 14;

// How it sounds: the loudness of fourteen parts of what can be heard, for every slice, in decibels.
struct Sound {
  std::vector<std::array<float, kBands>> bands;
  std::vector<float> loud;

  void add(const std::vector<int16_t>& out, size_t from = 0) {
    static const std::vector<double> window = [] { std::vector<double> w(kSlice); for (int i = 0; i < kSlice; ++i) w[size_t(i)] = 0.5 - 0.5 * std::cos(2 * 3.14159265358979 * i / kSlice); return w; }();
    for (size_t at = from + bands.size() * 0; at + kSlice * 2 <= out.size(); at += kSlice * 2) {
      std::array<std::complex<double>, kSlice> x;
      double sum = 0, mean = 0;
      for (int i = 0; i < kSlice; ++i) mean += out[at + size_t(i) * 2] + out[at + size_t(i) * 2 + 1];
      mean /= kSlice;
      for (int i = 0; i < kSlice; ++i) {
        const double v = out[at + size_t(i) * 2] + out[at + size_t(i) * 2 + 1] - mean;
        sum += v * v, x[size_t(i)] = v * window[size_t(i)];
      }
      loud.push_back(float(10 * std::log10(sum / kSlice + 1)));
      transform(x);
      std::array<float, kBands> b{};
      // (From 60 Hz up, every part 1.45 times as wide as the one below.)
      double low = 2;
      for (int k = 0; k < kBands; ++k) {
        const double high = std::max(low + 1, low * 1.45);
        double e = 0;
        for (int i = int(low); i < int(high) && i < kSlice / 2; ++i) e += std::norm(x[size_t(i)]);
        b[size_t(k)] = float(10 * std::log10(e / kSlice + 100));
        low = high;
      }
      bands.push_back(b);
    }
  }
  static void transform(std::array<std::complex<double>, kSlice>& x) {
    for (size_t i = 1, j = 0; i < x.size(); ++i) {
      size_t bit = x.size() >> 1;
      for (; j & bit; bit >>= 1) j ^= bit;
      j ^= bit;
      if (i < j) std::swap(x[i], x[j]);
    }
    for (size_t n = 2; n <= x.size(); n <<= 1) {
      const std::complex<double> turn = std::polar(1.0, -2 * 3.14159265358979 / double(n));
      for (size_t i = 0; i < x.size(); i += n) {
        std::complex<double> w = 1;
        for (size_t k = 0; k < n / 2; ++k) {
          const std::complex<double> a = x[i + k], b = x[i + k + n / 2] * w;
          x[i + k] = a + b, x[i + k + n / 2] = a - b, w *= turn;
        }
      }
    }
  }
  bool silent(size_t i) const { return i >= loud.size() || loud[i] < 33; }  // (about 40 of 32,767)
  double apart(size_t i, const Sound& o, size_t k) const {
    double d = 0;
    for (int b = 0; b < kBands; ++b) d += std::fabs(bands[i][size_t(b)] - o.bands[k][size_t(b)]);
    return d / kBands;
  }
};

// How different two sounds are, from one moment to another: 0 the same, 3 and more: something else.
double difference(const Sound& a, const Sound& b, size_t from, size_t to) {
  to = std::min({to, a.bands.size(), b.bands.size()});
  if (to <= from) return 0;
  double sum = 0;
  size_t n = 0;
  for (size_t i = from; i < to; ++i) if (!a.silent(i) || !b.silent(i)) sum += a.apart(i, b, i), ++n;
  return n < 3 ? 0 : sum / double(n);
}
// Music: it is still there at the end, and it changes.
bool lasting(const Sound& s) {
  const size_t n = s.bands.size();
  if (n < 40) return false;
  size_t heard = 0, late = 0, steps = 0;
  for (size_t i = n / 5; i < n; ++i) heard += !s.silent(i);
  for (size_t i = n - n / 5; i < n; ++i) late += !s.silent(i);
  for (size_t i = n / 8 + 2; i < n; ++i) steps += !s.silent(i) && s.apart(i, s, i - 2) > 4;
  return heard * 10 > (n - n / 5) * 6 && late * 10 > n / 5 * 3 && steps >= n / 14;
}

std::string named(const GbaCall& c, uint32_t which, uint32_t value) {
  char t[60];
  std::snprintf(t, sizeof t, which < 16 ? "%08x r%x=%x" : "%08x memory %x=%x", c.function, which, value);
  return t;
}

class Asker {
public:
  explicit Asker(GbaMachine& machine) : m(machine) {}
  GbaMachine& m;

  const std::vector<uint8_t>& at(uint64_t time) {
    auto& s = states_[time];
    if (!s.empty()) return s;
    const auto next = states_.find(time);
    const std::vector<uint8_t>* from = nullptr;
    for (auto i = states_.begin(); i != next; ++i) if (!i->second.empty()) from = &i->second;
    if (from) m.back(*from);
    else m.power();
    m.run(time), m.keep(s);
    if (states_.size() > 60) { auto copy = s; for (auto i = states_.begin(); i != states_.end();) i = i->first != time && i->second.size() && i != states_.begin() ? states_.erase(i) : std::next(i); }
    return s;
  }
  void set(uint32_t which, uint32_t value) {
    if (which < 16) { m.given(int(which), value); return; }
    for (int i = 0; i < (value < 0x100 ? 1 : 4); ++i) m.memory(which + uint32_t(i), int(value >> (8 * i) & 255));
  }
  uint32_t get(uint32_t which) {
    if (which < 16) return m.given(int(which));
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= uint32_t(m.memory(which + uint32_t(i))) << (8 * i);
    return v >> 25 == 4 ? v : v & 255;
  }
  void know(uint64_t time, const std::vector<uint8_t>& state) { states_[time] = state; }
  double spent = 0;  // seconds the game has run for the questions
  bool begin(const GbaRecipe& r, const uint32_t* number) {
    m.back(at(r.at));
    if (number) set(r.which, *number);
    if (!m.finish(uint64_t(3 * kSecond))) return false;
    if (r.after) m.run(m.clock() + uint64_t(r.after) * GbaMachine::kFrame);
    if (r.tick != 1 && !m.stand(r.tick, r.given, uint64_t(0.2 * kSecond))) return false;
    return !m.lost();
  }
  // What is heard after it was asked for; nothing when it did not come back.
  bool ask(const GbaRecipe& r, const uint32_t* number, double seconds, Sound& sound) {
    m.listen = false, m.out.clear();
    spent += seconds + 0.5;
    if (!begin(r, number)) return false;
    hear(seconds, sound);
    return !m.lost();
  }
  void hear(double seconds, Sound& sound) {
    m.out.clear(), m.listen = true;
    const uint64_t from = m.clock();
    m.run(from + uint64_t(seconds * kSecond));
    m.listen = false;
    sound.add(m.out);
    m.out.clear();
  }

private:
  std::map<uint64_t, std::vector<uint8_t>> states_;
};

// Every number of a way (or every one of these values): each that is something else than those before it.
std::vector<GbaSong> everyNumber(Asker& asker, const GbaRecipe& recipe, std::vector<uint32_t> values, const std::function<bool()>& more) {
  std::vector<GbaSong> songs;
  std::vector<Sound> heard;
  const bool given = !values.empty();
  if (!given) for (uint32_t v = 0; v < 0x400; ++v) values.push_back(v);
  size_t lastGood = 0;
  for (size_t k = 0; k < values.size() && (given || k <= lastGood + 100) && more(); ++k) {
    const uint32_t v = values[k];
    Sound s;
    if (!asker.ask(recipe, &v, 5, s)) continue;
    size_t on = 0;
    for (size_t i = 0; i < s.loud.size(); ++i) on += !s.silent(i);
    if (on < 4) continue;
    if (!std::all_of(heard.begin(), heard.end(), [&](const Sound& h) { return difference(s, h, 4, 999) >= 2; })) continue;
    GbaSong song;
    song.number = v, song.notes = lasting(s);
    songs.push_back(song), heard.push_back(std::move(s));
    lastGood = k;
    if (songs.size() > 150 && songs.size() * 10 > (k + 1) * 9) break;
  }
  return songs;
}

void measure(Asker& asker, const GbaRecipe& recipe, GbaSong& song, const std::function<bool()>& more);

// One recording played at rising pitches, no songs: every number is as much shorter than the last as a semitone is higher.
// (songs: by their number, measured. Tak 2 had 61 of these, and no music.)
bool pitched(const std::vector<GbaSong>& songs, int least) {
  int fits = 0, others = 0;
  for (size_t i = 1; i < songs.size(); ++i) {
    const GbaSong &a = songs[i - 1], &b = songs[i];
    const int up = int(b.number) - int(a.number);
    if (up < 1 || up > 6 || a.loop >= 0 || b.loop >= 0 || a.seconds < 0.8 || b.seconds < 0.8 || a.seconds >= 179) { ++others; continue; }
    // (A slice is 31 thousandths, and 0.3 seconds were put behind each.)
    const double want = (a.seconds - 0.3) * std::pow(2.0, -up / 12.0), is = b.seconds - 0.3;
    if (std::fabs(want - is) < 0.05 + want * 0.012) ++fits;
    else ++others;
  }
  return fits >= least && fits > others;
}
// One song begun a line later with every number: all end together, each a little shorter than the last (Muppet Pinball Mayhem).
bool laterEach(const std::vector<GbaSong>& songs) {
  int fits = 0;
  for (size_t i = 1; i < songs.size(); ++i) {
    const double less = songs[i - 1].seconds - songs[i].seconds;
    if (songs[i].seconds > 12 && less > -0.07 && less < std::min(1.0, songs[i].seconds * 0.02)) ++fits;
  }
  return fits >= 4 && fits + 1 >= int(songs.size()) && songs.front().seconds - songs.back().seconds > 0.15;
}

} // namespace

bool GbaSong::same(const GbaSong& other) const {
  if (loop < 0 || other.loop < 0 || tones.empty() || tones.size() != other.tones.size()) return false;
  if (std::fabs((seconds - loop) - (other.seconds - other.loop)) > 0.07) return false;
  double apart = 0;
  for (size_t i = 0; i < tones.size(); ++i) apart += std::fabs(tones[i] - other.tones[i]) / double(tones.size());
  return apart < 0.8;
}

bool gbaBegin(GbaMachine& m, const GbaRecipe& recipe, uint32_t number, std::vector<uint8_t>* there) {
  Asker asker(m);
  if (there && !there->empty()) asker.know(recipe.at, *there);
  const bool began = asker.begin(recipe, &number);
  if (there && there->empty() && began) *there = asker.at(recipe.at);
  return began;
}

GbaFinds gbaSearch(GbaMachine& m, const std::function<bool()>& more, const std::function<void(const std::string&)>& say) {
  GbaFinds finds;
  Asker asker(m);
  auto tell = [&](const char* format, auto... values) {
    if (!say) return;
    char line[300];
    std::snprintf(line, sizeof line, format, values...);
    say(line);
  };

  // First: the game runs by itself.
  std::vector<GbaCall> calls;
  Sound all;
  m.power();
  m.calls.clear(), m.watching = true, m.listen = true, m.out.clear();
  size_t music = 0, held = 0;  // (held: without a pause, as music is)
  for (int t = 1; t <= 160 && !m.lost() && more(); ++t) {
    m.run(uint64_t(t * kSecond));
    const size_t was = all.loud.size();
    all.add(m.out, was * kSlice * 2);
    size_t on = 0;
    for (size_t i = was; i < all.loud.size(); ++i) music += !all.silent(i), on += !all.silent(i);
    if (on * 10 >= (all.loud.size() - was) * 8) ++held;
    if (t >= 45 && held >= 12 && music > size_t(12 * kSlices)) break;
    if (t >= 75 && held >= 6) break;
  }
  m.watching = false, m.listen = false, m.out.clear();
  calls.swap(m.calls);
  if (music < size_t(2 * kSlices)) {
    tell("silent: %d calls, %s", int(calls.size()), m.lost() ? m.where().c_str() : "");
    return finds;
  }
  // Where music begins: after silence, or where everything changes at once.
  struct Start { double time, worth; };
  std::vector<Start> starts;
  {
    const size_t n = all.bands.size();
    auto mean = [&](size_t from, size_t to) { std::array<double, kBands> b{}; for (size_t i = from; i < to; ++i) for (int k = 0; k < kBands; ++k) b[size_t(k)] += all.bands[i][size_t(k)] / double(to - from); return b; };
    for (size_t i = 1; i + 40 < n; ++i) {
      if (all.silent(i) || !(i < 6 || (all.silent(i - 1) && all.silent(i - std::min<size_t>(i, 3)) && all.silent(i - std::min<size_t>(i, 5))))) continue;
      size_t on = 0;
      for (size_t k = i; k < i + 40; ++k) on += !all.silent(k);
      if (on > 24) starts.push_back({double(i) / kSlices, 100}), i += 40;
    }
    std::vector<std::pair<double, size_t>> changes;
    for (size_t i = 32; i + 32 < n; i += 4) {
      const auto a = mean(i - 32, i), b = mean(i, i + 32);
      double d = 0;
      for (int k = 0; k < kBands; ++k) d += std::fabs(a[size_t(k)] - b[size_t(k)]) / kBands;
      if (d > 6) changes.push_back({d, i});
    }
    std::sort(changes.rbegin(), changes.rend());
    for (const auto& [d, i] : changes) {
      const double t = double(i) / kSlices;
      if (starts.size() < 12 && std::none_of(starts.begin(), starts.end(), [&](const Start& s) { return std::fabs(s.time - t) < 1.2; })) starts.push_back({t, d});
    }
  }
  tell("%d calls, %.0f s of sound, %d starts", int(calls.size()), double(music) / kSlices, int(starts.size()));
  for (const Start& s : starts) tell("  begins at %.2f (%.0f)", s.time, s.worth);
  if (starts.empty()) return finds;

  // Second: what keeps the music going. Right after a start, who fills the memory the sound is taken from?
  struct Keeper { uint32_t tick = 0; uint32_t given[4] = {}; double fit = 99; };
  Keeper keeper;
  std::vector<uint32_t> refused;
  uint64_t kept = 0;  // where that was tried
  for (size_t k = 0; k < starts.size() && k < 6 && keeper.fit > 2.2 && more(); ++k) {
    const uint64_t from = uint64_t((starts[k].time + 1.2) * kSecond);
    m.back(asker.at(from));
    Sound real;
    asker.hear(3, real);
    size_t on = 0;
    for (size_t i = 0; i < real.loud.size(); ++i) on += !real.silent(i);
    if (on * 10 < real.loud.size() * 7) continue;
    m.back(asker.at(from));
    m.calls.clear(), m.watching = m.watchSound = true, m.filled.clear();
    m.run(from + uint64_t(1.0 * kSecond));
    m.watching = m.watchSound = false;
    std::vector<GbaCall> window;
    window.swap(m.calls);
    std::map<uint32_t, std::pair<uint64_t, int>> under;  // function: how much it fills, how often it is called
    std::map<uint32_t, int> lastCall;
    uint64_t sum = 0, served = 0;
    for (const auto& [call, n] : m.filled) {
      sum += n;
      if (call >= 0 && window[size_t(call)].interrupt) served += n;
      std::set<uint32_t> once;
      for (int c = call; c >= 0; c = window[size_t(c)].parent) if (!window[size_t(c)].interrupt && once.insert(window[size_t(c)].function).second) under[window[size_t(c)].function].first += n;
    }
    std::vector<int> depth(window.size());
    for (size_t i = 0; i < window.size(); ++i) {
      depth[i] = window[i].parent >= 0 ? depth[size_t(window[i].parent)] + 1 : 0;
      if (under.count(window[i].function)) ++under[window[i].function].second, lastCall[window[i].function] = int(i);
    }
    // (The innermost one that fills nearly all of it, then the ones around it.)
    struct Maybe { uint32_t function; int depth; uint64_t fills; int calls; };
    std::vector<Maybe> maybe;
    for (const auto& [f, u] : under) if (u.first * 10 >= sum * 7 && u.second >= 8 && u.second <= 400) maybe.push_back({f, depth[size_t(lastCall[f])], u.first, u.second});
    std::sort(maybe.begin(), maybe.end(), [](const Maybe& a, const Maybe& b) { return a.depth > b.depth; });
    auto fits = [&](uint32_t tick, const uint32_t* given) {
      m.back(asker.at(from));
      Sound own;
      if (!m.stand(tick, given, uint64_t(0.3 * kSecond))) return 99.0;
      asker.hear(3, own);
      if (m.lost()) return 99.0;
      // (It may lag a little behind or run a little ahead.)
      double best = 99;
      for (int lag = -3; lag <= 3; ++lag) {
        double d = 0;
        size_t n = 0;
        for (size_t i = 8; i + 8 < real.bands.size() && i + 8 < own.bands.size(); ++i) if (!real.silent(i) || !own.silent(size_t(int(i) + lag))) d += real.apart(i, own, size_t(int(i) + lag)), ++n;
        if (n) best = std::min(best, d / double(n));
      }
      return best;
    };
    auto better = [&](uint32_t tick, const uint32_t* given, int count) {
      const double fit = fits(tick, given);
      tell("  %08x (%d a second) keeps it going: %.1f apart", tick, count, fit);
      if (fit < keeper.fit) { kept = from, keeper.fit = fit, keeper.tick = tick; if (given) std::memcpy(keeper.given, given, 16); }
    };
    better(0, nullptr, 0);
    int tries = 0;
    for (const Maybe& f : maybe) {
      if (keeper.fit < 1.6 || ++tries > 8 || !more()) break;
      better(f.function, window[size_t(lastCall[f.function])].r, f.calls);
    }
    (void)served;
  }
  if (keeper.fit > 4.5) keeper = Keeper(), keeper.tick = 1;
  // Does it stay? Some games turn the sound off when their program has not been heard of for a few seconds.
  if (keeper.tick != 1) {
    auto stays = [&](uint32_t tick, const uint32_t* given) {
      m.back(asker.at(kept));
      Sound own;
      if (!m.stand(tick, given, uint64_t(0.3 * kSecond))) return 0.0;
      asker.hear(9, own);
      size_t last = own.loud.size();
      while (last > 0 && own.silent(last - 1)) --last;
      return m.lost() ? 0.0 : double(last) / kSlices;
    };
    const double ends = stays(keeper.tick, keeper.given);
    if (ends < 8 && keeper.tick == 0) {
      m.back(asker.at(kept));
      Sound real;
      asker.hear(ends + 1, real);
      bool goesOn = false;
      for (size_t i = size_t((ends + 0.2) * kSlices); i < real.loud.size(); ++i) goesOn = goesOn || !real.silent(i);
      if (goesOn) {
        m.back(asker.at(kept));
        std::vector<uint8_t> one, two;
        if (m.stand(0, nullptr, uint64_t(0.3 * kSecond))) {
          m.run(m.clock() + 5 * uint64_t(GbaMachine::kFrame)), m.keep(one);
          m.run(m.clock() + 20 * uint64_t(GbaMachine::kFrame)), m.keep(two);
          std::vector<std::pair<uint32_t, uint32_t>> numbers;
          for (const int by : {20, -20}) {
            m.back(two);
            for (const uint32_t a : m.counted(one, by)) {
              m.back(one);
              numbers.push_back({a, uint32_t(m.memory(a)) | uint32_t(m.memory(a + 1)) << 8});
              m.back(two);
            }
          }
          tell("  stops after %.1f s: %d numbers count along", ends, int(numbers.size()));
          if (numbers.size() > 60) numbers.resize(60);
          for (const auto& [a, v] : numbers) {
            const uint32_t given[4] = {a, v, 0, 0};
            if (!more() || stays(2, given) < 8) continue;
            keeper.tick = 2, std::memcpy(keeper.given, given, sizeof given);
            tell("  %08x kept at %x keeps it going", a, v);
            break;
          }
        }
      }
    }
  }
  tell("kept going by %08x (%.1f)", keeper.tick, keeper.fit);

  // Third: which function is told the song.
  struct Way { GbaRecipe recipe; int tunes = 0; uint32_t function = 0; std::vector<uint32_t> values; };
  std::vector<Way> ways;
  std::map<uint32_t, int> often;
  for (const GbaCall& c : calls) ++often[c.function];
  struct Try { size_t call; double score; };
  std::vector<Try> tries;
  {
    std::map<uint32_t, int> taken;
    std::vector<Try> near;
    for (size_t i = 0; i < calls.size(); ++i) {
      if (often[calls[i].function] > 40) continue;
      const double t = double(calls[i].time) / kSecond;
      double best = 1e9;
      for (const Start& s : starts) if (t < s.time + 0.12) best = std::min(best, (s.time + 0.12 - t) * (s.worth >= 100 ? 1 : 1.6));
      if (best < 4) near.push_back({i, best + 0.02 * often[calls[i].function]});
    }
    std::stable_sort(near.begin(), near.end(), [](const Try& a, const Try& b) { return a.score < b.score; });
    for (const Try& t : near) if (++taken[calls[t.call].function] <= 2) tries.push_back(t);
  }
  const double listen = 4;
  // What else a function could be given: what the program gives it elsewhere, what stands next to it in a list, and for a
  // number the ones around it.
  // (Or what looks just like it: every song begins with a head of the same build.)
  std::map<uint32_t, std::vector<uint32_t>> known;
  auto beside = [&](uint32_t place) -> const std::vector<uint32_t>& {
    const auto it = known.find(place);
    if (it != known.end()) return it->second;
    std::vector<uint32_t> values = m.listed(place);
    for (const uint32_t v : m.shaped(place)) if (std::find(values.begin(), values.end(), v) == values.end()) values.push_back(v);
    return known.emplace(place, std::move(values)).first->second;
  };
  std::map<std::pair<uint32_t, int>, std::vector<uint32_t>> elsewhere;
  auto others = [&](const GbaCall& c, int which) -> const std::vector<uint32_t>& {
    const auto key = std::make_pair(c.function, which);
    auto it = elsewhere.find(key);
    if (it != elsewhere.end()) return it->second;
    std::vector<uint32_t> values, good;
    values = m.handed(c.function, which);
    const bool place = c.r[which] >> 25 == 4;
    if (place) for (const uint32_t v : beside(c.r[which])) if (std::find(values.begin(), values.end(), v) == values.end()) values.push_back(v);
    for (const uint32_t v : values) if ((v >> 25 == 4) == place && (place || v < 0x1000)) good.push_back(v);
    return elsewhere.emplace(key, std::move(good)).first->second;
  };
  // Is the next number only a later place of the same song?
  auto shifted = [&](const GbaRecipe& r, uint32_t v) {
    Sound one, two;
    const uint32_t next = v + 1;
    if (!asker.ask(r, &v, 24, one) || !asker.ask(r, &next, 4, two)) return false;
    const size_t n = size_t(3 * kSlices);
    if (two.bands.size() < n + 4) return false;
    for (size_t lag = size_t(0.8 * kSlices); lag + n + 4 < one.bands.size(); ++lag) {
      double d = 0;
      for (size_t i = 4; i < n && d < 1.6 * double(n); ++i) d += one.apart(i + lag, two, i);
      if (d < 1.6 * double(n - 4)) return true;
    }
    return false;
  };
  std::vector<uint32_t> gave;  // the numbers that gave a tune, from the last probe
  auto probe = [&](const GbaCall& c, uint32_t which, uint32_t own, const std::vector<uint32_t>& more_, int after, int& tunes) {
    gave.clear();
    GbaRecipe r;
    r.at = c.time, r.which = which, r.after = after, r.tick = keeper.tick;
    std::memcpy(r.given, keeper.given, sizeof r.given);
    Sound usual;
    const bool plays = asker.ask(r, nullptr, listen, usual);
    if (!plays) return r;
    std::vector<uint32_t> values;
    auto add = [&](uint32_t v) { if (v != own && std::find(values.begin(), values.end(), v) == values.end()) values.push_back(v); };
    for (size_t i = 0; i < more_.size() && i < (own < 0x400 ? 4u : 14u); ++i) add(more_[i]);
    if (own < 0x400) for (const uint32_t v : {own + 1, own - 1, own + 2, own - 2, 1u, 2u, 3u, 5u, 8u, own + 3, 4u, 11u, 14u}) if (v < 0x400) add(v);
    std::vector<Sound> heard;
    int asked = 0;
    tunes = 0;
    for (const uint32_t v : values) {
      if (!more() || (++asked > 5 && !tunes) || tunes >= 8) break;
      Sound s;
      if (!asker.ask(r, &v, listen, s) || !lasting(s) || difference(s, usual, 6, 999) < 3) continue;
      if (std::all_of(heard.begin(), heard.end(), [&](const Sound& h) { return difference(s, h, 6, 999) >= 3; })) heard.push_back(std::move(s)), gave.push_back(v), ++tunes;
    }
    return r;
  };
  int best = 0;
  // Asks one function about one place; true when that plays songs.
  auto look = [&](const GbaCall& c, uint32_t which, uint32_t own, const std::vector<uint32_t>& values) {
      for (const int after : {0, 30}) {
        int tunes = 0;
        const GbaRecipe r = probe(c, which, own, values, after, tunes);
        if (!tunes) continue;
        // (Where every number is something else, it is a place in the songs and no number of one.)
        if (tunes >= 5 && own < 0x200) {
          std::vector<Sound> far;
          for (const uint32_t v : {own + 211, own + 333, own + 457, 901u}) {
            if (which >= 16 && v > 255) continue;
            Sound s;
            if (asker.ask(r, &v, listen, s) && lasting(s) && std::all_of(far.begin(), far.end(), [&](const Sound& h) { return difference(s, h, 6, 999) >= 3; })) far.push_back(std::move(s));
          }
          if (far.size() >= 3) { tell("  %s at %.2f: every number is something else", named(c, which, own).c_str(), double(c.time) / kSecond); break; }
        }
        if (tunes >= 3 && own < 0x200 && shifted(r, own + 1) && shifted(r, own + 2)) {
          tell("  %s at %.2f is a place in the song", named(c, which, own).c_str(), double(c.time) / kSecond);
          break;
        }
        // (Not a song's number but its loudness, its voices or a place in it: every time it goes round as fast.)
        if (tunes >= 3) {
          std::vector<GbaSong> round;
          const double spent = asker.spent;
          for (const uint32_t v : gave) {
            if (round.size() >= 5 || !more()) break;
            GbaSong g;
            g.number = v;
            measure(asker, r, g, more);
            if (g.loop >= 0) round.push_back(std::move(g));
          }
          asker.spent = spent;
          size_t most = 0;
          for (const GbaSong& a : round) most = std::max(most, size_t(std::count_if(round.begin(), round.end(), [&](const GbaSong& b) { return std::fabs((a.seconds - a.loop) - (b.seconds - b.loop)) < 0.07; })));
          if (most >= 3 && most * 2 > round.size()) {
            tell("  %s at %.2f: one tune, only played otherwise", named(c, which, own).c_str(), double(c.time) / kSecond);
            break;
          }
        }
        if (own < 0x200) {
          const double spent = asker.spent;
          bool one = false;
          std::set<uint32_t> from = {own < 0x60 ? std::max(own, 2u) - 2 : 36u, std::min(gave[0], 0x60u)};
          for (const uint32_t begin : from) {
            std::vector<GbaSong> steps;
            for (uint32_t v = begin; v < begin + 8 && more() && !one; ++v) {
              GbaSong g;
              g.number = v;
              measure(asker, r, g, more);
              if (g.loop < 0 && g.seconds > 0.8 && g.seconds < 150) steps.push_back(std::move(g));
              else if (steps.size() < 2 && v > begin + 3) break;
            }
            one = one || pitched(steps, 4) || laterEach(steps);
          }
          asker.spent = spent;
          if (one) {
            tell("  %s at %.2f: one recording at other pitches, or one song begun later", named(c, which, own).c_str(), double(c.time) / kSecond);
            break;
          }
        }
        tell("  %s at %.2f (%d calls) after %d: %d tunes", named(c, which, own).c_str(), double(c.time) / kSecond, often[c.function], after, tunes);
        ways.push_back({r, tunes, c.function, own >= 0x200 ? values : std::vector<uint32_t>()}), best = std::max(best, tunes);
        return true;
      }
      return false;
  };
  // (Enough when a function plays many; a few more are looked at when one plays some.)
  constexpr double kLook = 2400;  // seconds the game runs for it
  // Where the music player is a known one, its songs are known by their heads: who is given one of them, or has one put
  // into memory for it?
  const std::vector<uint32_t> heads = m.heads();
  if (heads.size() >= 2) {
    const int enough = std::min(5, int(heads.size()) - 1);
    tell("  %d songs of a known player", int(heads.size()));
    // (Where the game went on to other music too soon to tell what keeps it going: most often nothing is needed.)
    const Keeper usual = keeper;
    for (int round = 0; round < (usual.tick == 1 ? 2 : 1) && best < enough; ++round) {
      keeper = usual;
      if (usual.tick == 1 && round == 0) keeper = Keeper();
      std::map<std::pair<uint32_t, uint32_t>, int> taken;
      for (const GbaCall& c : calls) {
        if (!more() || best >= enough || asker.spent > kLook) break;
        for (uint32_t which = 0; which < 4; ++which) if (std::binary_search(heads.begin(), heads.end(), c.r[which]) && ++taken[{c.function, which}] <= 2) look(c, which, c.r[which], heads);
      }
    }
    keeper = usual;
    for (size_t k = 0; k < starts.size() && k < 8 && best < enough && more() && asker.spent < kLook; ++k) {
      const uint64_t start = uint64_t((starts[k].time + 0.1) * kSecond), early = start > uint64_t(4 * kSecond) ? start - uint64_t(4 * kSecond) : 0;
      m.back(asker.at(start));
      std::vector<uint32_t> places = m.held(heads);
      if (places.size() > 8) places.resize(8);
      for (const uint32_t a : places) {
        if (!more() || best >= enough) break;
        m.back(asker.at(early));
        size_t i = size_t(std::lower_bound(calls.begin(), calls.end(), early, [](const GbaCall& c, uint64_t t) { return c.time < t; }) - calls.begin());
        for (; i < calls.size() && calls[i].time < start; ++i) {
          m.run(calls[i].time);
          if (std::binary_search(heads.begin(), heads.end(), asker.get(a))) break;
        }
        std::set<uint32_t> once;
        for (; i < calls.size() && calls[i].time < start && once.size() < 10 && best < enough && more(); ++i) {
          if (!once.insert(calls[i].function).second) continue;
          m.back(asker.at(calls[i].time));
          const uint32_t own = asker.get(a);
          if (std::binary_search(heads.begin(), heads.end(), own)) look(calls[i], a, own, heads);
        }
      }
    }
  }
  int looked = 0, since = 0;
  for (const Try& t : tries) {
    if (!more() || best >= 7 || ++looked > 160 || asker.spent > kLook || (best >= 4 && ++since > 12)) break;
    const GbaCall& c = calls[t.call];
    for (uint32_t which = 0; which < 3; ++which) {
      if (!more() || (c.r[which] >= 0x200 && (c.r[which] >> 25 != 4 || others(c, int(which)).empty()))) continue;
      look(c, which, c.r[which], others(c, int(which)));
    }
  }
  // Or the number stands somewhere in memory, where the function that begins the music reads it.
  if (best < 4) {
    asker.spent = 0;
    std::set<std::pair<uint32_t, uint64_t>> done;  // place, and when
    int functions = 0;
    for (const Try& t : tries) {
      if (!more() || best >= 5 || asker.spent > kLook || functions >= 40) break;
      const GbaCall& c = calls[t.call];
      if (t.score > 0.8) break;
      GbaRecipe r;
      r.at = c.time, r.after = 30, r.tick = keeper.tick;
      std::memcpy(r.given, keeper.given, sizeof r.given);
      Sound usual;
      if (!asker.ask(r, nullptr, 2.5, usual) || !lasting(usual)) continue;
      ++functions;
      m.back(asker.at(c.time));
      m.follow(300);
      m.finish(uint64_t(2 * kSecond));
      const std::vector<uint32_t> read = m.read;
      int places = 0;
      for (const uint32_t a : read) {
        if (!more() || ++places > 120 || best >= 5) break;
        if (a >> 24 != 2 && a >> 24 != 3) continue;
        m.back(asker.at(c.time));
        const uint32_t own = asker.get(a);
        if ((own >= 0x80 && own >> 25 != 4) || !done.insert({a, c.time / uint64_t(0.3 * kSecond)}).second) continue;
        const std::vector<uint32_t> values = own >= 0x200 ? beside(own) : std::vector<uint32_t>();
        if (own >= 0x200 && values.empty()) continue;
        // (Does it matter at all?)
        r.which = a;
        bool matters = false;
        for (const uint32_t v : {values.size() > 1 ? values[values[0] == own] : own + 1, values.size() > 2 ? values[2] : own ? own - 1 : 2}) {
          Sound s;
          matters = matters || (asker.ask(r, &v, 2, s) && difference(s, usual, 8, 999) > 3);
        }
        if (matters) look(c, a, own, values);
      }
    }
  }
  std::stable_sort(ways.begin(), ways.end(), [](const Way& a, const Way& b) { return a.tunes * 100 - a.recipe.after > b.tunes * 100 - b.recipe.after; });

  // Fourth: every number.
  for (size_t i = 0; i < ways.size() && i < 3 && more(); ++i) {
    const Way& w = ways[i];
    std::vector<GbaSong> songs = everyNumber(asker, w.recipe, w.values, more);
    const int n = int(std::count_if(songs.begin(), songs.end(), [](const GbaSong& s) { return s.notes; }));
    tell("  all numbers of %08x r%d at %.2f: %d tunes, %d others", w.function, w.recipe.which, double(w.recipe.at) / kSecond, n, int(songs.size()) - n);
    if (n > 130) continue;  // (every number something else)
    // No songs after all: one recording at other pitches, one song begun later each time, or the same whatever the number is.
    std::vector<GbaSong> some;
    for (const GbaSong& s : songs) if (s.notes && some.size() < 9 && more()) some.push_back(s), measure(asker, w.recipe, some.back(), more);
    size_t alike = 0;
    for (const GbaSong& a : some)
      alike = std::max(alike, size_t(std::count_if(some.begin(), some.end(), [&](const GbaSong& b) { return a.seconds > 0 && a.seconds != 180 && std::fabs(a.seconds - b.seconds) < 0.05; })));
    if (pitched(some, 4) || laterEach(some) || (some.size() >= 5 && alike * 2 > some.size())) {
      tell("%s", "  … which are no songs");
      continue;
    }
    if (songs.empty() || (!finds.songs.empty() && songs.size() <= finds.songs[0].size() * 3 / 2)) continue;
    if (!finds.songs.empty()) finds.songs.clear(), finds.recipes.clear();
    finds.recipes.push_back(w.recipe), finds.songs.push_back(std::move(songs));
    if (n >= 6) break;
  }
  // None is told a number: at least what the game was heard to play, each begun the way it did.
  if (finds.songs.empty()) {
    std::vector<Sound> heard;
    std::set<size_t> had;
    for (const Try& t : tries) {
      if (!more() || finds.songs.size() >= 8) break;
      const GbaCall& c = calls[t.call];
      size_t start = starts.size();
      for (size_t i = 0; i < starts.size(); ++i) if (double(c.time) / kSecond < starts[i].time + 0.12 && (start == starts.size() || starts[i].time < starts[start].time)) start = i;
      if (start == starts.size() || t.score > 1.5 || had.count(start)) continue;
      GbaRecipe r;
      r.at = c.time, r.which = 0, r.after = 0, r.tick = keeper.tick;
      std::memcpy(r.given, keeper.given, sizeof r.given);
      Sound s;
      if (!asker.ask(r, &c.r[0], 6, s) || !lasting(s)) continue;
      had.insert(start);
      if (!std::all_of(heard.begin(), heard.end(), [&](const Sound& h) { return difference(s, h, 6, 999) >= 3; })) continue;
      heard.push_back(std::move(s));
      GbaSong song;
      song.number = c.r[0], song.notes = true;
      finds.recipes.push_back(r), finds.songs.push_back({song});
    }
    tell("  %d as the game played them", int(finds.songs.size()));
  }
  return finds;
}

void gbaMeasure(GbaMachine& m, const GbaRecipe& recipe, GbaSong& song, const std::function<bool()>& more, std::vector<uint8_t>* there) {
  Asker asker(m);
  if (there && !there->empty()) asker.know(recipe.at, *there);
  measure(asker, recipe, song, more);
  if (there && there->empty()) *there = asker.at(recipe.at);
}

namespace {

void measure(Asker& asker, const GbaRecipe& recipe, GbaSong& song, const std::function<bool()>& more) {
  GbaMachine& m = asker.m;
  m.listen = false, m.out.clear();
  song.seconds = 0, song.loop = -1;
  if (!asker.begin(recipe, &song.number)) return;
  Sound s;
  double upto = 0;
  for (const double next : {40.0, 75.0, 140.0, 260.0, 400.0}) {
    asker.hear(next - upto, s);
    upto = next;
    const size_t n = s.bands.size();
    size_t last = n;
    while (last > 0 && s.silent(last - 1)) --last;
    if (last == 0) return;
    if (n - last > size_t(6 * kSlices) || m.lost()) { song.seconds = double(last) / kSlices + 0.3; return; }
    // Goes round: the last part was there before, and so was everything before it.
    const size_t tail = size_t(12 * kSlices);
    if (n > tail * 2) {
      double usual = 0;
      for (size_t i = n - tail; i < n; ++i) usual += s.apart(i, s, i - tail / 2 - (i % 7)) / double(tail);
      double least = 1e9;
      size_t lag = 0;
      for (size_t l = size_t(1.5 * kSlices); l + tail <= n; ++l) {
        double d = 0;
        for (size_t i = n - tail; i < n && d < least * double(tail); i += 1) d += s.apart(i, s, i - l);
        d /= double(tail);
        if (d < least * 0.8 || (d < least && d < 0.2)) least = d, lag = l;
      }
      if (lag && least < std::max(0.9, usual * 0.3)) {
        // Back to where it begins to be the same.
        size_t begin = n;
        double wrong = 0;
        size_t from = 0;
        for (size_t i = n; i-- > lag;) {
          wrong = std::max(0.0, wrong * 0.9 + s.apart(i, s, i - lag) - std::max(2.0, least * 3));
          if (wrong < 2) from = i - lag;
          else if (wrong > 14) break;
          begin = i;
        }
        (void)begin;
        song.loop = double(from) / kSlices, song.seconds = double(from + lag) / kSlices;
        song.tones.assign(kBands, 0);
        for (size_t i = from; i < from + lag && i < n; ++i) for (size_t k = 0; k < size_t(kBands); ++k) song.tones[k] += s.bands[i][k] / float(lag);
        return;
      }
    }
    if (!more()) break;
  }
  song.seconds = 180;
}

} // namespace


} // namespace gamemusic
