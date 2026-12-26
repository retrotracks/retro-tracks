// Packed parts of a cartridge that hold the developer kit's songs or sample tables (included in n64_music.cpp). They are
// unpacked behind the cartridge's own bytes, and the songs are then found as in a game that packs nothing.
//
//   deflate   Gex 64, Gex 3, Charlie Blast's Territory: a bare deflate stream (also Mission: Impossible, Worms Armageddon)
//   RNC       A Bug's Life: Rob Northen's packer, both methods, "RNC" and the method in front
//   LZSS      Mega Man 64, Rockman Dash: how long it is, then Okumura's LZSS (a window of 4 KB filled with zeros)
//   MIO0, Yay0, Yaz0   Nintendo's own three

struct RncBits {
  const uint8_t* s;
  size_t n, p = 0;
  uint32_t buffer = 0;
  int left = 0;
  bool out = false;  // read past the end
  // (The last bits may be asked for a word at a time, past the end.)
  int byte() { if (p < n) return s[p++]; out = out || ++p > n + 8; return 0; }
  int high() {  // method 2: a byte at a time, the highest bit first
    if (!left) buffer = uint32_t(byte()), left = 8;
    return int(buffer >> --left & 1);
  }
  uint32_t low(int count) {  // method 1: 16 bits at a time, the lowest bit first
    uint32_t v = 0;
    for (int i = 0; i < count; ++i) {
      if (!left) { buffer = uint32_t(byte()); buffer |= uint32_t(byte()) << 8; left = 16; }
      v |= (buffer & 1) << i, buffer >>= 1, --left;
    }
    return v;
  }
};

struct RncTable {
  int count = 0;
  uint8_t length[32] = {};
  uint16_t code[32] = {};
  void read(RncBits& b) {
    count = int(b.low(5));
    for (int i = 0; i < count; ++i) length[i] = uint8_t(b.low(4));
    uint32_t next = 0;
    for (int l = 1; l <= 16; ++l, next <<= 1) for (int i = 0; i < count; ++i) if (length[i] == l) {
      uint32_t turned = 0;
      for (int k = 0; k < l; ++k) turned |= (next >> k & 1) << (l - 1 - k);
      code[i] = uint16_t(turned), ++next;
    }
  }
  uint32_t symbol(RncBits& b) const {
    uint32_t v = 0;
    for (int l = 1; l <= 16; ++l) {
      v |= b.low(1) << (l - 1);
      for (int i = 0; i < count; ++i) if (length[i] == l && code[i] == v) return i < 2 ? uint32_t(i) : 1u << (i - 1) | b.low(i - 1);
      if (b.out) return 0;
    }
    b.out = true;
    return 0;
  }
};

// `end` gets the place after it. Empty when it is no such file, or damaged.
std::vector<uint8_t> rncUnpack(const uint8_t* d, size_t available, size_t& end) {
  std::vector<uint8_t> out;
  if (available < 20 || std::memcmp(d, "RNC", 3) || (d[3] != 1 && d[3] != 2)) return out;
  const uint32_t whole = be32(d + 4), packed = be32(d + 8);
  if (!whole || whole > (8u << 20) || !packed || packed > available - 18) return out;
  end = 18 + packed;
  RncBits b{d + 18, packed};
  out.reserve(whole);
  auto copy = [&](size_t back, size_t n) {
    if (!back || back > out.size()) return false;
    for (size_t k = 0; k < n && out.size() < whole; ++k) out.push_back(out[out.size() - back]);
    return true;
  };
  if (d[3] == 1) {
    b.low(2);
    while (out.size() < whole && !b.out) {
      RncTable raw, distance, length;
      raw.read(b), distance.read(b), length.read(b);
      const int count = int(b.low(16));
      for (int k = 0; k < count && !b.out; ++k) {
        for (uint32_t n = raw.symbol(b); n && !b.out && out.size() < whole; --n) out.push_back(uint8_t(b.byte()));
        if (k == count - 1) break;
        const size_t back = distance.symbol(b) + 1, n = length.symbol(b) + 2;
        if (!copy(back, n)) return {};
      }
      if (!count) break;
    }
  } else {
    auto backTo = [&]() -> size_t {
      size_t o = 0;
      if (b.high()) {
        o = size_t(b.high());
        if (b.high()) {
          o = (o << 1 | size_t(b.high())) | 4;
          if (!b.high()) o = o << 1 | size_t(b.high());
        } else if (!o) {
          o = 2 + size_t(b.high());
        }
      }
      return (o << 8 | size_t(b.byte())) + 1;
    };
    b.high(), b.high();
    while (out.size() < whole && !b.out) {
      if (!b.high()) { out.push_back(uint8_t(b.byte())); continue; }
      size_t back, n;
      if (!b.high()) {
        n = 4 + size_t(b.high());
        if (b.high()) n = ((n - 1) << 1) + size_t(b.high());
        if (n == 9) {
          size_t many = 0;
          for (int i = 0; i < 4; ++i) many = many << 1 | size_t(b.high());
          for (many = (many + 3) * 4; many && out.size() < whole; --many) out.push_back(uint8_t(b.byte()));
          continue;
        }
        back = backTo();
      } else if (!b.high()) {
        n = 2, back = size_t(b.byte()) + 1;
      } else if (!b.high()) {
        n = 3, back = backTo();
      } else {
        n = size_t(b.byte()) + 8;
        if (n == 8) { if (!b.high()) break; continue; }
        back = backTo();
      }
      if (!copy(back, n)) return {};
    }
  }
  if (b.out || out.size() != whole) return {};
  return out;
}

// Okumura's LZSS, `whole` bytes of it.
std::vector<uint8_t> lzssUnpack(const uint8_t* d, size_t available, size_t whole, size_t& end) {
  std::vector<uint8_t> out;
  std::array<uint8_t, 4096> ring{};
  size_t r = 0xFEE, p = 0;
  unsigned flags = 0;
  while (out.size() < whole) {
    if (!((flags >>= 1) & 0x100)) {
      if (p >= available) return {};
      flags = d[p++] | 0xFF00u;
    }
    if (flags & 1) {
      if (p >= available) return {};
      out.push_back(ring[r] = d[p++]), r = (r + 1) & 4095;
      continue;
    }
    if (p + 2 > available) return {};
    const size_t from = d[p] | size_t(d[p + 1] & 0xF0) << 4, n = size_t(d[p + 1] & 15) + 3;
    p += 2;
    for (size_t k = 0; k < n && out.size() < whole; ++k) out.push_back(ring[r] = ring[(from + k) & 4095]), r = (r + 1) & 4095;
  }
  end = p;
  return out;
}

// MIO0 and Yay0: bits, copies and bytes in three streams of their own.
std::vector<uint8_t> threeStreams(const uint8_t* d, size_t available, size_t& end) {
  const bool mio = !std::memcmp(d, "MIO0", 4);
  if (available < 32 || (!mio && std::memcmp(d, "Yay0", 4))) return {};
  const size_t whole = be32(d + 4);
  size_t bits = 16, copies = be32(d + 8), bytes = be32(d + 12);
  if (!whole || whole > (8u << 20) || copies < 16 || bytes < copies || bytes >= available) return {};
  std::vector<uint8_t> out;
  out.reserve(whole);
  uint32_t word = 0;
  int left = 0;
  while (out.size() < whole) {
    if (!left) {
      if (bits + 4 > available) return {};
      word = be32(d + bits), bits += 4, left = 32;
    }
    if (word >> --left & 1) {
      if (bytes >= available) return {};
      out.push_back(d[bytes++]);
      continue;
    }
    if (copies + 2 > available) return {};
    const unsigned v = u16(d + copies);
    copies += 2;
    size_t n = v >> 12;
    const size_t back = (v & 0xFFF) + 1;
    if (mio) n += 3;
    else if (n) n += 2;
    else { if (bytes >= available) return {}; n = size_t(d[bytes++]) + 18; }
    if (back > out.size()) return {};
    for (size_t k = 0; k < n && out.size() < whole; ++k) out.push_back(out[out.size() - back]);
  }
  end = std::max({bits, copies, bytes});
  return out;
}

// Does a song of the developer kit's library start here (libmus())?
bool musHead(const uint8_t* h, size_t available) {
  if (available < 0x28) return false;
  const uint32_t a = be32(h);
  auto place = [&](int at, uint32_t least) { const uint32_t v = be32(h + at); return v >= least && v < 0x100000 && v < available; };
  if (a == 0x215) {
    bool fits = be32(h + 4) >= 1 && be32(h + 4) <= 32 && be32(h + 8) < 2048;
    for (int k = 0x0C; k < 0x28 && fits; k += 4) fits = place(k, 0x18);
    return fits;
  }
  return a >= 1 && a <= 32 && be32(h + 4) == 0x18 && be32(h + 8) == 0x18 + 4 * a && be32(h + 12) == 0x18 + 8 * a && place(16, 0x18 + 12 * a) && place(20, 0x18 + 12 * a);
}

// Something of the library's in an unpacked file, or of Nintendo's standard ones: a bank of instruments, songs?
bool musInside(const std::vector<uint8_t>& x) {
  if (compactHead(x) || !std::memcmp(x.data(), "MThd", 4)) return true;
  for (size_t o = 0; o + 0x20 <= x.size(); o += 2) {
    if (x[o + 1] != '1' || x[o + 2] || !x[o + 3]) continue;
    const uint32_t first = be32(x.data() + o + 4);
    if (x[o] == 'B' && x[o + 3] <= 64 && first >= 8 && !(first & 1) && o + first + 12 <= x.size()) {
      if (const uint32_t rate = be32(x.data() + o + first + 4); rate >= 8000 && rate <= 48000) return true;
    }
    if (x[o] == 'S' && first >= 12 && first < 0x2000 && o + first + 0x44 <= x.size() && be32(x.data() + o + 8) >= 0x44 && be32(x.data() + o + 8) < (1u << 20) && !(x.data()[o + first])) return true;
  }
  for (size_t o = 0; o + 0x28 <= x.size(); o += 4) {
    if (x[o] == 'N' && (!std::memcmp(x.data() + o, "N64 PtrTables", 13) || !std::memcmp(x.data() + o, "N64 WaveTables", 14))) return true;
    if (!x[o] && !x[o + 1] && musHead(x.data() + o, x.size() - o)) return true;
  }
  return false;
}

// Unpacks what holds songs or tables behind the cartridge. False: nothing of the kind was found.
bool unpackAhead(N64Rom& rom) {
  const size_t size = rom.size();
  std::vector<std::pair<N64Rom::Unpacked, std::vector<uint8_t>>> found;
  std::set<std::string> ways;
  auto keep = [&](const char* way, size_t from, size_t to, std::vector<uint8_t> x) {
    if (x.size() < 0x40 || !musInside(x)) return false;
    ways.insert(way);
    found.push_back({N64Rom::Unpacked{0, x.size(), from, to}, std::move(x)});
    return true;
  };
  const uint8_t* d = rom.at(0);
  size_t total = 0;
  z_stream z{};
  if (inflateInit2(&z, -15) != Z_OK) return false;
  for (size_t o = 0x1000; o + 0x40 <= size && total < (96u << 20); o += 2) {
    if (!(o & 0xFFFFF) && scanStopped()) break;
    size_t end = 0;
    if (d[o] == 'R' && d[o + 1] == 'N' && d[o + 2] == 'C') {
      auto x = rncUnpack(d + o, size - o, end);
      total += x.size();
      if (!x.empty()) keep("rnc", o, o + end, std::move(x));
      continue;
    }
    if ((d[o] == 'M' || d[o] == 'Y') && d[o + 3] == '0') {
      auto x = !std::memcmp(d + o, "Yaz0", 4) ? yaz0(d + o, size - o) : threeStreams(d + o, size - o, end);
      if (!end) end = std::min(size - o, x.size());
      total += x.size();
      if (!x.empty()) keep("nintendo", o, o + end, std::move(x));
      continue;
    }
    // gzip, and Rare's "11 72" / "11 73" (sometimes a length, then deflate).
    if ((d[o] == 0x1F && d[o + 1] == 0x8B && d[o + 2] == 8 && !(d[o + 3] & 0xE0)) || (d[o] == 0x11 && (d[o + 1] == 0x72 || d[o + 1] == 0x73))) {
      size_t at = o + 10;
      if (d[o] == 0x1F && (d[o + 3] & 4)) at += 2 + size_t(d[at] | d[at + 1] << 8);
      for (int text = 8; d[o] == 0x1F && text <= 16; text <<= 1) if (d[o + 3] & text) { while (at < size && d[at]) ++at; ++at; }
      for (size_t from : d[o] == 0x1F ? std::initializer_list<size_t>{at} : std::initializer_list<size_t>{o + 2, o + 5, o + 6}) {
        if (from + 0x40 > size) continue;
        auto x = inflated(d + from, size - from, 8 << 20);
        total += x.size();
        if (x.size() >= 0x44 && keep("deflate", o, std::min(size, o + x.size()), std::move(x))) break;
      }
      continue;
    }
    // How long it is, a byte of flags, and the first bytes of a table or a song.
    if (!(o & 3) && !d[o] && (d[o + 4] & 0x0F) == 0x0F && ((d[o + 5] == 'N' && !std::memcmp(d + o + 5, "N64 PtrT", 8)) || (!d[o + 5] && !d[o + 6] && d[o + 7] == 2 && d[o + 8] == 0x15))) {
      const uint32_t whole = be32(d + o);
      if (whole >= 0x40 && whole < (1u << 20)) {
        auto x = lzssUnpack(d + o + 4, size - o - 4, whole, end);
        keep("lzss", o, o + 4 + end, std::move(x));
      }
      continue;
    }
    // A deflate stream, its first block with codes of its own.
    if (!(o & 3) && (d[o] & 6) == 4) {
      uint8_t first[64];
      inflateReset(&z);
      z.next_in = const_cast<uint8_t*>(d + o), z.avail_in = uInt(std::min<size_t>(size - o, 1024));
      z.next_out = first, z.avail_out = sizeof first;
      const int status = inflate(&z, Z_SYNC_FLUSH);
      const bool sane = (status == Z_OK || status == Z_BUF_ERROR || status == Z_STREAM_END) && z.total_out == sizeof first;
      if (!sane) continue;
      auto x = inflated(d + o, size - o, 4 << 20);
      total += x.size();
      if (x.size() >= 0x100) keep("deflate", o, std::min(size, o + x.size()), std::move(x));
    }
  }
  inflateEnd(&z);
  if (std::getenv("N64DEBUG")) for (auto& [u, x] : found) std::fprintf(stderr, "unpacked %zx-%zx: %zx\n", u.from, u.to, x.size());
  if (found.empty()) return false;
  for (auto& [u, x] : found) {
    rom.image.resize((rom.image.size() + 15) & ~size_t(15));
    u.at = rom.image.size();
    rom.image.insert(rom.image.end(), x.begin(), x.end());
    rom.unpacked.push_back(u);
  }
  rom.image.resize(rom.image.size() + 0x40);
  for (const std::string& w : ways) rom.packing += "+" + w;
  return true;
}
