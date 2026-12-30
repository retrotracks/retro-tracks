#include "nds_packs.h"
#include "xm.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <set>
#include <zlib.h>

namespace gamemusic {

namespace {

class BytesSource : public Source {
public:
  explicit BytesSource(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {}
  bool read(int64_t offset, void* out, size_t size) override {
    if (offset < 0 || offset > int64_t(bytes_.size()) || size > bytes_.size() - size_t(offset)) return false;
    std::memcpy(out, bytes_.data() + offset, size);
    return true;
  }
  int64_t size() const override { return int64_t(bytes_.size()); }

private:
  std::vector<uint8_t> bytes_;
};

std::string ending(const std::string& path) {
  const size_t dot = path.find_last_of('.');
  std::string out = dot == std::string::npos ? "" : path.substr(dot + 1);
  for (char& c : out) c = char(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

// Vicarious Visions' archive (Spider-Man 3, Transformers, Tony Hawk's Downhill Jam, Kung Fu Panda...). The list, ".gfc", high byte first: 0x8008, how long the
// ".gob" is, how many blocks and files; the blocks (how long, where, which comes next, 'z' deflate or '0' as it is), a check sum for each; the files (a
// number made from the name, how long, the first block). The names are not there.
struct Gob {
  struct Block { uint32_t size, at, next; bool packed; };
  struct File { uint32_t name, size, first; };
  std::shared_ptr<Source> image;
  int64_t start = 0, length = 0;
  std::vector<Block> blocks;
  std::vector<File> files;

  bool open(const std::shared_ptr<Source>& from, const Entry& list, const Entry& data) {
    uint8_t h[16];
    if (!from->read(list.offset, h, sizeof h) || be32(h) != 0x8008 || be32(h + 4) != data.size) return false;
    const uint32_t many = be32(h + 8), count = be32(h + 12);
    if (!many || !count || many > 200000 || count > 200000 || 16 + int64_t(many) * 20 + int64_t(count) * 12 > list.size) return false;
    std::vector<uint8_t> all(size_t(many) * 20 + size_t(count) * 12);
    if (!from->read(list.offset + 16, all.data(), all.size())) return false;
    for (uint32_t i = 0; i < many; ++i) {
      const uint8_t* p = all.data() + i * 16;
      if (p[12] != 'z' && p[12] != '0') return false;
      blocks.push_back({be32(p), be32(p + 4), be32(p + 8), p[12] == 'z'});
    }
    for (uint32_t i = 0; i < count; ++i) {
      const uint8_t* p = all.data() + size_t(many) * 20 + i * 12;
      files.push_back({be32(p), be32(p + 4), be32(p + 8)});
    }
    image = from, start = data.offset, length = data.size;
    return true;
  }
  // A file's first `most` bytes.
  std::vector<uint8_t> read(const File& file, size_t most) const {
    std::vector<uint8_t> out, packed;
    const size_t want = std::min<size_t>(file.size, most);
    for (uint32_t b = file.first, steps = 0; b < blocks.size() && out.size() < want && steps < blocks.size(); b = blocks[b].next, ++steps) {
      const Block& block = blocks[b];
      if (block.size > (1u << 20) || int64_t(block.at) + block.size > length) break;
      packed.resize(block.size);
      if (!image->read(start + block.at, packed.data(), packed.size())) break;
      if (!block.packed) {
        out.insert(out.end(), packed.begin(), packed.end());
        continue;
      }
      z_stream z{};
      if (inflateInit(&z) != Z_OK) break;
      const size_t from = out.size();
      out.resize(from + 0x8000);
      z.next_in = packed.data(), z.avail_in = uInt(packed.size());
      z.next_out = out.data() + from, z.avail_out = 0x8000;
      const int status = inflate(&z, Z_FINISH);
      out.resize(from + z.total_out);
      inflateEnd(&z);
      if (status != Z_STREAM_END && status != Z_BUF_ERROR) break;
    }
    if (out.size() > want) out.resize(want);
    return out;
  }
};

void addGob(const std::shared_ptr<Source>& image, const Entry& list, const Entry& data, std::vector<MadeFile>& made) {
  auto gob = std::make_shared<Gob>();
  if (!gob->open(image, list, data)) return;
  int number = 0;
  for (const Gob::File& file : gob->files) {
    if (file.size < 0x400) continue;
    // Their streams ("sawh"), a kind vgmstream plays.
    const auto head = gob->read(file, 0x20);
    if (head.size() < 0x20 || std::memcmp(head.data(), "sawh", 4) != 0) continue;
    made.push_back({data.path + "/Song " + std::to_string(++number) + ".hwas", int64_t(file.size), [gob, file] { return bytesSource(gob->read(file, file.size)); }});
  }
}

// The DS chip's 4-bit sound at `data` as a file of Nintendo's own ("SWAV"). loopFrom: in words, with the first one that says where the sound begins; -1: once.
MadeFile swavFile(const std::shared_ptr<Source>& image, std::string path, int64_t data, uint32_t size, uint32_t rate, int64_t loopFrom) {
  std::vector<uint8_t> head(0x24);
  auto put = [&](size_t k, uint32_t v, int bytes) { for (int b = 0; b < bytes; ++b) head[k + size_t(b)] = uint8_t(v >> 8 * b); };
  std::memcpy(head.data(), "SWAV\xFF\xFE\x00\x01", 8), std::memcpy(head.data() + 16, "DATA", 4);
  put(8, 0x24 + size, 4), put(12, 16, 2), put(14, 1, 2), put(20, 0x14 + size, 4);
  const uint32_t from = uint32_t(std::max<int64_t>(loopFrom, 1));
  head[0x18] = 2, head[0x19] = loopFrom >= 0;
  put(0x1A, rate, 2), put(0x1C, 16756991 / rate, 2), put(0x1E, from, 2), put(0x20, size / 4 - from, 4);
  return {std::move(path), 0x24 + int64_t(size), [image, head, data, size] {
            std::vector<uint8_t> all(head);
            all.resize(head.size() + size);
            image->read(data, all.data() + head.size(), size);
            return bytesSource(std::move(all));
          }};
}

// Traveller's Tales' archive (the LEGO games): "FUSE1.00", how many files, 0, where the list lies: a number made from the name, where, how long (bit 30: packed).
// Archives lie in archives. Their long sounds are never packed: 2, the length less 16, 20, how much sound, and what a "SWAV" says (kind 2, loop, rate, 0, 0,
// how many words), sometimes with three more words in front.
void addFuse(const std::shared_ptr<Source>& image, int64_t at, int64_t size, const std::string& path, int depth, int& number, std::vector<MadeFile>& made) {
  uint8_t h[20];
  if (size < 0x40 || !image->read(at, h, sizeof h) || std::memcmp(h, "FUSE1.00", 8) != 0) return;
  const uint32_t count = le32(h + 8), list = le32(h + 16);
  if (!count || count > 200000 || int64_t(list) + int64_t(count) * 12 > size) return;
  std::vector<uint8_t> all(size_t(count) * 12);
  if (!image->read(at + list, all.data(), all.size())) return;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t from = le32(all.data() + i * 12 + 4), word = le32(all.data() + i * 12 + 8);
    uint8_t s[0x30];
    // How long it is, with the kind of packing in the top four bits; in the games since 2012 in the lowest five.
    if (!image->read(at + from, s, sizeof s)) continue;
    for (const uint32_t length : {word >> 28 ? 0 : word, word & 31 ? 0 : word >> 5}) {
      if (length < 0x100 || int64_t(from) + length > size) continue;
      if (std::memcmp(s, "FUSE1.00", 8) == 0) {
        if (depth < 4) addFuse(image, at + from, length, path, depth + 1, number, made);
        break;
      }
      bool sounds = false;
      for (const uint32_t k : {0u, 4u, 12u}) {
        const uint8_t* p = s + k;
        const uint32_t sound = le32(p + 12), rate = le16(p + 18);
        const bool begins = k == 4 ? le32(p) == 12 && le32(p + 4) == 0xFFFFFFF2 : (le32(p) == 2 || le32(p) == 0x20000) && le32(p + 4) == length - k - 16;
        if (!begins || le32(p + 8) != 20 || sound + 0x24 + k != length || p[16] != 2 || rate < 4000 || rate > 48000) continue;
        // (Five seconds: the rest are effects, by the hundred.)
        if (sound / rate * 2 >= 5) made.push_back(swavFile(image, path + "/Song " + std::to_string(++number) + ".swav", at + from + k + 0x24, sound, rate, p[17] ? le16(p + 22) : -1));
        sounds = true;
        break;
      }
      if (sounds) break;
    }
  }
}

// Ridge Racer DS: how many songs, where each begins; a song: how long, 0, its rate, the chip's own two words (loop, length), and the chip's 4-bit sound.
void addRidge(const std::shared_ptr<Source>& image, const Entry& e, std::vector<MadeFile>& made) {
  uint8_t h[4 + 64 * 4];
  if (e.size < int64_t(sizeof h) || !image->read(e.offset, h, sizeof h)) return;
  const uint32_t count = le32(h);
  if (!count || count > 60 || le32(h + 4) != 4 + count * 4) return;
  std::vector<MadeFile> songs;
  int64_t at = 4 + int64_t(count) * 4;
  for (uint32_t i = 0; i < count; ++i) {
    uint8_t s[24];
    if (le32(h + 4 + i * 4) != at || at + 24 > e.size || !image->read(e.offset + at, s, sizeof s)) return;
    const uint32_t size = le32(s), rate = le32(s + 8), from = le32(s + 16), words = le32(s + 20);
    if (at + 24 + int64_t(size) > e.size || rate < 4000 || rate > 48000 || words * 4 > size + 8 || from > words) return;
    songs.push_back(swavFile(image, e.path + "/Song " + std::to_string(i + 1) + ".swav", e.offset + at + 24, size, rate, from));
    at += 24 + int64_t(size);
  }
  made.insert(made.end(), songs.begin(), songs.end());
}

// The DS chip's 4-bit sound in blocks of 512 bytes, each with where it begins (the last sample of the block before, so no sample of its own): read as a plain
// ".wav", a block at a time.
class BlocksSource : public Source {
public:
  BlocksSource(std::shared_ptr<Source> image, int64_t from, int64_t blocks, uint32_t rate) : image_(std::move(image)), from_(from), blocks_(blocks) {
    auto put = [&](size_t at, uint32_t v) { for (int b = 0; b < 4; ++b) head_[at + size_t(b)] = uint8_t(v >> 8 * b); };
    const uint32_t bytes = uint32_t(blocks * kSamples * 2);
    std::memcpy(head_, "RIFF", 4), put(4, 36 + bytes), std::memcpy(head_ + 8, "WAVEfmt ", 8), put(16, 16), put(20, 1 | 1 << 16), put(24, rate), put(28, rate * 2), put(32, 2 | 16 << 16);
    std::memcpy(head_ + 36, "data", 4), put(40, bytes);
  }
  int64_t size() const override { return 44 + blocks_ * kSamples * 2; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (offset < 0 || offset + int64_t(length) > size()) return false;
    auto* out = static_cast<uint8_t*>(destination);
    std::lock_guard<std::mutex> lock(busy_);
    while (length) {
      size_t n;
      if (offset < 44) {
        n = std::min<size_t>(length, size_t(44 - offset));
        std::memcpy(out, head_ + offset, n);
      } else {
        const int64_t block = (offset - 44) / (kSamples * 2), inside = (offset - 44) % (kSamples * 2);
        if (block != at_ && !decode(block)) return false;
        n = std::min<size_t>(length, size_t(kSamples * 2 - inside));
        std::memcpy(out, reinterpret_cast<const uint8_t*>(now_) + inside, n);
      }
      out += n, offset += int64_t(n), length -= n;
    }
    return true;
  }

private:
  static constexpr int64_t kSamples = 1016;
  bool decode(int64_t block) {
    static const int16_t kSteps[89] = {7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209,
        230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428,
        4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
    static const int kMoves[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
    uint8_t b[512];
    if (!image_->read(from_ + block * 512, b, sizeof b)) return false;
    int value = int16_t(le16(b)), step = std::min<int>(b[2], 88);
    for (int i = 0; i < kSamples; ++i) {
      const int code = b[4 + i / 2] >> (i & 1) * 4 & 15, s = kSteps[step];
      const int move = (s >> 3) + (code & 1 ? s >> 2 : 0) + (code & 2 ? s >> 1 : 0) + (code & 4 ? s : 0);
      value = code & 8 ? std::max(-32767, value - move) : std::min(32767, value + move);
      step = std::clamp(step + kMoves[code & 7], 0, 88);
      now_[i] = int16_t(value);
    }
    at_ = block;
    return true;
  }
  std::shared_ptr<Source> image_;
  int64_t from_, blocks_, at_ = -1;
  uint8_t head_[44] = {};
  int16_t now_[kSamples];
  std::mutex busy_;
};

// "KTUN" (MySims SkyHeroes, Rango, Phineas and Ferb...): how many files, the groups, the languages (a number, where their list lies), and for every file of a
// language a number made from its name, its size in words and its place in units of 32 bytes. The rate stands nowhere in it: 22,768 Hz (the console's clock by
// 736) puts every song on a whole tempo and in tune, but for three games it is 32,728 (by 512), for one 21,025 (by 797).
void addKtun(const std::shared_ptr<Source>& image, const Entry& e, std::vector<MadeFile>& made) {
  uint8_t h[0x18], code[4];
  if (e.size < 0x100 || !image->read(e.offset, h, sizeof h) || std::memcmp(h, "KTUN", 4) != 0 || std::memcmp(h + 12, "RFMN", 4) != 0 || !image->read(0x0C, code, sizeof code)) return;
  const uint32_t count = le32(h + 16), groups = le32(h + 20);
  uint8_t c[8 + 16 * 8];
  if (!count || count > 100000 || groups > 1000 || !image->read(e.offset + 0x18 + int64_t(groups) * 12, c, sizeof c) || std::memcmp(c, "COLN", 4) != 0) return;
  bool high = false;
  for (const char* three : {"TCG", "TBR", "BFL"}) high = high || std::memcmp(code, three, 3) == 0;
  const uint32_t rate = high ? 32728 : std::memcmp(code, "B6E", 3) == 0 ? 21025 : 22768, languages = std::min<uint32_t>(le32(c + 4), 16);
  std::set<int64_t> seen;
  int number = 0;
  for (uint32_t k = 0; k < languages; ++k) {
    std::vector<uint8_t> list(size_t(count) * 12 + 4);
    const int64_t at = le32(c + 8 + k * 8 + 4);
    if (at + int64_t(list.size()) > e.size || !image->read(e.offset + at, list.data(), list.size()) || std::memcmp(list.data(), "TAFN", 4) != 0) continue;
    for (uint32_t i = 0; i < count; ++i) {
      const uint8_t* const p = list.data() + 4 + i * 12;
      const int64_t from = int64_t(le32(p + 8) & 0xFFFFFF) * 32, blocks = int64_t(le32(p + 4) & 0xFFFFFF) * 4 / 512;
      if (blocks * 1016 < rate * 5 || from + blocks * 512 > e.size || !seen.insert(from).second) continue;
      bool all = true;
      uint8_t b[4];
      for (int64_t j = 0; j < 16 && all; ++j) all = image->read(e.offset + from + blocks * j / 16 * 512, b, sizeof b) && b[2] <= 88 && !b[3];
      const int64_t place = e.offset + from;
      if (all) made.push_back({e.path + "/Song " + std::to_string(++number) + ".wav", 44 + blocks * 2032, [image, place, blocks, rate] { return std::make_shared<BlocksSource>(image, place, blocks, rate); }});
    }
  }
}

// Packed by the machine's own ways (0x10: pieces of 3 to 18 bytes said again; 0x11: longer ones too), the size behind the first byte. The first `most` bytes.
std::vector<uint8_t> unpackLz(const std::vector<uint8_t>& in, size_t most) {
  size_t size = in[1] | size_t(in[2]) << 8 | size_t(in[3]) << 16, p = 4;
  const bool wide = in[0] == 0x11;
  if (!size && in.size() >= 8) size = le32(in.data() + 4), p = 8;
  size = std::min(size, most);
  std::vector<uint8_t> out;
  out.reserve(size);
  while (out.size() < size && p < in.size()) {
    const int flags = in[p++];
    for (int bit = 7; bit >= 0 && out.size() < size && p < in.size(); --bit) {
      if (!(flags >> bit & 1)) {
        out.push_back(in[p++]);
        continue;
      }
      if (p + 4 > in.size() + 2) return out;
      auto at = [&](size_t k) { return k < in.size() ? size_t(in[k]) : 0; };
      size_t count = at(p) >> 4;
      if (!wide) count += 3;
      else if (count == 0) count = ((at(p) & 15) << 4 | at(p + 1) >> 4) + 0x11, ++p;
      else if (count == 1) count = ((at(p) & 15) << 12 | at(p + 1) << 4 | at(p + 2) >> 4) + 0x111, p += 2;
      else ++count;
      const size_t back = ((at(p) & 15) << 8 | at(p + 1)) + 1;
      p += 2;
      if (back > out.size()) return out;
      for (size_t k = 0; k < count && out.size() < size; ++k) out.push_back(out[out.size() - back]);
    }
  }
  return out;
}
// A sound archive, or a set of FastTracker's songs, that is packed whole (Brain Age Express: ".zsd").
void addPacked(const std::shared_ptr<Source>& image, const Entry& e, std::vector<MadeFile>& made) {
  uint8_t h[32];
  if (e.size < 0x400 || e.size > (32 << 20) || !image->read(e.offset, h, sizeof h) || (h[0] != 0x10 && h[0] != 0x11)) return;
  const size_t size = h[1] | size_t(h[2]) << 8 | size_t(h[3]) << 16;
  if (size && int64_t(size) < e.size * 3 / 4) return;
  const std::vector<uint8_t> first = unpackLz(std::vector<uint8_t>(h, h + sizeof h), 16);
  if (first.size() < 16) return;
  const bool archive = std::memcmp(first.data(), "SDAT\xFF\xFE", 6) == 0;
  if (!archive && !(size && xmSetHead(first.data(), int64_t(size)))) return;
  std::vector<uint8_t> packed(static_cast<size_t>(e.size));
  if (!image->read(e.offset, packed.data(), packed.size())) return;
  const size_t whole = unpackLz(packed, size_t(64) << 20).size();
  if (whole < 0x400) return;
  made.push_back({e.path + (archive ? "/songs.sdat" : "/songs.bin"), int64_t(whole), [image, e] {
                    std::vector<uint8_t> all(static_cast<size_t>(e.size));
                    image->read(e.offset, all.data(), all.size());
                    return bytesSource(unpackLz(all, size_t(64) << 20));
                  }});
}

// A whole sound archive somewhere inside a bigger file (Harry Potter and the Half-Blood Prince). Only asked when the game shows no archive of its own.
void addInside(const std::shared_ptr<Source>& image, const Entry& e, std::vector<MadeFile>& made) {
  std::vector<uint8_t> part(1 << 20);
  for (int64_t at = 0; at + 0x400 < e.size; at += int64_t(part.size()) - 0x40) {
    const size_t n = size_t(std::min<int64_t>(int64_t(part.size()), e.size - at));
    if (!image->read(e.offset + at, part.data(), n)) return;
    for (size_t i = 0; i + 0x40 <= n; ++i) {
      const auto* hit = static_cast<const uint8_t*>(std::memchr(part.data() + i, 'S', n - 0x3F - i));
      if (!hit) break;
      i = size_t(hit - part.data());
      if (std::memcmp(hit, "SDAT\xFF\xFE\x00\x01", 8) != 0) continue;
      const uint32_t size = le32(hit + 8), info = le32(hit + 0x18), table = le32(hit + 0x20);
      if (size < 0x400 || at + int64_t(i) + int64_t(size) > e.size || le16(hit + 12) != 0x40 || info >= size || table >= size) continue;
      const int64_t from = e.offset + at + int64_t(i);
      made.push_back({e.path + "/songs" + (made.empty() ? "" : std::to_string(made.size() + 1)) + ".sdat", int64_t(size), [image, from, size] { return slice(image, from, size); }});
    }
  }
}

} // namespace

std::shared_ptr<Source> bytesSource(std::vector<uint8_t> bytes) { return std::make_shared<BytesSource>(std::move(bytes)); }

std::vector<MadeFile> dsMadeFiles(const std::shared_ptr<Source>& image, const std::vector<Entry>& files) {
  std::vector<MadeFile> made;
  for (const Entry& e : files) {
    const std::string kind = ending(e.path);
    addPacked(image, e, made);
    if (kind == "gfc") {
      const std::string other = e.path.substr(0, e.path.size() - 3) + "gob";
      for (const Entry& data : files) if (data.path == other) addGob(image, e, data, made);
    } else if (kind == "urf") {
      addKtun(image, e, made);
    } else if (kind == "fib") {
      int number = 0;
      addFuse(image, e.offset, e.size, e.path, 0, number, made);
    } else if (kind == "bin" && e.size > (1 << 20) && e.path.size() > 11 && e.path.compare(e.path.size() - 11, 11, "BGMDATA.BIN") == 0) {
      addRidge(image, e, made);
    }
  }
  auto archive = [](const std::string& path) { return path.size() > 5 && path.compare(path.size() - 5, 5, ".sdat") == 0; };
  if (std::none_of(files.begin(), files.end(), [&](const Entry& e) { return archive(e.path); }) && std::none_of(made.begin(), made.end(), [&](const MadeFile& f) { return archive(f.path); })) {
    for (const Entry& e : files) {
      const std::string kind = ending(e.path);
      // (Not in the console's own Wi-Fi settings, nor in the small programs sent to other consoles, nor in films.)
      if (e.size >= 0x10000 && kind != "srl" && kind != "mods" && kind != "bik" && kind != "vx" && e.path.find("dwc/") == std::string::npos) addInside(image, e, made);
    }
  }
  return made;
}

} // namespace gamemusic
