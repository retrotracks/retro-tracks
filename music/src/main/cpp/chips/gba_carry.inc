// How one Game Boy Advance game is asked for its songs, carried over to another release or to another game with the same
// sound program (for the tool that makes the database, tools/soundtracks/carry.py; not in the app). A way is a function, the
// moment it is called at, what it is told, and what keeps the music going. In another cartridge all of that lies elsewhere:
// the functions are found again by their code, the places in memory by the instructions that name them, the moment by
// waiting until that game calls the function itself.

namespace {

struct GbaTwins {
  const GbaMachine &a, &b;
  std::map<uint32_t, uint32_t> named;  // an address the one program names, and what stands at the same place of the other
  std::set<std::pair<uint32_t, uint32_t>> walked;

  static uint32_t half(const GbaMachine& m, uint32_t at) { return uint32_t(m.byte(at)) | uint32_t(m.byte(at + 1)) << 8; }
  static uint32_t word(const GbaMachine& m, uint32_t at) { return half(m, at) | half(m, at + 2) << 16; }

  // How much of two functions is the same, addresses aside: 0 to 1.
  double alike(uint32_t f, uint32_t g, int length = 44) const {
    if ((f ^ g) & 1) return 0;
    int same = 0, all = 0;
    if (f & 1) {
      f &= ~1u, g &= ~1u;
      for (int i = 0; i < length; ++i) {
        const uint32_t x = half(a, f + uint32_t(i) * 2), y = half(b, g + uint32_t(i) * 2);
        const uint32_t kind = x >> 11;
        if (kind == 30 || kind == 31) { ++all, same += y >> 11 == kind; continue; }        // a call
        if (kind == 9) { ++all, same += y >> 8 == x >> 8; continue; }                      // a word from behind the function
        ++all, same += x == y;
      }
    } else {
      for (int i = 0; i < length / 2; ++i) {
        const uint32_t x = word(a, f + uint32_t(i) * 4), y = word(b, g + uint32_t(i) * 4);
        if ((x >> 25 & 7) == 5) ++all, same += x >> 24 == y >> 24;
        else if ((x & 0x0F7F0000) == 0x051F0000) ++all, same += x >> 12 == y >> 12;
        else ++all, same += x == y;
      }
    }
    return all ? double(same) / all : 0;
  }

  // Goes through two functions side by side, and through what they call.
  void walk(uint32_t f, uint32_t g, int deep = 3) {
    if (walked.size() > 400 || !(f & 1) || !(g & 1) || !walked.insert({f, g}).second || alike(f, g, 24) < 0.6) return;
    named.emplace(f, g);
    const uint32_t x0 = f & ~1u, y0 = g & ~1u;
    int apart = 0;
    for (uint32_t i = 0; i < 400; ++i) {
      const uint32_t x = half(a, x0 + i * 2), y = half(b, y0 + i * 2);
      if (x >> 11 == 9 && y >> 8 == x >> 8) {
        const uint32_t p = word(a, ((x0 + i * 2 + 4) & ~3u) + (x & 255) * 4), q = word(b, ((y0 + i * 2 + 4) & ~3u) + (y & 255) * 4);
        named.emplace(p, q);
        if ((p & 1) && (q & 1) && p >> 25 == 4 && q >> 25 == 4 && deep) walk(p, q, deep - 1);
      } else if (x >> 11 == 30 && y >> 11 == 30) {
        const uint32_t x2 = half(a, x0 + i * 2 + 2), y2 = half(b, y0 + i * 2 + 2);
        auto target = [](uint32_t at, uint32_t h, uint32_t l) { return (at + 4 + uint32_t(int32_t(h << 21) >> 9) + (l & 0x7FF) * 2) | 1; };
        if (x2 >> 11 == 31 && y2 >> 11 == 31 && deep) walk(target(x0 + i * 2, x, x2), target(y0 + i * 2, y, y2), deep - 1);
        ++i;
        continue;
      } else if (x != y && ++apart > 6) break;
      // (Its end: it goes back and no longer jump is waiting. Close enough: the next one is most often the same too.)
      if (i > 4 && ((x & 0xFF00) == 0xBD00 || (x & 0xFF87) == 0x4700) && i > 60) break;
    }
  }

  // Where a place in memory lies over there; 0: no telling.
  uint32_t place(uint32_t p) const {
    const auto exact = named.find(p);
    if (exact != named.end()) return exact->second;
    auto i = named.upper_bound(p);
    while (i != named.begin()) {
      --i;
      if (p - i->first > 0x2000) break;
      if (i->first >> 24 == p >> 24 && i->second >> 24 == p >> 24) return i->second + (p - i->first);
    }
    return 0;
  }
};

} // namespace

GbaFinds gbaCarry(GbaMachine& there, const GbaRecipe& way, const std::vector<uint32_t>& numbers, GbaMachine& m, const std::function<bool()>& more, const std::function<void(const std::string&)>& say) {
  GbaFinds finds;
  auto tell = [&](const char* format, auto... values) {
    if (!say) return;
    char line[300];
    std::snprintf(line, sizeof line, format, values...);
    say(line);
  };
  // The other one, right where its way begins, and the functions that were open then.
  Asker known(there);
  const uint64_t early = way.at > uint64_t(kSecond / 2) ? way.at - uint64_t(kSecond / 2) : 0;
  there.power(), there.run(early);
  there.calls.clear(), there.watching = true;
  there.run(way.at);
  there.watching = false;
  std::vector<GbaCall> last;
  last.swap(there.calls);
  if (there.lost()) return finds;
  const uint32_t function = there.function();
  std::vector<uint32_t> around;
  for (size_t i = last.size(); i-- > 0;) if (last[i].function == function && last[i].time <= there.clock()) {
    for (int p = last[i].parent; p >= 0 && around.size() < 6; p = last[size_t(p)].parent) around.push_back(last[size_t(p)].function);
    break;
  }
  std::vector<uint8_t> moment;
  there.keep(moment);

  // This one runs by itself.
  std::vector<GbaCall> calls;
  m.power();
  m.calls.clear(), m.watching = true;
  for (int t = 1; t <= 120 && !m.lost() && more(); ++t) m.run(uint64_t(t * kSecond));
  m.watching = false;
  calls.swap(m.calls);
  GbaTwins twins{there, m, {}, {}};
  std::map<uint32_t, int> often;
  for (const GbaCall& c : calls) ++often[c.function];
  auto again = [&](uint32_t f, double least) {
    std::vector<std::pair<double, uint32_t>> found;
    for (const auto& [g, n] : often) { const double like = twins.alike(f, g); if (like >= least) found.push_back({like, g}); }
    std::sort(found.begin(), found.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
    return found;
  };
  const auto its = again(function, 0.75);
  if (its.empty()) {
    const auto near = again(function, 0.3);
    uint32_t place = 0;
    double like = 0;
    for (uint32_t at = 0xC0; at + 100 < m.size(); at += function & 1 ? 2 : 4) {
      const uint32_t g = 0x08000000u + at + (function & 1);
      if (GbaTwins::half(m, g & ~1u) >> 9 != GbaTwins::half(there, function & ~1u) >> 9) continue;
      const double x = twins.alike(function, g);
      if (x > like) like = x, place = g;
    }
    tell("%08x is not called there: the nearest of %d functions is %08x (%.0f %%), in the cartridge %08x (%.0f %%)", function, int(often.size()), near.empty() ? 0 : near[0].second, near.empty() ? 0.0 : near[0].first * 100, place, like * 100);
    return finds;
  }
  tell("%08x is %08x there (%.0f %% alike, %d calls)", function, its[0].second, its[0].first * 100, often[its[0].second]);

  // Everything the two name alike.
  const uint32_t mine = its[0].second;
  twins.walk(function, mine);
  std::vector<uint32_t> ticks = {way.tick};
  if (way.tick > 2) {
    ticks.clear();
    const auto t = again(way.tick, 0.75);
    if (!t.empty()) ticks.push_back(t[0].second), twins.walk(way.tick, t[0].second);
  }
  for (const uint32_t f : around) { const auto g = again(f, 0.7); if (!g.empty()) twins.walk(f, g[0].second, 1); }
  std::vector<uint32_t> places = {way.which};
  if (way.which >= 16) {
    places.clear();
    if (const uint32_t p = twins.place(way.which)) places.push_back(p);
    if (std::find(places.begin(), places.end(), way.which) == places.end()) places.push_back(way.which);
    tell("place %x is %x there, of %d named alike", way.which, places[0], int(twins.named.size()));
  }
  if (way.tick != 0) ticks.push_back(0);

  const bool pointers = !numbers.empty() && numbers[0] >= 0x10000;
  Asker asker(m);
  GbaRecipe best;
  std::vector<uint32_t> bestValues;
  int most = 0, tried = 0;
  std::set<std::array<uint32_t, 5>> once;
  const int enough = std::min<int>(6, std::max<int>(2, int(numbers.size()) * 2 / 3));
  for (const GbaCall& c : calls) {
    if (most >= enough || !more() || tried >= 14) break;
    if (c.function != mine || !once.insert({c.function, c.r[0], c.r[1] , 0, 0}).second) continue;
    ++tried;
    bool plays = false;
    for (const uint32_t place : places) for (const uint32_t tick : ticks) for (const int after : {way.after, way.after ? 0 : 30}) {
      if (most >= enough || !more()) break;
      GbaRecipe r;
      r.at = c.time, r.which = place, r.after = after, r.tick = tick;
      if (tick == 2) {
        r.given[0] = twins.place(way.given[0]) ? twins.place(way.given[0]) : way.given[0], r.given[1] = way.given[1];
      } else if (tick > 2) {
        // (What it was last given there; else what the other one was, found again.)
        const GbaCall* near = nullptr;
        for (const GbaCall& k : calls) if (k.function == tick && (!near || k.time <= c.time + uint64_t(kSecond))) near = &k;
        for (int i = 0; i < 4; ++i) r.given[i] = near ? near->r[i] : twins.place(way.given[i]) ? twins.place(way.given[i]) : way.given[i];
      }
      std::vector<uint32_t> values;
      if (pointers) {
        values = m.heads();
        auto add = [&](const std::vector<uint32_t>& l) { for (const uint32_t v : l) if (v >> 25 == 4 && std::find(values.begin(), values.end(), v) == values.end()) values.push_back(v); };
        m.back(asker.at(c.time));
        const uint32_t own = place < 16 ? c.r[place] : asker.get(place);
        if (place < 16) add(m.handed(c.function, int(place)));
        if (own >> 25 == 4) add(m.listed(own)), add(m.shaped(own)), add({own});
      } else values = numbers;
      if (values.empty()) continue;
      std::vector<Sound> heard;
      int asked = 0;
      for (const uint32_t v : values) {
        if (!more() || ++asked > (heard.empty() ? 6 : 12)) break;
        Sound s;
        if (!asker.ask(r, &v, 4, s) || !lasting(s)) continue;
        if (std::all_of(heard.begin(), heard.end(), [&](const Sound& h) { return difference(s, h, 6, 999) >= 3; })) heard.push_back(std::move(s));
      }
      plays = plays || !heard.empty();
      if (int(heard.size()) > most) most = int(heard.size()), best = r, bestValues = pointers ? values : std::vector<uint32_t>();
      tell("  at %.2f place %x tick %x after %d: %d tunes of %d", double(c.time) / kSecond, place, tick, after, int(heard.size()), asked);
    }
  }
  if (most < 2) return finds;
  std::vector<GbaSong> songs = everyNumber(asker, best, bestValues, more);
  const int n = int(std::count_if(songs.begin(), songs.end(), [](const GbaSong& s) { return s.notes; }));
  tell("%d tunes, %d others", n, int(songs.size()) - n);
  if (n < 2 || n > 200) return finds;
  finds.recipes.push_back(best), finds.songs.push_back(std::move(songs));
  return finds;
}

// ---- By the sound program alone: games of other titles that were made with the same one. ----

namespace {
double likeCode(const std::vector<uint8_t>& x, const GbaMachine& m, uint32_t f, bool thumb) {
  if (x.size() < 40 || bool(f & 1) != thumb) return 0;
  int same = 0, all = 0;
  const uint32_t at = f & ~1u;
  if (thumb) {
    for (size_t i = 0; i + 2 <= x.size(); i += 2) {
      const uint32_t p = uint32_t(x[i]) | uint32_t(x[i + 1]) << 8, q = GbaTwins::half(m, at + uint32_t(i)), kind = p >> 11;
      ++all, same += kind == 30 || kind == 31 ? q >> 11 == kind : kind == 9 ? q >> 8 == p >> 8 : p == q;
    }
  } else {
    for (size_t i = 0; i + 4 <= x.size(); i += 4) {
      const uint32_t p = uint32_t(x[i]) | uint32_t(x[i + 1]) << 8 | uint32_t(x[i + 2]) << 16 | uint32_t(x[i + 3]) << 24, q = GbaTwins::word(m, at + uint32_t(i));
      ++all, same += (p >> 25 & 7) == 5 ? p >> 24 == q >> 24 : (p & 0x0F7F0000) == 0x051F0000 ? p >> 12 == q >> 12 : p == q;
    }
  }
  return all ? double(same) / all : 0;
}
} // namespace

bool gbaSign(GbaMachine& there, const GbaRecipe& way, GbaSign& sign) {
  there.power(), there.run(way.at);
  if (there.lost()) return false;
  const uint32_t f = there.function();
  sign.way = way, sign.thumb = f & 1, sign.tickThumb = way.tick & 1;
  for (uint32_t i = 0; i < 88; ++i) sign.code.push_back(there.byte((f & ~1u) + i));
  if (way.tick > 2) for (uint32_t i = 0; i < 88; ++i) sign.tick.push_back(there.byte((way.tick & ~1u) + i));
  return true;
}

GbaFinds gbaKin(GbaMachine& m, const std::vector<GbaSign>& signs, const std::function<bool()>& more, const std::function<void(const std::string&)>& say) {
  GbaFinds finds;
  auto tell = [&](const char* format, auto... values) {
    if (!say) return;
    char line[300];
    std::snprintf(line, sizeof line, format, values...);
    say(line);
  };
  std::vector<GbaCall> calls;
  m.power();
  m.calls.clear(), m.watching = true;
  for (int t = 1; t <= 110 && !m.lost() && more(); ++t) m.run(uint64_t(t * kSecond));
  m.watching = false;
  calls.swap(m.calls);
  std::map<uint32_t, int> often;
  for (const GbaCall& c : calls) if (!c.interrupt) ++often[c.function];
  for (const GbaCall& c : calls) often.emplace(c.function, 0);
  struct Match { double like; uint32_t function; const GbaSign* sign; };
  std::vector<Match> matches;
  for (const auto& [f, n] : often) {
    if (n > 60) continue;  // (called all the time: no song is begun there)
    std::vector<Match> here;
    for (const GbaSign& s : signs) if (const double like = likeCode(s.code, m, f, s.thumb); like >= 0.86) here.push_back({like, f, &s});
    std::stable_sort(here.begin(), here.end(), [](const Match& a, const Match& b) { return a.like > b.like; });
    // (One of a kind: told in the same register, kept going in the same way.)
    std::set<std::array<uint32_t, 3>> kinds;
    for (const Match& x : here) if (kinds.insert({x.sign->way.which, uint32_t(x.sign->way.tick > 2 ? 9 : x.sign->way.tick), uint32_t(x.sign->numbers[0] >= 0x10000)}).second && kinds.size() <= 3) matches.push_back(x);
  }
  std::stable_sort(matches.begin(), matches.end(), [](const Match& a, const Match& b) { return a.like > b.like; });
  tell("%d functions, %d like a known one", int(often.size()), int(matches.size()));
  Asker asker(m);
  GbaRecipe best;
  std::vector<uint32_t> bestValues;
  int most = 0;
  for (size_t k = 0; k < matches.size() && k < 14 && most < 6 && more(); ++k) {
    const Match& x = matches[k];
    const GbaRecipe& way = x.sign->way;
    std::vector<uint32_t> ticks;
    if (way.tick > 2) {
      double like = 0.8;
      uint32_t tick = 0;
      for (const auto& [f, n] : often) if (const double l = likeCode(x.sign->tick, m, f, x.sign->tickThumb); l > like) like = l, tick = f;
      if (tick) ticks.push_back(tick);
    } else if (way.tick < 2) ticks.push_back(way.tick);
    for (const uint32_t t : {0u, 1u}) if (std::find(ticks.begin(), ticks.end(), t) == ticks.end()) ticks.push_back(t);
    const bool pointers = x.sign->numbers[0] >= 0x10000;
    tell("  %08x like that of %s (%.0f %%), %d calls", x.function, x.sign->from.c_str(), x.like * 100, often[x.function]);
    int tried = 0;
    std::set<std::pair<uint32_t, uint32_t>> once;
    for (const GbaCall& c : calls) {
      if (c.function != x.function || c.interrupt || !once.insert({c.r[0], c.r[1]}).second) continue;
      if (++tried > 5 || most >= 6 || !more()) break;
      bool sounds = false;
      for (const uint32_t tick : ticks) for (const int after : {way.after, way.after ? 0 : 30}) {
        if (most >= 6 || !more()) break;
        GbaRecipe r;
        r.at = c.time, r.which = way.which, r.after = after, r.tick = tick;
        if (tick > 2) {
          const GbaCall* near = nullptr;
          for (const GbaCall& t : calls) if (t.function == tick && (!near || t.time <= c.time + uint64_t(kSecond))) near = &t;
          for (int i = 0; i < 4 && near; ++i) r.given[i] = near->r[i];
        }
        std::vector<uint32_t> values;
        if (pointers) {
          values = m.heads();
          auto add = [&](const std::vector<uint32_t>& l) { for (const uint32_t v : l) if (v >> 25 == 4 && std::find(values.begin(), values.end(), v) == values.end()) values.push_back(v); };
          const uint32_t own = c.r[way.which & 3];
          add(m.handed(c.function, int(way.which)));
          if (own >> 25 == 4) add(m.listed(own)), add(m.shaped(own)), add({own});
        } else {
          for (const uint32_t v : {c.r[way.which & 3], 1u, 2u, 3u, 5u, 8u, 0u, 4u, 11u, 20u}) if (v < 0x400) values.push_back(v);
          for (size_t i = 0; i < x.sign->numbers.size() && i < 4; ++i) values.push_back(x.sign->numbers[i]);
        }
        std::vector<Sound> heard;
        int asked = 0;
        for (const uint32_t v : values) {
          if (!more() || ++asked > (heard.empty() ? 6 : 14)) break;
          Sound s;
          if (!asker.ask(r, &v, 4, s) || !lasting(s)) continue;
          sounds = true;
          if (std::all_of(heard.begin(), heard.end(), [&](const Sound& h) { return difference(s, h, 6, 999) >= 3; })) heard.push_back(std::move(s));
        }
        if (!heard.empty()) tell("    at %.2f r%d tick %x after %d: %d tunes of %d", double(c.time) / kSecond, int(way.which), tick, after, int(heard.size()), asked);
        if (int(heard.size()) > most) most = int(heard.size()), best = r, bestValues = pointers ? values : std::vector<uint32_t>();
      }
      if (!sounds && tried >= 3) break;
    }
  }
  if (most < 2) return finds;
  std::vector<GbaSong> songs = everyNumber(asker, best, bestValues, more);
  const int n = int(std::count_if(songs.begin(), songs.end(), [](const GbaSong& s) { return s.notes; }));
  tell("%d tunes, %d others", n, int(songs.size()) - n);
  if (n < 2 || n > 200) return finds;
  finds.recipes.push_back(best), finds.songs.push_back(std::move(songs));
  return finds;
}
