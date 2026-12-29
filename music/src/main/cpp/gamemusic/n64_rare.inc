// Conker's Bad Fur Day (included in n64_music.cpp): its songs are Nintendo's own ("S1", open), but the instruments have no
// bank round them. Each is a small file, places counted from its own start: the instrument, its sounds, keys, envelopes,
// samples' records, loops and books; the next at the next eighth byte. The first is program 1; control 32 chooses the
// second bank, the programs from 128 on.

// How long the instrument at `p` is with all that belongs to it; 0: none.
size_t lonelyInstrument(const uint8_t* p, size_t left) {
  if (left < 0x60 || p[0] > 127 || p[1] > 127 || be32(p + 4) || be32(p + 8)) return 0;
  const size_t count = size_t(u16(p + 14)), head = 16 + count * 4;
  if (count < 1 || count > 128 || head + 16 > left || be32(p + 16) < head || be32(p + 16) >= head + 8) return 0;
  size_t end = head;
  for (size_t i = 0; i < count; ++i) {
    const uint32_t s = be32(p + 16 + i * 4);
    if (s < head || size_t(s) + 16 > left) return 0;
    const uint32_t envelope = be32(p + s), keys = be32(p + s + 4), wave = be32(p + s + 8);
    if (!envelope || !keys || !wave || size_t(std::max({envelope, keys, wave})) + 20 > left) return 0;
    const uint32_t loop = be32(p + wave + 12), book = be32(p + wave + 16);
    if (p[wave + 8] > 1 || size_t(std::max(loop, book)) + 48 > left) return 0;
    end = std::max<size_t>({end, size_t(s) + 16, size_t(envelope) + 16, size_t(keys) + 8, size_t(wave) + 20, loop ? size_t(loop) + 44 : 0});
    if (p[wave + 8] == 0) {
      const uint32_t predictors = be32(p + book + 4);
      if (be32(p + book) != 2 || predictors < 1 || predictors > 8) return 0;
      end = std::max<size_t>(end, size_t(book) + 8 + predictors * 32);
    }
  }
  return end <= left ? end : 0;
}

// All of them as one bank; `after` gets the place behind the last, where the samples begin. False: no such row of them.
bool lonelyBank(const N64Rom& rom, Bank& bank, size_t& after) {
  const uint8_t* d = rom.at(0);
  const size_t size = rom.size();
  std::vector<std::pair<size_t, size_t>> row, best;
  size_t from = 0;
  for (size_t o = 0x1000; o + 0x80 < size;) {
    if (!(o & 0xFFFFF) && scanStopped()) return false;
    const size_t length = d[o + 7] || d[o + 11] || !d[o + 15] ? 0 : lonelyInstrument(d + o, std::min<size_t>(size - o, 1 << 20));
    if (!length) { o += 4; continue; }
    if (!row.empty() && o - from >= 32) { if (row.size() > best.size()) best = row; row.clear(); }
    row.emplace_back(o, length);
    from = o + length;
    o = (from + 3) & ~size_t(3);
  }
  if (row.size() > best.size()) best = row;
  if (best.size() < 40 || best.size() > 255) return false;
  // One file of them, its places counted from its own start.
  std::vector<uint8_t> file(16, 0);
  auto put = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) file[at + size_t(i)] = uint8_t(v >> (24 - i * 8)); };
  const size_t count = best.size() + 1;
  file.resize((16 + 12 + count * 4 + 15) & ~size_t(15), 0);
  file[16] = uint8_t(count >> 8), file[17] = uint8_t(count);
  put(20, 22050);  // (its looped samples are in tune at that rate)
  for (size_t i = 0; i < best.size(); ++i) {
    const auto [o, length] = best[i];
    const uint32_t at = uint32_t(file.size());
    file.insert(file.end(), d + o, d + o + length);
    file.resize((file.size() + 15) & ~size_t(15), 0);
    put(16 + 12 + (i + 1) * 4, at);
    std::set<uint32_t> done;
    auto move = [&](uint32_t place) {  // (a place shared by two sounds is moved once)
      if (const uint32_t v = be32(file.data() + at + place); v && done.insert(place).second) put(at + place, v + at);
    };
    for (int k = 0, n = u16(d + o + 14); k < n; ++k) {
      const uint32_t s = be32(d + o + 16 + k * 4), wave = be32(d + o + s + 8);
      move(uint32_t(16 + k * 4)), move(s), move(s + 4), move(s + 8), move(wave + 12), move(wave + 16);
    }
  }
  after = best.back().first + best.back().second;
  if (!readBank(rom, 0, 16, bank, &file)) return false;
  bank.where = best.front().first;
  return true;
}

// Control 32 and the program together say which instrument.
void lonelyPrograms(Sequence& q) {
  for (auto& track : q.tracks) {
    std::array<int, 16> high{}, program{};
    program.fill(-1);
    for (Event& e : track) {
      const size_t c = e.channel & 15;
      if (e.kind == Event::Program) program[c] = e.a, e.a = uint8_t(std::min(255, e.a + high[c] * 128));
      else if (e.kind == Event::Control && e.a == 32) {
        high[c] = e.b & 1;
        if (program[c] >= 0) e.kind = Event::Program, e.a = uint8_t(program[c] + high[c] * 128), e.b = 0;
      }
    }
  }
}
