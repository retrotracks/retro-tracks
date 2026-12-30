// The test tool's way of looking into one Super Nintendo game by hand (not in the app). What is asked for, one after another with
// spaces between them:
//   calls              every function called in the first `run` seconds: how often, when first, what it was told, how much it told
//   writes:<addr>      (hex) the moments the byte of memory there changes, with its value
//   call:<clock>       the function entered at that moment (hex): its place, registers, what it reads, what it tells the sound chip
//   ask:<recipe>:<numbers "1-20,30">   what is heard after each of them: notes, kinds, a mark that is the same for the same tune
namespace {

std::string probeCall(const SnesCall& c) {
  char t[160];
  std::snprintf(t, sizeof t, "%06x at %.2f (%llx) a=%04x x=%04x y=%04x told %u%s", c.function, double(c.time) / kSecond, static_cast<unsigned long long>(c.time), c.a, c.x, c.y, c.told, c.interrupt ? " irq" : "");
  return t;
}

} // namespace

void snesProbe(SnesMachine& m, uint16_t fill, double seconds, const std::string& what, const std::function<bool(const std::string&, SnesRecipe&)>& parse, const std::function<void(const std::string&)>& say) {
  const std::function<bool()> always = [] { return true; };
  Asker asker(m, always);
  char t[400];
  std::string word;
  for (const char ch : what + " ") {
    if (ch != ' ') { word += ch; continue; }
    if (word == "calls") {
      m.power(fill);
      m.calls.clear(), m.notes.clear(), m.rare.clear(), m.watching = m.listRare = true;
      for (double s = 1; s <= seconds && !m.lost(); ++s) m.run(uint64_t(s * kSecond));
      m.watching = m.listRare = false;
      std::map<uint32_t, uint32_t> told;
      std::map<uint32_t, std::vector<SnesCall>> by;
      for (const SnesCall& c : m.calls) told[c.function] = std::max(told[c.function], c.told), by[c.function].push_back(c);
      say("notes " + std::to_string(m.notes.size()) + ", calls that told something " + std::to_string(m.calls.size()) + ", functions " + std::to_string(m.rare.size()) + (m.lost() ? " LOST" : ""));
      std::map<uint32_t, SnesMachine::Rare> all(m.rare.begin(), m.rare.end());
      for (const auto& [f, r] : all) {
        std::snprintf(t, sizeof t, "F %06x %d times, told %u |", f, r.count, told.count(f) ? told[f] : 0);
        std::string line = t;
        const auto& list = by.count(f) ? by[f] : r.first;
        for (size_t i = 0; i < list.size() && i < 5; ++i) std::snprintf(t, sizeof t, " %.2f(%llx,%x,%x,%x)", double(list[i].time) / kSecond, static_cast<unsigned long long>(list[i].time), list[i].a, list[i].x, list[i].y), line += t;
        say(line);
      }
    } else if (word.rfind("writes:", 0) == 0) {
      const uint32_t at = uint32_t(std::strtoul(word.c_str() + 7, nullptr, 16));
      m.power(fill);
      int was = -1, shown = 0;
      for (uint64_t c = 0; double(c) < seconds * kSecond && !m.lost() && shown < 60; c += kFrame / 4) {
        m.run(c);
        const int now = m.argument(8 + at);
        if (now != was) std::snprintf(t, sizeof t, "%05x = %02x at %.2f", at, now, double(m.clock()) / kSecond), say(t), ++shown;
        was = now;
      }
    } else if (word.rfind("call:", 0) == 0) {
      const uint64_t at = std::strtoull(word.c_str() + 5, nullptr, 16);
      m.back(asker.at(fill, at));
      std::snprintf(t, sizeof t, "stands in %06x at %llx, a=%02x x=%02x y=%02x", m.place(), static_cast<unsigned long long>(m.clock()), m.argument(0), m.argument(1), m.argument(2));
      say(t);
      m.said = 0, m.ports.clear(), m.listenPorts = true, m.follow(3000);
      const bool back = m.finish(uint64_t(8 * kSecond));
      m.listenPorts = false;
      std::string line = back ? "back; reads" : "does not come back; reads";
      const std::vector<uint32_t> read = m.read;
      const std::vector<uint32_t> ports = m.ports;
      m.back(asker.at(fill, at));
      for (size_t i = 0; i < read.size() && i < 400; ++i) std::snprintf(t, sizeof t, " %x=%02x", read[i], m.argument(8 + read[i])), line += t;
      say(line);
      line = "tells " + std::to_string(ports.size()) + ":";
      for (size_t i = 0; i < ports.size() && i < 60; ++i) std::snprintf(t, sizeof t, " %x:%02x", ports[i] >> 8, ports[i] & 255), line += t;
      say(line);
    } else if (word.rfind("ask:", 0) == 0) {
      const size_t two = word.find(':', 4);
      SnesRecipe r;
      if (two == std::string::npos || !parse(word.substr(4, two - 4), r)) { say("no recipe: " + word); word.clear(); continue; }
      const Heard hum = asker.hum(r, 8);
      std::snprintf(t, sizeof t, "ASK %s in %06x: %d notes when nothing is asked for", word.substr(4, two - 4).c_str(), m.place(), int(hum.notes.size()));
      say(t);
      std::string part;
      for (const char d : word.substr(two + 1) + ",") {
        if (d != ',') { part += d; continue; }
        const int a = std::atoi(part.c_str()), b = part.find('-') == std::string::npos ? a : std::atoi(part.c_str() + part.find('-') + 1);
        part.clear();
        for (int v = a; v <= b; ++v) {
          const Heard h = asker.ask(r, v, 8);
          const std::vector<SnesNote> own = fresh(h, hum);
          std::set<int> samples, voices;
          for (const SnesNote& n : own) samples.insert(n.sample), voices.insert(n.voice);
          std::snprintf(t, sizeof t, "%3d %s %3d notes, %2d new, voices %d, samples %d, %.1f s, %08x %s", v, h.back ? "" : "NOT BACK", int(h.notes.size()), int(own.size()), int(voices.size()), int(samples.size()), h.span, uint32_t(h.print), lasting(own, 8) ? "TUNE" : tune(own) ? "tune" : "");
          say(t);
        }
      }
    }
    word.clear();
  }
}
