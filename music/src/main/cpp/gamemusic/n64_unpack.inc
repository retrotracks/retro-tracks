// Packed parts of a cartridge that hold the developer kit's songs or sample tables (included in n64_music.cpp). They are
// unpacked behind the cartridge's own bytes, and the songs are then found as in a game that packs nothing.
//
//   deflate   Gex 64, Gex 3, Charlie Blast's Territory: a bare deflate stream (also Mission: Impossible, Worms Armageddon)
//   RNC       A Bug's Life: Rob Northen's packer, both methods, "RNC" and the method in front
//   LZSS      Mega Man 64, Rockman Dash, WCW/nWo Revenge: how long it is, then Okumura's LZSS (a window of 4 KB filled with zeros)
//   MIO0, Yay0, Yaz0   Nintendo's own three
//   Racdym    Snowboard Kids: how long it is, 0 or 1, how often each byte stands in it, and the bytes by a Huffman tree (1:
//             the tree's bytes are those of a small LZ)
//   words     Snowboard Kids 2: words of two bytes, a byte as it is or (top half-byte 1 to 15) so many from so far back
//   Camelot   Mario Tennis: 1 and how long it is, then bits (highest first): a byte as it is, or so many from so far back
//   LZHUF     Hexen: how long it is, then Yoshizaki's LZHUF, copies of up to 128 bytes, each byte's lowest bit first
//   Vigilante "LZSS" and how long it is: a window of 2 KB, places counted from its start
//   DIET      Titus's games (Roadsters, Superman, Automobili Lamborghini), as their DOS games: see diet.h
//   Demas     Quake II, as Doom 64: William Demas's LZ with a Huffman tree that changes as it goes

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

// (Edge of Reality, for Tony Hawk's games and Spider-Man, wrote "ERZ" there, and pages of 8 or 16 KB.)
bool rncMark(const uint8_t* d) { return (d[0] == 'R' && d[1] == 'N' && (d[2] == 'C' || d[2] == 'X')) || (d[0] == 'E' && d[1] == 'R' && d[2] == 'Z'); }

// `end` gets the place after it. Empty when it is no such file, or damaged.
std::vector<uint8_t> rncUnpack(const uint8_t* d, size_t available, size_t& end) {
  std::vector<uint8_t> out;
  if (available < 20 || !rncMark(d) || (d[3] != 1 && d[3] != 2)) return out;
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

// Racdym's packer, the first `want` bytes of it.
std::vector<uint8_t> racdymUnpack(const uint8_t* d, size_t available, size_t want, size_t& end) {
  if (available < 0x40) return {};
  const uint32_t whole = be32(d);
  if (whole < 16 || whole > (4u << 20) || d[4] > 1) return {};
  struct Node { int weight = 0, left = -1, right = -1, byte = -1; };
  std::vector<Node> nodes;
  std::vector<int> row;  // heaviest first; of equal ones the older first
  auto put = [&](int n) {
    size_t i = 0;
    while (i < row.size() && nodes[size_t(row[i])].weight >= nodes[size_t(n)].weight) ++i;
    row.insert(row.begin() + std::ptrdiff_t(i), n);
  };
  size_t p = 5;
  int from = d[p];
  for (int part = 0;; ++part) {
    ++p;
    if (part && !from) break;
    if (part > 128 || p + 260 > available) return {};
    const int to = d[p++];
    for (int b = from; b <= to; ++b) {
      if (nodes.size() >= 256) return {};
      nodes.push_back({d[p++], -1, -1, b});
      put(int(nodes.size()) - 1);
    }
    from = d[p];
  }
  if (nodes.size() < 2) return {};
  while (row.size() > 1) {
    const int right = row.back();
    row.pop_back();
    const int left = row.back();
    row.pop_back();
    nodes.push_back({nodes[size_t(right)].weight + nodes[size_t(left)].weight, left, right, -1});
    put(int(nodes.size()) - 1);
  }
  int bit = 0;
  bool good = true;
  auto next = [&]() {
    int n = int(nodes.size()) - 1;
    while (nodes[size_t(n)].byte < 0) {
      if (bit == 8) ++p, bit = 0;
      if (p >= available) { good = false; return 0; }
      n = d[p] & (128 >> bit) ? nodes[size_t(n)].right : nodes[size_t(n)].left;
      ++bit;
    }
    return nodes[size_t(n)].byte;
  };
  want = std::min<size_t>(want, whole);
  std::vector<uint8_t> out;
  out.reserve(want + 16);
  while (good && out.size() < want) {
    if (!d[4]) { out.push_back(uint8_t(next())); continue; }
    const int a = next(), b = next();
    if (!a) { out.push_back(uint8_t(b)); continue; }
    const size_t back = size_t(a << 8 | b) & 0xFFF;
    if (!back || back > out.size()) return {};
    for (int i = 0; i < a >> 4; ++i) out.push_back(out[out.size() - back]);
  }
  if (!good) return {};
  out.resize(want);
  end = p + 1;
  return out;
}

// Snowboard Kids 2's, as far as it makes sense and at most `want` bytes.
std::vector<uint8_t> wordsUnpack(const uint8_t* d, size_t available, size_t want, size_t& end) {
  std::vector<uint8_t> out;
  size_t p = 0;
  while (out.size() < want && p + 2 <= available) {
    const int w = u16(d + p), n = w >> 12;
    const size_t back = size_t(w & 0xFFF);
    if (!n) { if (w > 255) break; out.push_back(uint8_t(w)); }
    else {
      if (!back || back > out.size()) break;
      for (int i = 0; i < n; ++i) out.push_back(out[out.size() - back]);
    }
    p += 2;
  }
  end = p;
  return out;
}

// Camelot's, at most `want` bytes.
std::vector<uint8_t> camelotUnpack(const uint8_t* d, size_t available, size_t want, size_t& end) {
  if (available < 16 || d[0] != 1) return {};
  const size_t whole = be32(d) & 0xFFFFFF;
  std::vector<uint8_t> out;
  size_t p = 4;
  for (bool on = true; on && out.size() < want;) {
    if (p + 32 > available) return {};
    const int bits = d[p++];
    for (int i = 0; i < 8 && on; ++i) {
      if (!(bits & (128 >> i))) { out.push_back(d[p++]); continue; }
      const size_t back = size_t(d[p] & 0xF0) << 4 | d[p + 1];
      int n = (d[p] & 15) + 1;
      p += 2;
      if (!back) { on = false; break; }
      if (n == 1) n = d[p++] + 17;
      if (back > out.size()) return {};
      for (int k = 0; k < n; ++k) out.push_back(out[out.size() - back]);
    }
  }
  if (want > whole && out.size() != whole) return {};
  end = p;
  return out;
}

// Hexen's: the tree of the old LHarc, for 382 codes.
std::vector<uint8_t> hexenUnpack(const uint8_t* d, size_t available, size_t want, size_t& end) {
  constexpr int kCodes = 382, kNodes = kCodes * 2 - 1, kRoot = kNodes - 1;
  if (available < 16) return {};
  const uint32_t whole = be32(d);
  if (whole < 16 || whole > (4u << 20)) return {};
  std::vector<int> often(kNodes + 1), up(kNodes + kCodes), down(kNodes);
  for (int i = 0; i < kCodes; ++i) often[size_t(i)] = 1, down[size_t(i)] = i + kNodes, up[size_t(i + kNodes)] = i;
  for (int i = 0, j = kCodes; j <= kRoot; i += 2, ++j) often[size_t(j)] = often[size_t(i)] + often[size_t(i + 1)], down[size_t(j)] = i, up[size_t(i)] = up[size_t(i + 1)] = j;
  often[kNodes] = 0xFFFF;
  // The high six bits of how far back: by the first byte read (lowest bit first), and how many bits of it they took.
  static const auto places = [] {
    std::array<std::array<uint8_t, 2>, 256> t{};
    int at = 0, code = 0;
    for (const auto& [length, count] : {std::pair(3, 1), std::pair(4, 3), std::pair(5, 8), std::pair(6, 12), std::pair(7, 24), std::pair(8, 16)})
      for (int i = 0; i < count; ++i, ++code) for (int k = 0; k < 1 << (8 - length); ++k, ++at) t[size_t(at)] = {uint8_t(code), uint8_t(length)};
    return t;
  }();
  size_t bit = 32;
  auto bits = [&](int n) {
    int v = 0;
    for (int i = 0; i < n; ++i, ++bit) if (bit / 8 < available) v |= (d[bit / 8] >> (bit % 8) & 1) << i;
    return v;
  };
  want = std::min<size_t>(want, whole);
  std::vector<uint8_t> out;
  out.reserve(want + 128);
  while (out.size() < want) {
    int c = down[kRoot];
    while (c < kNodes) c = down[size_t(c + bits(1))];
    if (bit / 8 >= available) return {};
    if (often[kRoot] == 0x8000) {
      int n = 0;
      for (int i = 0; i < kNodes; ++i) if (down[size_t(i)] >= kNodes) often[size_t(n)] = (often[size_t(i)] + 1) / 2, down[size_t(n++)] = down[size_t(i)];
      for (int i = 0, j = kCodes; j < kNodes; i += 2, ++j) {
        const int f = often[size_t(i)] + often[size_t(i + 1)];
        int k = j;
        while (k > 0 && f < often[size_t(k - 1)]) often[size_t(k)] = often[size_t(k - 1)], down[size_t(k)] = down[size_t(k - 1)], --k;
        often[size_t(k)] = f, down[size_t(k)] = i;
      }
      for (int i = 0; i < kNodes; ++i) {
        up[size_t(down[size_t(i)])] = i;
        if (down[size_t(i)] < kNodes) up[size_t(down[size_t(i)] + 1)] = i;
      }
    }
    for (int n = up[size_t(c)];;) {
      const int k = ++often[size_t(n)];
      int l = n + 1;
      if (k > often[size_t(l)]) {
        while (k > often[size_t(l + 1)]) ++l;
        often[size_t(n)] = often[size_t(l)], often[size_t(l)] = k;
        const int a = down[size_t(n)], b = down[size_t(l)];
        up[size_t(a)] = l;
        if (a < kNodes) up[size_t(a + 1)] = l;
        down[size_t(l)] = a;
        up[size_t(b)] = n;
        if (b < kNodes) up[size_t(b + 1)] = n;
        down[size_t(n)] = b, n = l;
      }
      if (n == kRoot) break;
      n = up[size_t(n)];
    }
    c -= kNodes;
    if (c < 256) { out.push_back(uint8_t(c)); continue; }
    const int first = bits(8), more = places[size_t(first)][1] - 2;
    const size_t back = (size_t(places[size_t(first)][0]) << 6 | (size_t((first << more) + bits(more)) & 0x3F)) + 1;
    for (int i = 0; i < c - 253; ++i) out.push_back(back <= out.size() ? out[out.size() - back] : ' ');
  }
  out.resize(want);
  end = (bit + 7) / 8;
  return out;
}

// Vigilante 8's.
std::vector<uint8_t> vigilanteUnpack(const uint8_t* d, size_t available, size_t& end) {
  if (available < 16) return {};
  const size_t whole = size_t(d[4] | d[5] << 8 | d[6] << 16) | size_t(d[7]) << 24;
  if (whole < 16 || whole > (8u << 20)) return {};
  std::vector<uint8_t> out;
  std::array<uint8_t, 2048> window{};
  size_t p = 8, at = 0;
  auto put = [&](uint8_t b) { out.push_back(b), window[at] = b, at = (at + 1) & 2047; };
  while (out.size() < whole) {
    if (p + 20 > available) return {};
    const int kinds = d[p++];
    for (int i = 128; i && out.size() < whole; i >>= 1) {
      if (kinds & i) { put(d[p++]); continue; }
      const int t = d[p] | d[p + 1] << 8;
      p += 2;
      for (int k = 0; k < (t & 31) + 2 && out.size() < whole; ++k) put(window[size_t((t >> 5) + k) & 2047]);
    }
  }
  end = p;
  return out;
}

// Demas's. Empty when it does not come to its end (or to `want` bytes).
class Demas {
 public:
  static constexpr int kLast = 628, kLeaf = kLast + 1, kAll = 2 * kLast + 1;
  Demas() {
    for (int i = 2; i <= kAll; ++i) up_[size_t(i)] = i / 2, often_[size_t(i)] = 1;
    for (int i = 1; i <= kLast; ++i) left_[size_t(i)] = 2 * i, right_[size_t(i)] = 2 * i + 1;
  }
  std::vector<uint8_t> unpack(const uint8_t* d, size_t available, size_t want, size_t& end) {
    d_ = d, available_ = available, p_ = 0, bit_ = 0;
    std::vector<uint8_t> out;
    static const int kBits[6] = {4, 6, 8, 10, 12, 14}, kLeast[6] = {0, 16, 80, 336, 1360, 5456};
    while (out.size() < want) {
      int a = 1;
      do a = bit() ? right_[size_t(a)] : left_[size_t(a)]; while (a <= kLast);
      if (p_ > available_) return {};
      count(a);
      const int c = a - kLeaf;
      if (c == 256) { end = p_ + (bit_ ? 1 : 0); return out; }
      if (c < 256) { out.push_back(uint8_t(c)); continue; }
      const int range = (c - 257) / 62, length = c - 254 - range * 62;
      size_t back = size_t(length + kLeast[range]);
      for (int i = 0; i < kBits[range]; ++i) back += size_t(bit()) << i;
      if (back > out.size()) return {};
      for (int i = 0; i < length; ++i) out.push_back(out[out.size() - back]);
    }
    end = p_ + 1;
    return out;
  }

 private:
  int bit() {
    const int v = p_ < available_ ? d_[p_] >> (7 - bit_) & 1 : 0;
    if (++bit_ == 8) bit_ = 0, ++p_;
    return v;
  }
  int beside(int a) const { const int u = up_[size_t(a)]; return left_[size_t(u)] == a ? right_[size_t(u)] : left_[size_t(u)]; }
  void sums(int a, int b) {
    for (;;) {
      const int u = up_[size_t(a)];
      often_[size_t(u)] = often_[size_t(a)] + often_[size_t(b)];
      a = u;
      if (a == 1) break;
      b = beside(a);
    }
    if (often_[1] == 2000) for (int i = 1; i <= kAll; ++i) often_[size_t(i)] >>= 1;
  }
  void count(int a) {
    ++often_[size_t(a)];
    if (up_[size_t(a)] == 1) return;
    int u = up_[size_t(a)];
    sums(a, beside(a));
    do {
      const int uu = up_[size_t(u)], b = beside(u);
      if (often_[size_t(a)] > often_[size_t(b)]) {
        (left_[size_t(uu)] == u ? right_ : left_)[size_t(uu)] = a;
        int c;
        if (left_[size_t(u)] == a) left_[size_t(u)] = b, c = right_[size_t(u)];
        else right_[size_t(u)] = b, c = left_[size_t(u)];
        up_[size_t(b)] = u, up_[size_t(a)] = uu;
        sums(b, c);
        a = b;
      }
      a = up_[size_t(a)], u = up_[size_t(a)];
    } while (u != 1 && u != 0);
  }
  const uint8_t* d_ = nullptr;
  size_t available_ = 0, p_ = 0;
  int bit_ = 0;
  std::array<int, kAll + 1> up_{}, often_{}, left_{}, right_{};
};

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
  // (Hexen: the oldest, the tracks' places right behind a head of four numbers.)
  if (a >= 1 && a <= 32 && be32(h + 4) == 0x10 + 4 * a && be32(h + 12) == 0x10 + 8 * a && place(8, 0x10 + 8 * a) && place(16, 0x10 + 8 * a)) return true;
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
    if (x[o] == 'B' && linkedAt(x.data() + o, x.size() - o)) return true;
    if (x[o] == 'S' && first >= 12 && first < 0x2000 && o + first + 0x44 <= x.size() && be32(x.data() + o + 8) >= 0x44 && be32(x.data() + o + 8) < (1u << 20) && !(x.data()[o + first])) return true;
  }
  // (Acclaim's sports and wrestling games: a list of songs behind their list of noises.)
  for (size_t o = 0; o + 0x48 <= x.size(); o += 4)
    if (be32(x.data() + o) == 0x44 && be32(x.data() + o + 64) >= 24 && be32(x.data() + o + 64) <= 4096 && compactHead(std::vector<uint8_t>(x.begin() + int64_t(o), x.begin() + int64_t(o) + 0x48))) return true;
  for (size_t o = 0; o + 0x28 <= x.size(); o += 2) {  // (Tony Hawk's: not at every fourth)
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
  std::FILE* all = std::getenv("N64UNPACK") ? std::fopen(std::getenv("N64UNPACK"), "wb") : nullptr;  // (for studies on the PC)
  // (The code of a first byte in Demas's packer: two bytes, and which bits of the second count.)
  auto demasFirst = [](int byte) {
    std::array<uint8_t, 3> code{};
    std::vector<int> path;
    for (int a = Demas::kLeaf + byte; a > 1; a /= 2) path.insert(path.begin(), a & 1);
    for (size_t i = 0; i < path.size() && i < 16; ++i) {
      code[i / 8] = uint8_t(code[i / 8] | path[i] << (7 - i % 8));
      if (i >= 8) code[2] = uint8_t(code[2] | 128 >> (i - 8));
    }
    return code;
  };
  const auto demasZero = demasFirst(0), demasList = demasFirst('N');
  std::vector<size_t> words;
  std::set<size_t> pagesRead;  // (of a file in pages, those already taken)
  z_stream z{};
  if (inflateInit2(&z, -15) != Z_OK) return false;
  for (size_t o = 0x1000; o + 0x40 <= size && total < (96u << 20); o += 2) {
    if (!(o & 0xFFFFF) && scanStopped()) break;
    size_t end = 0;
    if (rncMark(d + o) && !pagesRead.count(o)) {
      auto x = rncUnpack(d + o, size - o, end);
      // (Forsaken: a file in pages of 16 KB, "RNX" while more follow.)
      const uint32_t page = be32(d + o + 4);
      const bool cut = d[o] == 'E' && (page == 0x2000 || page == 0x4000 || page == 0x10000);
      for (size_t part = o; (d[part + 2] == 'X' || (cut && be32(d + part + 4) == page)) && !x.empty() && x.size() < (8u << 20);) {
        size_t next = o + end;
        while (next < o + end + 16 && next + 20 < size && !rncMark(d + next)) ++next;
        size_t length = 0;
        const auto more = next + 20 < size ? rncUnpack(d + next, size - next, length) : std::vector<uint8_t>{};
        if (more.empty()) break;
        x.insert(x.end(), more.begin(), more.end());
        part = next, end = next + length - o;
        if (cut) pagesRead.insert(next);
      }
      total += x.size();
      if (all) std::fprintf(all, "@@%08zx %08zx ", o, x.size()), std::fwrite(x.data(), 1, x.size(), all);
      const bool pages = d[o + 2] == 'X' && !x.empty();
      if (!x.empty()) keep("rnc", o, o + end, std::move(x));
      if (pages) o = (o + end - 1) & ~size_t(1);
      continue;
    }
    if ((d[o] == 'M' || d[o] == 'Y') && d[o + 3] == '0') {
      auto x = !std::memcmp(d + o, "Yaz0", 4) ? yaz0(d + o, size - o) : threeStreams(d + o, size - o, end);
      if (!end) end = std::min(size - o, x.size());
      total += x.size();
      if (!x.empty()) keep("nintendo", o, o + end, std::move(x));
      continue;
    }
    if (d[o] == 0xB4 && !std::memcmp(d + o, "\xB4\x4C\xCD\x21\x9D\x89" "dlz", 9)) {
      const size_t length = size_t(d[o + 9] & 15) << 16 | size_t(d[o + 11]) << 8 | d[o + 10], whole = size_t(d[o + 14] >> 2) << 16 | size_t(d[o + 16]) << 8 | d[o + 15];
      auto x = o + 17 + length <= size ? unDiet(d + o + 17, length, whole) : std::vector<uint8_t>{};
      total += x.size();
      if (all) std::fprintf(all, "@@%08zx %08zx ", o, x.size()), std::fwrite(x.data(), 1, x.size(), all);
      if (!x.empty()) keep("diet", o, o + 17 + length, std::move(x)), o = (o + 16 + length) & ~size_t(1);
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
    // Racdym's: judged by its first bytes, since a tree makes something of anything.
    if (!d[o] && !(d[o + 1] & 0xF0) && d[o + 4] < 2 && d[o + 5] < d[o + 6] && d[o + 7] && d[o + 8]) {
      const auto head = racdymUnpack(d + o, size - o, 0x60, end);
      if (head.size() == 0x60 && (!std::memcmp(head.data(), "N64 PtrTab", 10) || musHead(head.data(), be32(d + o)))) {
        auto x = racdymUnpack(d + o, size - o, 4u << 20, end);
        total += x.size();
        if (end < x.size() + 300 && keep("racdym", o, o + end, std::move(x))) { o = (o + end - 1) & ~size_t(1); continue; }
      }
    }
    // Camelot's.
    if (d[o] == 1 && !(d[o + 1] & 0xF0) && !(d[o + 4] & 0xE0) && (!d[o + 5] || d[o + 5] == 'N')) {
      const uint32_t whole = be32(d + o) & 0xFFFFFF;
      const auto head = camelotUnpack(d + o, size - o, 0x40, end);
      if (whole >= 0x40 && head.size() >= 0x40 && (!std::memcmp(head.data(), "N64 PtrTab", 10) || musHead(head.data(), whole))) {
        auto x = camelotUnpack(d + o, size - o, SIZE_MAX, end);
        total += x.size();
        if (x.size() >= 0x40 && keep("camelot", o, o + end, std::move(x))) { o = (o + end - 1) & ~size_t(1); continue; }
      }
    }
    // Hexen's (its songs begin with 16 tracks, always the same bits) and Vigilante 8's.
    if (d[o] == 0 && d[o + 4] == 0x41 && d[o + 5] == 0x02 && d[o + 6] == 0xFD && !(d[o + 1] & 0xF0)) {
      auto x = hexenUnpack(d + o, size - o, SIZE_MAX, end);
      total += x.size();
      if (x.size() >= 0x40 && keep("lzhuf", o, o + end, std::move(x))) { o = (o + end - 1) & ~size_t(1); continue; }
    }
    if (d[o] == 'L' && !std::memcmp(d + o, "LZSS", 4)) {
      auto x = vigilanteUnpack(d + o, size - o, end);
      total += x.size();
      if (x.size() >= 0x40 && keep("vigilante", o, o + end, std::move(x))) { o = (o + end - 1) & ~size_t(1); continue; }
    }
    // Snowboard Kids 2's.
    if (!d[o] && ((d[o + 1] == 'N' && !std::memcmp(d + o, "\0N\0" "6\0" "4\0 \0P", 11)) || (!d[o + 1] && (d[o + 2] == 0x20 || d[o + 2] == 0x30 || (!d[o + 2] && !d[o + 3]))))) {
      const auto head = wordsUnpack(d + o, std::min<size_t>(size - o, 0x100), 0x28, end);
      if (head.size() >= 0x28 && (head[0] == 'N' || musHead(head.data(), 0x40000))) {
        words.push_back(o);  // (nothing says where it ends: at the next one, see below)
        continue;
      }
    }
    // Demas's: the tree begins the same every time, so a first byte is always the same code: the 'N' of the library's list
    // of samples, the 0 of a song.
    if (!(o & 1) && ((d[o] == demasList[0] && (d[o + 1] & demasList[2]) == demasList[1]) || (d[o] == demasZero[0] && (d[o + 1] & demasZero[2]) == demasZero[1]))) {
      const auto head = std::make_unique<Demas>()->unpack(d + o, size - o, 0x40, end);
      if (head.size() >= 0x40 && (!std::memcmp(head.data(), "N64 PtrTab", 10) || musHead(head.data(), 0x40000))) {
        auto x = std::make_unique<Demas>()->unpack(d + o, size - o, 1u << 20, end);
        total += x.size();
        if (x.size() >= 0x40 && keep("demas", o, o + end, std::move(x))) { o = (o + end - 1) & ~size_t(1); continue; }
      }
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
    // The same, a song of the library's first kind (WCW/nWo Revenge: its files begin at even places).
    if (!(o & 1) && !d[o] && !d[o + 1] && (d[o + 2] | d[o + 3])) {
      const uint32_t whole = be32(d + o);
      if (whole >= 0x100) {
        const auto head = lzssUnpack(d + o + 4, std::min<size_t>(size - o - 4, 0x40), 0x28, end);
        if (head.size() >= 0x28 && be32(head.data()) >= 4 && be32(head.data() + 4) == 0x18 && musHead(head.data(), whole)) {
          auto x = lzssUnpack(d + o + 4, size - o - 4, whole, end);
          total += x.size();
          if (x.size() == whole && keep("lzss", o, o + 4 + end, std::move(x))) { o = (o + 4 + end - 1) & ~size_t(1); continue; }
        }
      }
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
  for (size_t i = 0; i < words.size() && words.size() < 4000; ++i) {
    const size_t o = words[i], next = i + 1 < words.size() ? words[i + 1] : size;
    size_t end = 0;
    auto x = wordsUnpack(d + o, next - o, 0x40000, end);
    keep("words", o, o + end, std::move(x));
  }
  if (all) std::fclose(all);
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
