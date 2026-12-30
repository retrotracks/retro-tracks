// PlayStation 1, Square's second kind of songs ("smds", played with "wds " or "dwds" instruments: Final Fantasy Tactics,
// Xenogears). How its driver reckons is told by xenogears-ex-machina (Brian Blakely, MIT licence), which writes the
// game's program out again step for step; what lies where in the files was first described by VGMTrans (zlib licence).

namespace {

struct SmdsTone {
  uint32_t sound = 0, loop = 0;
  int note = 0;  // (in 256ths of a key)
  int attack = 0, decay = 0, holding = 0, release = 0, level = 0, attackWay = 0, holdingWay = 0, releaseWay = 0;
};
struct SmdsBank { int key = 0; size_t first = 0; std::vector<SmdsTone> tones; };

// What follows each order, itself included (0: there is no such order).
constexpr uint8_t kSmdsBytes[128] = {
    2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 2, 4, 1, 1, 1, 0, 0, 2, 1, 1, 3, 2, 1, 1, 0, 4, 4, 4, 0,
    2, 2, 3, 0, 2, 2, 2, 3, 0, 2, 2, 0, 2, 2, 1, 1, 1, 1, 1, 1, 2, 2, 1, 1, 4, 0, 1, 1, 4, 1, 1, 0,
    1, 4, 2, 2, 2, 2, 2, 3, 2, 2, 2, 0, 0, 0, 0, 0, 2, 2, 2, 3, 3, 1, 2, 2, 4, 4, 1, 1, 1, 0, 0, 0,
    2, 2, 3, 2, 4, 4, 1, 1, 2, 2, 3, 2, 4, 4, 1, 1, 4, 4, 3, 0, 0, 2, 2, 2, 4, 3, 0, 0, 3, 2, 2, 1};

struct SmdsTrack {
  const std::vector<uint8_t>& d;
  Ps2Score* s;  // null: only how long it is
  const std::vector<SmdsBank>& banks;
  int channel;
  size_t p;
  int64_t stop;
  uint32_t tick = 0;
  int64_t loopFrom = -1, loopTo = -1;
  int notes = 0;
  bool bad = false;

  struct Now { double from = 0, to = 0; uint32_t since = 0, over = 0; double at(uint32_t t) const { return t >= since + over ? to : from + (to - from) * (t - since) / over; } };
  Now loud{127, 127}, side{64, 64};
  void sets(Now& what, double to, uint32_t over = 0) { what = {what.at(tick), to, tick, over}; }

  void put(Event::Kind kind, double value, uint32_t over = 0, int a = 0, int b = 0, uint32_t later = 0) {
    if (!s) return;
    Event e;
    e.tick = tick + later, e.kind = kind, e.channel = uint8_t(channel), e.a = uint8_t(a), e.b = uint8_t(b), e.value = value, e.over = over;
    s->events.push_back(e);
  }

  // The instrument, and the rise and fall of the sound: what the track wants, and what the chip has been told so far.
  const SmdsBank* bank = nullptr;
  int instrument = 0;
  SmdsTone want;
  int ownRelease = 0;
  bool fresh = false;
  uint16_t one = 0, two = 0;
  int64_t said = -1;
  int program = -1;
  void choose(int key) {
    bank = nullptr;
    for (const SmdsBank& b : banks) if (b.key == key) { bank = &b; break; }
    if (!bank && !banks.empty()) bank = &banks[0];
  }
  void select(int index) {
    instrument = index;
    want = bank && size_t(index) < bank->tones.size() ? bank->tones[size_t(index)] : SmdsTone{};
    ownRelease = want.release, fresh = true;
  }
  enum { Rise = 1, Fall = 2, Hold = 4, End = 8, Stand = 16, All = 31 };
  void tell(int what, uint32_t later = 0) {
    if (what & Rise) one = uint16_t((one & 0x00FF) | (want.attack & 127) << 8 | (want.attackWay >> 2 & 1) << 15);
    if (what & Fall) one = uint16_t((one & 0xFF0F) | (want.decay & 15) << 4);
    if (what & Stand) one = uint16_t((one & 0xFFF0) | (want.level & 15));
    if (what & Hold) two = uint16_t((two & 0x003F) | (want.holding & 127) << 6 | (want.holdingWay >> 1 & 3) << 14);
    if (what & End) two = uint16_t((two & 0xFFC0) | (want.release & 31) | (want.releaseWay >> 2 & 1) << 5);
    const int64_t now = one | int64_t(two) << 16;
    if (now != said) put(Event::Registers, double(now), 0, 0, 0, later), said = now;
  }

  Wobble wobbles[4];
  int chosen = 0;
  static int32_t stride(int64_t depth, int rate, int shape) {
    if (depth && rate) {
      if (shape == 2 || shape == 3) depth /= rate;
      else if (shape == 4 && rate != 1) depth /= rate - 1;
    }
    return int32_t(depth);
  }
  void waver(int which, int how) {  // how: 1 it begins anew, 2 it grows anew
    if (!s) return;
    s->wobbles.push_back(wobbles[which & 3]);
    put(Event::Waver, double(s->wobbles.size() - 1), 0, which & 3, how);
  }
  // (A rate, how far, then either how long until it begins or which shape it has.)
  void wavers(int which, int rate, int depth, int third, bool shaped) {
    if (!depth || !rate) return;
    Wobble& w = wobbles[which];
    const int64_t far = which == 0 ? int64_t(depth) * std::abs(depth) * (1 << 14) : int64_t(depth) * (1 << 24);
    rate += rate * rate / 64;
    w.shape = uint8_t(shaped ? third & 15 : which == 1 ? 2 : 3);
    w.step = stride(far, rate, w.shape), w.rate = rate, w.delay = shaped ? 0 : third * 4, w.period = 0x400, w.target = uint8_t(which);
    w.flags = uint8_t(shaped && (third & 16) ? 1 : 3);
    waver(which, 3);
  }

  double rate = 102, tempo = 1;
  void speed(uint32_t later = 0) { put(Event::Tempo, rate * tempo * 256 / 65536 * 240 / 48 * 60, 0, 0, 0, later); }

  void run() {
    static constexpr uint8_t kLong[19] = {0, 192, 144, 96, 72, 64, 48, 36, 32, 24, 18, 16, 12, 9, 8, 6, 4, 3, 2};
    struct Again { int left = 0, transpose = 0, leaving = 0; size_t start = 0, end = 0; };
    std::array<Again, 8> agains{};
    int depth = -1;
    size_t loop = 0;
    int transpose = 60, loopTranspose = 60, gate = 15, bias = 0, detune = 0, current = 0, before = 0, bend = 0;
    uint32_t loopTick = 0, bendUntil = 0;
    double bendStep = 0;
    bool released = true, legato = false, drums = false, bendHeld = false, mute = channel == 0;
    int sweepFrom = 0, sweepOver = 0, sweepTo = 0;
    bool sweep = false;
    choose(int16_t(u16(d, 0x16)));
    select(0);
    const auto byte = [&]() -> int { return p < d.size() ? d[p++] : (bad = true, 0); };
    const auto near = [&]() -> int { return int8_t(byte()); };
    const auto drum = [&](int key) -> const uint8_t* {
      const uint8_t* found = nullptr;
      for (size_t i = 0, at = u16(d, 0x20); i < d[0x15] && at + 5 <= d.size(); ++i, at += 5) if (d[at] == key) found = &d[at + 1];
      return found;
    };
    for (int most = 400000; most > 0 && !bad && int64_t(tick) < stop; --most) {
      const bool open = released;
      released = false;
      bool sounds = false, rests = false;
      int wait = 0;
      // All that takes no time, up to the next note or rest.
      for (int orders = 0;; ++orders) {
        if (p >= d.size() || orders > 20000) { bad = true; return; }
        const int op = d[p++];
        if (op < 0x80) {
          const int k = byte();
          if (k >= 228) { bad = true; return; }
          wait = kLong[k % 19];
          if (!wait) wait = byte();
          current = (transpose & 255) + k / 19;
          int key = current;
          want.release = ownRelease;
          if (drums) {
            if (const uint8_t* e = drum(current & 255)) select(e[0]), key = e[1], sets(side, e[3] & 127), put(Event::Pan, e[3] & 127);
          }
          tell(fresh ? All : End);
          fresh = false;
          const int whole = bank ? int(bank->first) + instrument : -1;
          if (open && whole != program) put(Event::Program, whole), program = whole;
          put(Event::Expression, op);
          put(Event::Fine, (detune + want.note) / 256.0);
          if (!mute) put(open ? Event::Note : Event::Tie, 0, 0, std::clamp(key, 0, 255), 127), ++notes;
          if (bend && before != current && !drums) put(Event::Glide, before - current, uint32_t(bend)), bendUntil = 0;
          else if (bendUntil > tick || bendHeld) { const uint32_t over = bendHeld ? 4096 : bendUntil - tick; put(Event::Lean, bendStep * over, over); }
          before = current;
          if (sweep) loud = {double(sweepFrom), double(sweepTo), tick, uint32_t(sweepOver)}, put(Event::Volume, sweepFrom), put(Event::Volume, sweepTo, uint32_t(sweepOver));
          sounds = true;
          break;
        }
        switch (op) {
          case 0x80: wait = byte(), rests = released = true, put(Event::Off, 0); break;
          case 0x81: wait = byte(), sounds = true; break;
          case 0x8D: if (byte() == 0) loop = p, loopTick = tick, loopTranspose = transpose; break;
          case 0x90:
            if (!loop) { put(Event::Off, 0); return; }
            if (tick <= loopTick) { bad = true; return; }
            if (loopTo < 0) loopFrom = loopTick, loopTo = tick;
            if (!s) return;
            p = loop, transpose = loopTranspose, loopTick = tick;
            break;
          case 0x91: loop = p, loopTick = tick, loopTranspose = transpose; break;
          case 0x94: transpose = byte() * 12; break;
          case 0x95: transpose += 12; break;
          case 0x96: transpose -= 12; break;
          case 0x98: {
            const int times = byte();
            if (++depth >= int(agains.size())) { bad = true; return; }
            agains[size_t(depth)] = {(times - 1) & 255, transpose, transpose, p, p};
            break;
          }
          case 0x99:
            if (depth < 0) break;
            if (Again& a = agains[size_t(depth)]; a.left) --a.left, a.end = p, p = a.start, a.leaving = transpose, transpose = a.transpose;
            else --depth;
            break;
          case 0x9A:
            if (depth < 0) break;
            if (const Again& a = agains[size_t(depth)]; !a.left) p = a.end, transpose = a.leaving, --depth;
            break;
          case 0x9D: p += 2; break;
          case 0xA0: rate = byte(), speed(); break;
          case 0xA1: rate = std::max(1.0, rate + near()), speed(); break;
          case 0xA2: {
            const int over = byte(), to = byte();
            const double from = rate;
            for (int i = 1; i <= over; ++i) rate = from + (to - from) * i / over, speed(uint32_t(i));
            break;
          }
          case 0xA9: gate = byte(); break;
          case 0xAA: mute = byte() >= 24; break;
          case 0xAC: select(byte()); break;
          case 0xAD: { const int by = byte(); bias = by ? int8_t(bias + by) : 0; break; }
          case 0xAE: drums = d[0x15] != 0; break;
          case 0xAF: drums = false; break;
          case 0xB0: legato = true; break;
          case 0xB1: legato = false; break;
          case 0xB8: put(Event::Depth, byte() * 127 / 128.0), p += 2; break;
          case 0xBA: put(Event::Echo, 1); break;
          case 0xBB: put(Event::Echo, 0); break;
          case 0xC0: select(instrument); break;
          case 0xC1: want.attackWay = byte(), want.holdingWay = byte(), want.releaseWay = byte(), tell(All); break;
          case 0xC2: want.attack = byte(), tell(Rise); break;
          case 0xC3: want.decay = byte(), tell(Fall); break;
          case 0xC4: want.holding = byte(), tell(Hold); break;
          case 0xC5: want.release = ownRelease = byte(), tell(End); break;
          case 0xC6: want.level = byte(), tell(Stand); break;
          case 0xC7: want.decay = byte(), want.level = byte(), tell(Fall | Stand); break;
          case 0xC8: want.attackWay = byte(), tell(Rise); break;
          case 0xC9: want.holdingWay = byte(), tell(Hold); break;
          case 0xCA: want.releaseWay = byte(), tell(End); break;
          case 0xD0: detune = near() * 32; break;
          case 0xD1: detune += near() * 32; break;
          case 0xD2: detune += near() * 8; break;
          case 0xD3: { const int high = byte(); detune += int16_t(high << 8 | byte()); break; }
          case 0xD4: {
            const int over = byte(), by = near();
            if (over && by) bendStep = double(by) / over, bendUntil = tick + uint32_t(over), put(Event::Lean, bendHeld ? bendStep * 4096 : by, bendHeld ? 4096 : uint32_t(over));
            else bendUntil = 0, put(Event::Lean, 0);
            break;
          }
          case 0xD5:
            bendHeld = !bendHeld;
            if (bendUntil > tick) { const uint32_t over = bendHeld ? 4096 : bendUntil - tick; put(Event::Lean, bendStep * over, over); }
            break;
          case 0xD6: bend = byte(); break;
          case 0xDC: bendUntil = 0, bendHeld = false, put(Event::Lean, 0); break;
          case 0xD7: case 0xE3: case 0xEB: {
            const int which = op == 0xD7 ? 0 : op == 0xE3 ? 1 : 2, over = (byte() + 1) & 255;
            if (over) wobbles[which].period = 0x400 / (over * 4), waver(which, 2);
            break;
          }
          case 0xD8: case 0xD9: { const int r = byte(), by = near(); wavers(0, r, by, byte(), op & 1); break; }
          case 0xE4: case 0xE5: { const int r = byte(), by = near(); wavers(1, r, by, byte(), op & 1); break; }
          case 0xEC: case 0xED: { const int r = byte(), by = near(); wavers(2, r, by, byte(), op & 1); break; }
          case 0xDA: case 0xE6: case 0xEE: { const int which = op == 0xDA ? 0 : op == 0xE6 ? 1 : 2; wobbles[which].flags |= 1, waver(which, 0); break; }
          case 0xDB: case 0xE7: case 0xEF: { const int which = op == 0xDB ? 0 : op == 0xE7 ? 1 : 2; wobbles[which].flags &= 0xFE, waver(which, 0); break; }
          case 0xE0: { const int v = byte() & 127; sweep = false, sets(loud, v), put(Event::Volume, v); break; }
          case 0xE1: { const int v = int(loud.at(tick) + near()) & 127; sweep = false, sets(loud, v), put(Event::Volume, v); break; }
          case 0xE2: {
            const int over = byte(), to = std::max(0, near());
            if (over) sweep = false, sets(loud, to, uint32_t(over)), put(Event::Volume, to, uint32_t(over));
            break;
          }
          case 0xF8: sweepFrom = byte(), sweepOver = byte(), sweepTo = byte(), sweep = sweepOver && sweepFrom != sweepTo; break;
          case 0xE8: { const int v = byte() & 127; sets(side, v), put(Event::Pan, v); break; }
          case 0xE9: { const int v = int(side.at(tick) + near()) & 127; sets(side, v), put(Event::Pan, v); break; }
          case 0xEA: {
            // (When it arrives the driver puts down how far it has come, not where: so it sounds in the game.)
            const int over = byte(), to = near(), by = to - int(side.at(tick));
            if (!over || !by) break;
            if (over > 1) put(Event::Pan, side.at(tick) + double(by) * (over - 1) / over, uint32_t(over - 1));
            put(Event::Pan, std::clamp(by, 0, 127), 0, 0, 0, uint32_t(over));
            side = {side.at(tick), double(std::clamp(by, 0, 127)), tick, uint32_t(over)};
            break;
          }
          case 0xF0: {
            chosen = byte() & 3;
            const int how = byte();
            Wobble& w = wobbles[chosen];
            w.shape = how & 15, w.flags = how & 16 ? 0 : 2, w.target = uint8_t(byte()), w.period = 0x400, w.delay = 0;
            waver(chosen, 0);
            break;
          }
          case 0xF1: {
            const int r = byte(), high = near(), low = byte();
            Wobble& w = wobbles[chosen];
            w.rate = r * r / 64 + r, w.step = stride(int64_t(high) * (1 << 24) + low * (1 << 16), w.rate, w.shape);
            waver(chosen, 0);
            break;
          }
          case 0xF2: {
            const int after = byte(), over = (byte() + 1) & 255;
            if (over) wobbles[chosen].delay = after * 4, wobbles[chosen].period = 0x400 / (over * 4), waver(chosen, 2);
            break;
          }
          case 0xF6: { const int which = byte() & 3; wobbles[which].flags |= 1, waver(which, 3); break; }
          case 0xF7: { const int which = byte() & 3; wobbles[which].flags &= 0xFE, waver(which, 0); break; }
          case 0xF5: break;
          case 0xFC: choose(byte()), select(byte()); break;
          case 0xFD: if (const int t = byte()) tempo = t, speed(); break;
          case 0xFE: choose(byte()); break;
          default: if (const int more = kSmdsBytes[op - 0x80]) p += size_t(more - 1); break;
        }
        if (bad) return;
        if (rests || sounds) break;
      }
      // What comes next says whether the note is let go: not before a tie, nor while the notes hang together.
      bool hold = legato, next = false;
      {
        size_t q = p;
        int deep = depth;
        for (int steps = 0; steps < 2000 && q < d.size(); ++steps) {
          const int op = d[q];
          if (op < 0x80) { next = true; break; }
          if (op == 0x90) { if (!loop) break; q = loop; continue; }
          if (op == 0x81) { hold = true; break; }
          if (op == 0x80 || op == 0xB0 || op == 0xB1) { hold = false; break; }
          if (op == 0x99 && deep >= 0) {
            if (agains[size_t(deep)].left) { q = agains[size_t(deep)].start; continue; }
            --deep;
          }
          if (op == 0x9A && deep >= 0 && !agains[size_t(deep)].left) { q = agains[size_t(deep)].end, --deep; continue; }
          q += std::max<size_t>(1, kSmdsBytes[op - 0x80]);
        }
      }
      int length = bias + wait;
      if (length <= 0) bias = int8_t(bias + wait), length += wait;
      length = std::max(length, 0);
      int off = -1;
      if (!rests && !hold && length > 0) {
        off = gate == 16 ? length : gate == 15 ? std::max(1, length - 1) : std::max(1, length * gate >> 4);
        if (off > length) off = -1;
      }
      released = rests || off >= 0;
      if (off >= 0 && off < length - 1) put(Event::Off, 0, 0, 0, 0, uint32_t(off));
      if (next && length >= 2) want.release = 6, tell(End, uint32_t(length - 1));  // (it makes room for the next one)
      if (off >= 0 && off >= length - 1) put(Event::Off, 0, 0, 0, 0, uint32_t(off));
      tick += uint32_t(std::max(length, 1));
    }
  }
};

} // namespace

int64_t smdsSize(const std::vector<uint8_t>& d) {
  if (d.size() < 0x24 || std::memcmp(d.data(), "smds", 4) != 0) return 0;
  const uint32_t size = u32(d, 8);
  const int version = u16(d, 12), tracks = d[0x14];
  if ((version != 0x100 && version != 0x101) || tracks < 1 || tracks > 32 || size < 0x24u + tracks * 2u || size > 0x20000) return 0;
  for (int i = 0; i < tracks; ++i) if (u16(d, 0x22 + size_t(i) * 2) >= size) return 0;
  return size;
}

std::string smdsTitle(const std::vector<uint8_t>& d) {
  std::string title;
  for (size_t at = u16(d, 0x1E), to = u16(d, 0x20); at < to && at < d.size() && d[at] >= 32 && d[at] < 127; ++at) title += char(d[at]);
  return title;
}

bool wdsHead(const std::vector<uint8_t>& d, int& key, int64_t& size) {
  if (d.size() < 0x30 || (std::memcmp(d.data(), "wds ", 4) != 0 && std::memcmp(d.data(), "dwds", 4) != 0)) return false;
  const uint32_t head = u32(d, 0x10), body = u32(d, 0x14);
  if (head < 0x40 || head > 0x8000 || (head & 15) || body < 16 || body > 0x80000 || u32(d, 0x18) != head) return false;
  key = u16(d, 0x20), size = int64_t(head) + body;
  return true;
}

std::vector<int> smdsBanks(const std::vector<uint8_t>& d) {
  std::vector<int> keys{u16(d, 0x16)};
  for (int i = 0; i < d[0x14]; ++i) {
    for (size_t p = u16(d, 0x22 + size_t(i) * 2); p >= 0x24 && p + 1 < d.size();) {
      const int op = d[p];
      if (op == 0x90) break;
      if (op < 0x80) { p += d[p + 1] % 19 ? 2 : 3; continue; }
      if ((op == 0xFC || op == 0xFE) && std::find(keys.begin(), keys.end(), d[p + 1]) == keys.end()) keys.push_back(d[p + 1]);
      p += op == 0x9D ? 3 : op == 0xF5 ? 1 : std::max<size_t>(1, kSmdsBytes[op - 0x80]);
    }
  }
  return keys;
}

std::shared_ptr<Ps2Score> smdsScore(const std::vector<uint8_t>& d, const std::vector<std::vector<uint8_t>>& files) {
  if (!smdsSize(d)) return nullptr;
  auto score = std::make_shared<Ps2Score>();
  Ps2Score& s = *score;
  s.channels = d[0x14], s.division = 48, s.law = 'x', s.chip = 44100;
  s.echoKind = d[0x1A] <= 6 ? d[0x1A] : 0, s.echoDepth = std::min(127, d[0x1B] * 127 / 128);
  std::vector<SmdsBank> banks;
  for (const auto& f : files) {
    SmdsBank bank;
    int64_t size = 0;
    if (!wdsHead(f, bank.key, size) || int64_t(f.size()) < size) continue;
    const bool old = f[0] == 'd';
    const size_t head = u32(f, 0x10);
    const uint32_t begin = uint32_t(s.body.size());
    s.body.insert(s.body.end(), f.begin() + std::ptrdiff_t(head), f.begin() + std::ptrdiff_t(size));
    s.body.resize((s.body.size() + 15) / 16 * 16);
    bank.first = s.instruments.size();
    for (size_t at = 0x30; at + 16 <= head; at += 16) {
      SmdsTone t;
      const uint32_t start = u32(f, at) * (old ? 1 : 8), loop = u16(f, at + 4) * (old ? 1u : 8u);
      t.sound = begin + start, t.loop = loop, t.note = int16_t(u16(f, at + 6));
      const uint8_t* b = &f[at + 8];
      if (old) t.attack = b[0], t.decay = b[1], t.holding = b[2], t.release = b[3], t.level = b[4], t.attackWay = b[5], t.holdingWay = b[6], t.releaseWay = b[7];
      else t.attack = b[0], t.decay = b[1] & 15, t.level = b[1] >> 4, t.holding = b[2], t.release = b[3], t.attackWay = b[4] & 7, t.holdingWay = b[4] >> 4 & 7, t.releaseWay = b[5] & 7;
      bank.tones.push_back(t);
      std::vector<Tone> tones;
      if (start + 16 <= size - int64_t(head)) {
        Tone own;
        own.sound = t.sound, own.root = 60 + 12 * std::log2(48000 / 44100.0), own.keyHigh = 255, own.strengthLow = 0;
        tones.push_back(own);
        if (loop && start + loop + 16 <= size - int64_t(head)) s.loops.emplace(t.sound, loop);
      }
      s.instruments.push_back(std::move(tones));
    }
    banks.push_back(std::move(bank));
  }
  if (banks.empty()) return nullptr;
  int64_t loop = 0, from = 0, end = 0;
  int notes = 0, wrong = 0, tracks = 0;
  for (int i = 0; i < s.channels; ++i) {
    const size_t at = u16(d, 0x22 + size_t(i) * 2);
    if (!at) continue;
    SmdsTrack t{d, nullptr, banks, i, at, 192 * 60 * 30};
    t.run();
    ++tracks, wrong += t.bad, notes += t.notes;
    if (t.loopTo > t.loopFrom && t.loopFrom >= 0) loop = std::max(loop, t.loopTo - t.loopFrom), from = std::max(from, t.loopFrom);
    else end = std::max<int64_t>(end, t.tick);
  }
  if (notes < 4 || wrong * 3 > tracks) return nullptr;
  if (loop > 0) from = std::max(from, std::min(end, from + loop));
  const int64_t stop = loop > 0 ? from + loop : end;
  {
    Event e;
    e.kind = Event::Tempo, e.value = 102 * 256 / 65536.0 * 240 / 48 * 60;
    s.events.push_back(e);
  }
  for (int i = 0; i < s.channels; ++i) {
    const size_t at = u16(d, 0x22 + size_t(i) * 2);
    if (at) SmdsTrack{d, &s, banks, i, at, stop}.run();
  }
  s.end = stop;
  if (loop > 0) {
    std::erase_if(s.events, [&](const Event& e) { return int64_t(e.tick) >= stop; });
    s.loopStart = from, s.loopEnd = stop;
  }
  s.finish();
  return score;
}
