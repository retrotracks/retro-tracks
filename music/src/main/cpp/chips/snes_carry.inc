// How one release of a Super Nintendo game is asked for its songs, carried over to another one (for the tool that makes the
// database, tools/soundtracks/carry.py; not in the app). The functions are found again by their code, the places in memory by
// the instructions that name them, the moments by waiting until that release calls the function itself. What is heard has to be
// the tune known from the first release.

namespace {

using SnesCode = std::vector<uint8_t>;

} // namespace

bool snesSign(SnesMachine& there, const SnesRecipe& way, SnesSign& sign) {
  if (way.which >= SnesMachine::kOther) return false;
  there.power(way.fill), there.run(way.at);
  if (there.lost()) return false;
  sign.code = there.code(there.place(), 56), sign.way = way;
  return true;
}

SnesFinds snesCarry(SnesMachine& a, const std::vector<SnesRecipe>& ways, const std::vector<std::vector<SnesSong>>& known, SnesMachine& b, const std::function<bool()>& more, const std::function<void(const std::string&)>& say) {
  SnesFinds finds;
  auto tell = [&](const char* format, auto... values) {
    if (!say) return;
    char line[300];
    if constexpr (sizeof...(values) == 0) std::snprintf(line, sizeof line, "%s", format);
    else std::snprintf(line, sizeof line, format, values...);
    say(line);
  };
  Asker there(a, more), here(b, more);
  constexpr size_t kCode = 56;

  // The release in question runs by itself: every function it calls, and when.
  std::vector<SnesCall> calls;
  std::unordered_map<uint32_t, SnesMachine::Rare> rare;
  const uint16_t fill = ways.empty() ? uint16_t(0x55) : ways[0].fill;
  uint64_t longest = 0;
  for (const SnesRecipe& w : ways) longest = std::max({longest, w.at, w.bankAt});
  const double run = std::clamp(double(longest) / kSecond * 1.3 + 15, 80.0, 170.0);
  b.power(fill);
  b.calls.clear(), b.notes.clear(), b.rare.clear(), b.watching = b.listRare = true;
  for (double t = 1; t <= run && !b.lost() && more(); ++t) b.run(uint64_t(t * kSecond));
  b.watching = b.listRare = false;
  calls.swap(b.calls), rare.swap(b.rare), b.notes.clear();
  std::map<uint32_t, std::vector<uint64_t>> when;
  for (const auto& [f, r] : rare) for (const SnesCall& c : r.first) when[f].push_back(c.time);
  for (const SnesCall& c : calls) when[c.function].push_back(c.time);
  for (auto& [f, times] : when) std::sort(times.begin(), times.end()), times.erase(std::unique(times.begin(), times.end()), times.end());
  std::map<uint32_t, SnesCode> codes;
  for (const auto& [f, times] : when) codes[f] = b.code(f, int(kCode));
  tell("%d functions in %.0f s", int(when.size()), run);

  struct Found { uint32_t function; int like; };
  std::map<uint32_t, std::vector<Found>> twins;
  auto again = [&](uint32_t f, const SnesCode& code) -> const std::vector<Found>& {
    const auto it = twins.find(f);
    if (it != twins.end()) return it->second;
    std::vector<Found> found;
    for (const auto& [g, c] : codes) if (const int like = sameCode(code, c); like >= 55) found.push_back({g, like});
    std::stable_sort(found.begin(), found.end(), [&](const Found& x, const Found& y) { return x.like - (x.function != f) > y.like - (y.function != f); });
    if (found.size() > 2) found.resize(2);
    return twins.emplace(f, std::move(found)).first->second;
  };
  // Their calls, those at about the same time first.
  // (Of a function that runs at every picture only those that told the sound chip something; for a set those that told it most.)
  std::map<uint32_t, std::vector<std::pair<uint32_t, uint64_t>>> telling;
  for (const SnesCall& c : calls) if (c.told) telling[c.function].push_back({c.told, c.time});
  auto moments = [&](uint32_t f, uint64_t at, size_t most, bool set) {
    std::vector<uint64_t> times;
    auto told = telling[f];
    if (told.size() >= 2) {
      if (set) {
        std::stable_sort(told.begin(), told.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
        for (const auto& [n, time] : told) if (times.size() < most && n * 3 >= told[0].first) times.push_back(time);
        return times;
      }
      for (const auto& [n, time] : told) times.push_back(time);
    } else times = when[f];
    std::stable_sort(times.begin(), times.end(), [&](uint64_t x, uint64_t y) { return std::llabs(int64_t(x) - int64_t(at)) < std::llabs(int64_t(y) - int64_t(at)); });
    if (times.size() > most) {
      // (Half of them near it, the others from everywhere.)
      std::vector<uint64_t> some(times.begin(), times.begin() + long(most / 2));
      for (size_t i = most / 2; i < times.size() && some.size() < most; i += std::max<size_t>(1, (times.size() - most / 2) / (most - most / 2))) some.push_back(times[i]);
      times.swap(some);
    }
    return times;
  };

  auto alike = [](const std::vector<SnesNote>& x, const std::vector<SnesNote>& y) {
    // (By the notes of every voice in a row; a short one by its first notes.)
    const auto p = phrases(x), q = phrases(y);
    if (p.size() >= 3 && q.size() >= 3) {
      size_t both = 0;
      for (const uint64_t v : p) both += q.count(v);
      return both * 10 >= std::min(p.size(), q.size()) * 6;
    }
    size_t n = 0, same = 0;
    std::map<int, std::vector<uint32_t>> v, w;
    for (const SnesNote& s : x) v[s.voice].push_back(uint32_t(s.pitch) << 8 | s.sample);
    for (const SnesNote& s : y) w[s.voice].push_back(uint32_t(s.pitch) << 8 | s.sample);
    for (const auto& [voice, l] : v) for (size_t i = 0; i < l.size() && i < 8; ++i, ++n) same += i < w[voice].size() && w[voice][i] == l[i];
    return n >= 1 && same * 10 >= n * 8 && y.size() * 2 <= x.size() * 3 + 2;
  };

  // The ways that differ only in the set go together.
  std::map<std::vector<uint64_t>, std::vector<size_t>> groups;
  for (size_t i = 0; i < ways.size(); ++i) {
    const SnesRecipe& w = ways[i];
    groups[{w.fill, w.at, w.which, uint64_t(w.after), w.bankAt, w.bankWhich, uint64_t(w.bank >= 0), w.with, uint64_t(w.loud >= 0)}].push_back(i);
  }
  for (const auto& [key, group] : groups) {
    if (!more()) break;
    const SnesRecipe& w = ways[group[0]];
    if (w.which >= SnesMachine::kOther || w.bankWhich >= SnesMachine::kOther || w.fill != fill) { tell("a function for every set: not carried"); continue; }
    // How some of its songs sound there.
    struct Probe { size_t way; SnesSong song; Heard heard; };
    std::vector<Probe> probes;
    std::vector<std::pair<size_t, const SnesSong*>> some;
    for (const bool music : {true, false}) for (size_t k = 0; k < 6; ++k) for (const size_t g : group) {
      size_t n = 0;
      for (const SnesSong& s : known[g]) if (s.music == music && n++ == k) some.push_back({g, &s});
    }
    for (size_t i = 0; i < some.size() && probes.size() < 5 && i < 14 && more(); ++i) {
      Heard h = there.ask(ways[some[i].first], some[i].second->number, 5, some[i].second->before);
      if (h.back && h.notes.size() >= (some[i].second->music ? 6u : 2u)) probes.push_back({some[i].first, *some[i].second, std::move(h)});
    }
    if (probes.empty()) { tell("nothing is heard there"); continue; }
    a.back(there.at(w.fill, w.at));
    const uint32_t f = a.place();
    const SnesCode code = a.code(f, int(kCode));
    uint32_t bankF = 0;
    SnesCode bankCode;
    if (w.bank >= 0) a.back(there.at(w.fill, w.bankAt)), bankF = a.place(), bankCode = a.code(bankF, int(kCode));
    const auto fs = again(f, code);
    const auto bs = w.bank >= 0 ? again(bankF, bankCode) : std::vector<Found>{{0, 100}};
    tell("%06x -> %06x (%d %%)%s", f, fs.empty() ? 0 : fs[0].function, fs.empty() ? 0 : fs[0].like, w.bank < 0 ? "" : bs.empty() ? ", its sets nowhere" : ", and its sets");
    if (fs.empty() || bs.empty()) continue;
    SnesRecipe best;
    size_t most = 0;
    int tried = 0;
    for (const Found& g : fs) for (const uint64_t at : moments(g.function, w.at, 12, false)) {
      if (most * 5 >= probes.size() * 4 || !more() || tried > 60) break;
      for (const Found& bg : bs) {
        const std::vector<uint64_t> bankTimes = w.bank < 0 ? std::vector<uint64_t>{0} : w.bankAt == w.at ? std::vector<uint64_t>{at} : moments(bg.function, w.bankAt, 5, true);
        for (const uint64_t bankAt : bankTimes) for (const uint32_t which : placeIn(w.which, code, codes[g.function])) for (const uint32_t bankWhich : w.bank < 0 ? std::vector<uint32_t>{0} : placeIn(w.bankWhich, bankCode, codes[bg.function])) {
          if (most * 5 >= probes.size() * 4 || !more()) break;
          ++tried;
          SnesRecipe r = w;
          r.at = at, r.which = which, r.bankAt = bankAt, r.bankWhich = bankWhich;
          size_t good = 0, asked = 0, sounds = 0;
          for (const Probe& p : probes) {
            if (asked >= 2 && !good) break;
            ++asked;
            r.bank = ways[p.way].bank;
            const Heard h = here.ask(r, p.song.number, 5, p.song.before);
            sounds += h.back && h.notes.size() > 2;
            good += h.back && alike(p.heard.notes, h.notes);
          }
          if (good > most) most = good, best = r;
          tell("  at %.2f %s%s: %d of %d the same tune, %d sound", double(at) / kSecond, named(which).c_str(), w.bank < 0 ? "" : (" with " + named(bankWhich)).c_str(), int(good), int(asked), int(sounds));
        }
      }
    }
    if (most * 2 < probes.size() || !most) continue;
    // All of its songs.
    for (const size_t g : group) {
      SnesRecipe r = best;
      r.bank = ways[g].bank, r.with = ways[g].with, r.loud = ways[g].loud;
      std::vector<SnesSong> songs;
      int other = 0;
      for (const SnesSong& s : known[g]) {
        if (!more()) break;
        const Heard x = there.ask(ways[g], s.number, 5, s.before);
        const Heard y = here.ask(r, s.number, 5, s.before);
        if (!x.back || !y.back || y.notes.empty() || !alike(x.notes, y.notes)) { ++other; continue; }
        SnesSong n;
        n.number = s.number, n.before = s.before, n.print = y.print, n.notes = s.music || lasting(y.notes, 5);
        songs.push_back(n);
      }
      if (other) tell("  %d of %d songs are something else", other, int(known[g].size()));
      if (!songs.empty()) finds.recipes.push_back(r), finds.songs.push_back(std::move(songs));
    }
    there.forget(), here.forget();
  }
  return finds;
}
