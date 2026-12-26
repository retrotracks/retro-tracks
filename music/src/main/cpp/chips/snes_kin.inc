// Functions known from other games to begin a song there: where this game has one like it, that is tried first (for the tool that
// makes the database, tools/soundtracks/kin.py; not in the app).

namespace {

int sameCode(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
  int same = 0;
  for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) same += a[i] == b[i];
  return int(same * 100 / std::max<size_t>(1, std::min(a.size(), b.size())));
}

// Where a place in memory lies in another function, by the instructions of two like ones that name it.
std::vector<uint32_t> placeIn(uint32_t which, const std::vector<uint8_t>& x, const std::vector<uint8_t>& y) {
  std::vector<uint32_t> out;
  if (which >= 8 && which < SnesMachine::kSaid) {
    const uint32_t at = which - 8;
    for (size_t i = 0; i + 2 < std::min(x.size(), y.size()); ++i) {
      const uint8_t low = x[i] & 0x1F;
      if (x[i] != y[i]) continue;
      const bool wide = low == 0x0C || low == 0x0D || low == 0x0E || low == 0x19 || low == 0x1C || low == 0x1D || low == 0x1E;
      const bool direct = low == 0x04 || low == 0x05 || low == 0x06 || low == 0x14 || low == 0x15 || low == 0x16;
      const uint32_t p = wide ? uint32_t(x[i + 1] | x[i + 2] << 8) : x[i + 1], q = wide ? uint32_t(y[i + 1] | y[i + 2] << 8) : y[i + 1];
      if ((wide || direct) && (at & 0xFFFF) >= p && (at & 0xFFFF) - p <= 1) out.push_back((at & 0x10000) + q + ((at & 0xFFFF) - p) + 8);
    }
  }
  out.push_back(which);
  std::vector<uint32_t> once;
  for (const uint32_t v : out) if (std::find(once.begin(), once.end(), v) == once.end()) once.push_back(v);
  return once;
}

struct KinWay { SnesRecipe recipe; int tunes = 0; uint32_t function = 0; };

template <class Tell>
std::vector<KinWay> kinWays(SnesMachine& m, Asker& asker, const std::vector<SnesCall>& calls, const std::unordered_map<uint32_t, SnesMachine::Rare>& rare, uint16_t fill, const std::vector<SnesSign>& signs,
                            const std::function<bool()>& more, const Tell& tell) {
  std::vector<KinWay> ways;
  std::map<uint32_t, std::vector<std::pair<uint32_t, uint64_t>>> when;  // how much it told, and when
  for (const SnesCall& c : calls) when[c.function].push_back({c.told, c.time});
  for (const auto& [f, r] : rare) if (!when.count(f)) for (const SnesCall& c : r.first) when[f].push_back({0, c.time});
  struct Match { int like; uint32_t function; const SnesSign* sign; std::vector<uint8_t> code; };
  std::vector<Match> matches;
  for (const auto& [f, times] : when) {
    const std::vector<uint8_t> code = m.code(f, 56);
    std::vector<Match> here;
    for (const SnesSign& s : signs) if (const int like = sameCode(s.code, code); like >= 72) here.push_back({like, f, &s, code});
    std::stable_sort(here.begin(), here.end(), [](const Match& a, const Match& b) { return a.like > b.like; });
    std::set<uint32_t> places;
    for (const Match& x : here) if (places.insert(placeIn(x.sign->way.which, x.sign->code, x.code)[0]).second && places.size() <= 3) matches.push_back(x);
  }
  std::stable_sort(matches.begin(), matches.end(), [](const Match& a, const Match& b) { return a.like > b.like; });
  tell("%d functions, %d like a known one", int(when.size()), int(matches.size()));
  const double listen = 8;
  int best = 0;
  for (size_t k = 0; k < matches.size() && k < 12 && best < 6 && more(); ++k) {
    const Match& x = matches[k];
    // (Its calls that told the sound chip something first; each second of the game once.)
    std::vector<std::pair<uint32_t, uint64_t>> times = when[x.function];
    std::stable_sort(times.begin(), times.end(), [](const auto& a, const auto& b) { return (a.first > 0) > (b.first > 0); });
    std::vector<uint64_t> spots;
    for (const auto& [told, t] : times) if (spots.size() < 5 && t > uint64_t(0.5 * kSecond) && std::none_of(spots.begin(), spots.end(), [&](uint64_t s) { return std::llabs(int64_t(s) - int64_t(t)) < int64_t(kSecond); })) spots.push_back(t);
    int most = 0;
    for (const uint64_t at : spots) for (const uint32_t which : placeIn(x.sign->way.which, x.sign->code, x.code)) {
      if (best >= 6 || !more()) break;
      SnesRecipe r;
      r.fill = fill, r.at = at, r.which = which, r.after = x.sign->way.after, r.most = 10000;
      const Heard hum = asker.hum(r, listen);
      m.back(asker.at(fill, at));
      const int own = m.argument(which);
      std::vector<int> probe;
      auto add = [&](int v) { if (v >= 0 && v < 256 && std::find(probe.begin(), probe.end(), v) == probe.end()) probe.push_back(v); };
      for (const int v : {own, own + 1, own - 1}) add(v);
      for (const int v : x.sign->numbers) add(v);
      for (const int v : {own + 2, 1, 2, 3, 5, 8, 11, 14, 18, 24}) add(v);
      std::vector<Heard> tunes;
      int asked = 0;
      for (const int v : probe) {
        if (++asked > (tunes.empty() ? 7 : 15) || tunes.size() >= 10 || !more()) break;
        Heard h = asker.ask(r, v, listen);
        if (!h.back) continue;
        h.notes = fresh(h, hum);
        if (!lasting(h.notes, listen)) continue;
        bool other = true;
        for (const Heard& t : tunes) other = other && lasting(fresh(h, t), listen);
        if (other) tunes.push_back(std::move(h));
      }
      if (tunes.empty()) continue;
      std::vector<const std::vector<SnesNote>*> all;
      for (const Heard& t : tunes) all.push_back(&t.notes);
      if (tunes.size() >= 4 && noSongs(all, listen)) continue;
      tell("  %06x like that of %s (%d %%) at %.2f, %s: %d tunes", x.function, x.sign->from.c_str(), x.like, double(at) / kSecond, named(which).c_str(), int(tunes.size()));
      ways.push_back({r, int(tunes.size()), x.function}), best = std::max(best, int(tunes.size())), most = std::max(most, int(tunes.size()));
    }
  }
  return ways;
}

} // namespace
