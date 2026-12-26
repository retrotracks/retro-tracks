// Nintendo Switch games (NSP, XCI, NSZ, XCZ), opened with the console keys the player installed for their emulator, and
// Peanuts / Banana Native's .nup files (no keys needed).
#include "readers.h"

#include <zstd.h>

#include <algorithm>
#include <functional>
#include <map>
#include <mutex>
#include <cstring>

#include "../gamemusic/aes.h"

namespace gamemusic {

namespace {

std::mutex keysMutex;
std::map<std::string, std::vector<uint8_t>> keys;

bool key(const std::string& name, size_t length, uint8_t* out) {
  std::lock_guard<std::mutex> lock(keysMutex);
  const auto found = keys.find(name);
  if (found == keys.end() || found->second.size() != length) return false;
  std::memcpy(out, found->second.data(), length);
  return true;
}

bool revisionKey(const char* name, int revision, uint8_t out[16]) {
  char full[64];
  std::snprintf(full, sizeof full, "%s_%02x", name, revision);
  return key(full, 16, out);
}

// The two simple archives: PFS0 (a .nsp) and HFS0 (a game card's parts).
std::vector<Entry> archive(Source& image, int64_t at) {
  uint8_t head[16];
  if (!image.read(at, head, sizeof head)) return {};
  const bool card = std::memcmp(head, "HFS0", 4) == 0;
  if (!card && std::memcmp(head, "PFS0", 4) != 0) return {};
  const uint32_t count = le32(head + 4), names = le32(head + 8);
  if (count > 100000 || names > (16u << 20)) return {};
  const size_t each = card ? 64 : 24;
  std::vector<uint8_t> table(count * each + names);
  if (!image.read(at + 16, table.data(), table.size())) return {};
  const int64_t data = at + 16 + int64_t(table.size());
  std::vector<Entry> files;
  for (uint32_t i = 0; i < count; ++i) {
    const uint8_t* e = table.data() + i * each;
    const uint32_t name = le32(e + 16);
    if (name >= names) continue;
    const char* text = reinterpret_cast<const char*>(table.data() + count * each + name);
    files.push_back({std::string(text, strnlen(text, names - name)), data + int64_t(le64(e)), int64_t(le64(e + 8))});
  }
  return files;
}

// AES in counter mode, the counter following the place in the file.
class CounterSource : public BlockSource {
public:
  CounterSource(std::shared_ptr<Source> data, int64_t start, int64_t size, const uint8_t k[16], const uint8_t nonce[8])
      : BlockSource(size, 64 << 10, 8), data_(std::move(data)), start_(start), aes_(k) { std::memcpy(nonce_, nonce, 8); }

protected:
  bool load(int64_t number, uint8_t* out) override {
    const int64_t at = start_ + number * block_;
    const size_t length = size_t(std::min<int64_t>(block_, size_ - number * block_));
    if (!data_->read(at, out, length)) return false;
    uint8_t counter[16];
    std::memcpy(counter, nonce_, 8);
    uint64_t place = uint64_t(at) >> 4;
    for (int i = 15; i >= 8; --i, place >>= 8) counter[i] = uint8_t(place);
    aes_.cryptCtr(counter, out, length);
    return true;
  }

private:
  std::shared_ptr<Source> data_;
  int64_t start_;
  Aes128 aes_;
  uint8_t nonce_[8];
};

// The inside of a compressed content file (.ncz) packed in blocks: already decrypted, as offsets of the original.
class NczSource : public BlockSource {
public:
  NczSource(std::shared_ptr<Source> file, int64_t size, uint32_t block, std::vector<std::pair<int64_t, uint32_t>> blocks)
      : BlockSource(size, block, 4), file_(std::move(file)), blocks_(std::move(blocks)) {}

protected:
  bool load(int64_t number, uint8_t* out) override {
    if (size_t(number) >= blocks_.size()) return false;
    const auto [at, length] = blocks_[size_t(number)];
    const size_t whole = size_t(std::min<int64_t>(block_, size_ - number * block_));
    if (length >= whole) return file_->read(at, out, whole);
    std::vector<uint8_t> raw(length);
    if (!file_->read(at, raw.data(), raw.size())) return false;
    return !ZSTD_isError(ZSTD_decompress(out, block_, raw.data(), raw.size()));
  }

private:
  std::shared_ptr<Source> file_;
  std::vector<std::pair<int64_t, uint32_t>> blocks_;
};

std::shared_ptr<Source> openNcz(const std::shared_ptr<Source>& file) {
  uint8_t head[16];
  if (file->size() < 0x4010 || !file->read(0x4000, head, sizeof head) || std::memcmp(head, "NCZSECTN", 8) != 0) return nullptr;
  const uint64_t sections = le64(head + 8);
  if (sections > 64) return nullptr;
  const int64_t at = 0x4010 + int64_t(sections) * 0x40;
  uint8_t info[24];
  // Only files packed in blocks allow jumping about.
  if (!file->read(at, info, sizeof info) || std::memcmp(info, "NCZBLOCK", 8) != 0) return nullptr;
  const int power = info[11];
  const uint32_t count = le32(info + 12);
  const int64_t size = int64_t(le64(info + 16));
  if (power < 14 || power > 26 || count > (16u << 20)) return nullptr;
  std::vector<uint8_t> lengths(size_t(count) * 4);
  if (!file->read(at + 24, lengths.data(), lengths.size())) return nullptr;
  std::vector<std::pair<int64_t, uint32_t>> blocks(count);
  int64_t where = at + 24 + int64_t(lengths.size());
  for (size_t i = 0; i < count; ++i) {
    blocks[i] = {where, le32(lengths.data() + i * 4)};
    where += blocks[i].second;
  }
  return std::make_shared<NczSource>(file, size, 1u << power, std::move(blocks));
}

bool romFiles(const std::shared_ptr<Source>& data, std::vector<Entry>& files) {
  uint8_t head[0x50];
  if (!data->read(0, head, sizeof head) || le64(head) != 0x50) return false;
  const uint64_t dirsAt = le64(head + 0x18), dirsSize = le64(head + 0x20), metaAt = le64(head + 0x38), metaSize = le64(head + 0x40);
  const int64_t start = int64_t(le64(head + 0x48));
  if (dirsSize > (64u << 20) || metaSize > (128u << 20) || dirsSize < 0x18) return false;
  std::vector<uint8_t> dirs(dirsSize), metas(metaSize);
  if (!data->read(int64_t(dirsAt), dirs.data(), dirs.size()) || !data->read(int64_t(metaAt), metas.data(), metas.size())) return false;
  std::vector<std::pair<uint32_t, std::string>> pending{{0, ""}};
  std::vector<bool> seen(dirs.size(), false), listed(metas.size(), false);  // (each once: a damaged list may lead back into itself)
  size_t guard = 0;
  while (!pending.empty() && guard++ < 1000000) {
    const auto [dir, prefix] = pending.back();
    pending.pop_back();
    if (size_t(dir) + 0x18 > dirs.size()) continue;
    for (uint32_t file = le32(dirs.data() + dir + 12); file != 0xFFFFFFFFu && size_t(file) + 0x20 <= metas.size() && !listed[file];) {
      listed[file] = true;
      const uint8_t* m = metas.data() + file;
      const uint32_t length = le32(m + 0x1C);
      if (size_t(file) + 0x20 + length > metas.size()) break;
      const uint64_t in = le64(m + 8), size = le64(m + 16);
      if (in < (1ull << 48) && liesIn(start + int64_t(in), size, data->size())) {
        files.push_back({prefix + std::string(reinterpret_cast<const char*>(m + 0x20), std::min<size_t>(length, 1024)), start + int64_t(in), int64_t(size)});
      }
      file = le32(m + 4);
    }
    for (uint32_t child = le32(dirs.data() + dir + 8); child != 0xFFFFFFFFu && size_t(child) + 0x18 <= dirs.size() && !seen[child];) {
      seen[child] = true;
      const uint8_t* d = dirs.data() + child;
      const uint32_t length = le32(d + 0x14);
      if (size_t(child) + 0x18 + length > dirs.size()) break;
      pending.emplace_back(child, prefix + std::string(reinterpret_cast<const char*>(d + 0x18), std::min<size_t>(length, 1024)) + "/");
      child = le32(d + 4);
    }
  }
  return !files.empty();
}

// The read-only file system section of one content file: the section decrypted, where the file system lies in it, and
// for an update, what laying it over the game takes.
struct Section {
  std::shared_ptr<Source> data;  // null for an update
  int64_t romAt = 0, romSize = 0;
  uint64_t title = 0;            // the program's (an update's is its game's; a DLC's its own)
  bool patch = false, dlc = false;
  bool companion = false;        // from a file of its own, beside the game's
  std::shared_ptr<Source> nca;
  std::shared_ptr<Source> plain; // an update's section already decrypted (in a .ncz)
  int64_t start = 0, stop = 0;
  int64_t compAt = 0, compSize = 0;  // newer games: the files kept in compressed blocks, as this table says
  uint8_t key[16] = {}, nonce[8] = {}, fs[0x200] = {};
};

template <typename Each>
bool bucketEntries(Source& table, int64_t size, size_t entrySize, int64_t& end, Each each);

// A game's section stored with parts left out (its update brings them, or nothing needs them): still encrypted, at the
// places the whole section would have in the content file. What was left out reads as zeros.
class SparseSource : public Source {
public:
  struct Piece { int64_t virt, phys; bool kept; };
  SparseSource(std::shared_ptr<Source> nca, int64_t start, int64_t stop, int64_t physAt, std::vector<Piece> pieces)
      : nca_(std::move(nca)), start_(start), stop_(stop), physAt_(physAt), pieces_(std::move(pieces)) {}
  int64_t size() const override { return stop_; }
  bool read(int64_t at, void* out, size_t length) override {
    if (at < start_ || !liesIn(at, length, stop_)) return false;
    uint8_t* to = static_cast<uint8_t*>(out);
    for (int64_t v = at - start_; length > 0;) {
      auto next = std::upper_bound(pieces_.begin(), pieces_.end(), v, [](int64_t x, const Piece& p) { return x < p.virt; });
      const int64_t end = next == pieces_.end() ? stop_ - start_ : next->virt;
      const size_t take = size_t(std::min<int64_t>(int64_t(length), end - v));
      if (take == 0) return false;
      const Piece* piece = next == pieces_.begin() ? nullptr : &*std::prev(next);
      if (!piece || !piece->kept) std::memset(to, 0, take);
      else if (!nca_->read(physAt_ + piece->phys + (v - piece->virt), to, take)) return false;
      v += int64_t(take), to += take, length -= take;
    }
    return true;
  }

private:
  std::shared_ptr<Source> nca_;
  int64_t start_, stop_, physAt_;
  std::vector<Piece> pieces_;
};

std::shared_ptr<Source> sparse(const std::shared_ptr<Source>& nca, const uint8_t* fs, int64_t start, int64_t stop, const uint8_t k[16]) {
  const int64_t tableAt = int64_t(le64(fs + 0x148)), tableSize = int64_t(le64(fs + 0x150)), physAt = int64_t(le64(fs + 0x168));
  if (std::memcmp(fs + 0x158, "BKTR", 4) != 0 || tableAt < 0 || physAt < 0 || tableSize > (256 << 20) || tableAt > nca->size() || physAt > nca->size() ||
      !liesIn(physAt + tableAt, size_t(tableSize), nca->size()))
    return nullptr;
  // (The table's own counter: the section's, with this number in place of its generation.)
  uint8_t nonce[8] = {};
  for (int b = 0; b < 4; ++b) nonce[b] = fs[0x147 - b];
  nonce[4] = fs[0x171], nonce[5] = fs[0x170];
  CounterSource table(nca, physAt + tableAt, tableSize, k, nonce);
  std::vector<SparseSource::Piece> pieces;
  int64_t size = 0;
  if (!bucketEntries(table, tableSize, 0x14, size, [&](const uint8_t* e) { pieces.push_back({int64_t(le64(e)), int64_t(le64(e + 8)), le32(e + 16) == 0}); }) || pieces.empty()) return nullptr;
  std::sort(pieces.begin(), pieces.end(), [](const auto& a, const auto& b) { return a.virt < b.virt; });
  return std::make_shared<SparseSource>(nca, start, stop, physAt, std::move(pieces));
}

bool contentSection(const std::shared_ptr<Source>& nca, bool packed, const std::map<std::string, std::vector<uint8_t>>& titles, bool& missing, Section& out) {
  uint8_t headerKey[32], head[0xC00];
  if (!key("header_key", 32, headerKey)) {
    missing = true;
    return false;
  }
  if (nca->size() < 0x4000 || !nca->read(0, head, sizeof head)) return false;
  decryptXts(Aes128(headerKey), Aes128(headerKey + 16), 0, 0x200, head, sizeof head);
  if (std::memcmp(head + 0x200, "NCA3", 4) != 0) {
    missing = true;
    return false;
  }
  if (le64(head + 0x210) >> 48 == 0x0400) return false;  // (Switch 1 games only: a Switch 2 game's number begins so)
  // The game itself (0) and its DLC (4, 5), not its icon, manual or meta data.
  if (head[0x205] != 0 && head[0x205] != 4 && head[0x205] != 5) return false;
  out.dlc = head[0x205] != 0;
  const int generation = std::max(head[0x206], head[0x220]);
  const int revision = generation ? generation - 1 : 0;
  uint8_t k[16];
  bool zero = true;
  for (int i = 0; i < 16; ++i) zero = zero && head[0x230 + i] == 0;
  if (zero) {
    uint8_t area[16];
    if (!revisionKey(head[0x207] == 1 ? "key_area_key_ocean" : head[0x207] == 2 ? "key_area_key_system" : "key_area_key_application", revision, area)) {
      missing = true;
      return false;
    }
    Aes128(area).decrypt(head + 0x300 + 32, k);
  } else {
    const auto title = titles.find(std::string(reinterpret_cast<const char*>(head + 0x230), 16));
    uint8_t wrap[16];
    if (title == titles.end() || !revisionKey("titlekek", revision, wrap)) {
      missing = true;
      return false;
    }
    Aes128(wrap).decrypt(title->second.data(), k);
  }
  std::shared_ptr<Source> open = packed ? openNcz(nca) : nullptr;
  if (packed && !open) return false;
  for (int i = 0; i < 4; ++i) {
    const uint8_t* section = head + 0x240 + i * 16;
    const uint8_t* fs = head + 0x400 + i * 0x200;
    const int64_t start = int64_t(le32(section)) * 0x200, stop = int64_t(le32(section + 4)) * 0x200;
    if (start == 0 || stop <= start || fs[2] != 0 || fs[3] != 3) continue;
    out.title = le64(head + 0x210);
    out.romAt = int64_t(le64(fs + 0x90));
    out.romSize = int64_t(le64(fs + 0x98));
    out.compAt = int64_t(le64(fs + 0x178));
    out.compSize = int64_t(le64(fs + 0x180));
    if (fs[4] == 4) {
      // An update: laid over its game (patched()).
      out.patch = true;
      out.start = start, out.stop = stop;
      std::memcpy(out.fs, fs, sizeof out.fs);
      if (packed) {
        // (A .ncz holds it decrypted already.)
        out.plain = slice(open, start - 0x4000, std::min(stop - 0x4000, open->size()) - (start - 0x4000));
        return out.plain != nullptr;
      }
      if (stop > nca->size()) return false;
      out.nca = nca;
      std::memcpy(out.key, k, 16);
      for (int b = 0; b < 8; ++b) out.nonce[b] = fs[0x140 + 7 - b];
      return true;
    }
    if (fs[4] != 1 && fs[4] != 3) continue;
    std::shared_ptr<Source> data;
    if (packed) data = slice(open, start - 0x4000, std::min(stop - 0x4000, open->size()) - (start - 0x4000));
    else if (fs[4] == 1) data = slice(nca, start, std::min(stop, nca->size()) - start);
    else {
      uint8_t nonce[8];
      for (int b = 0; b < 8; ++b) nonce[b] = fs[0x140 + 7 - b];
      auto from = le64(fs + 0x150) != 0 ? sparse(nca, fs, start, stop, k) : nca;
      if (!from || stop > from->size()) return false;
      data = std::make_shared<CounterSource>(from, start, stop - start, k, nonce);
    }
    if (!data) continue;
    out.data = std::move(data);
    return true;
  }
  return false;
}

// An LZ4 block (no frame around it), to exactly [outSize] bytes.
bool lz4Block(const uint8_t* in, size_t inSize, uint8_t* out, size_t outSize) {
  size_t i = 0, o = 0;
  while (i < inSize) {
    const uint8_t token = in[i++];
    size_t literals = token >> 4;
    if (literals == 15) {
      uint8_t b;
      do {
        if (i >= inSize) return false;
        b = in[i++], literals += b;
      } while (b == 255);
    }
    if (i + literals > inSize || o + literals > outSize) return false;
    std::memcpy(out + o, in + i, literals);
    i += literals, o += literals;
    if (i >= inSize) break;  // the last literals
    if (i + 2 > inSize) return false;
    const size_t back = size_t(in[i]) | size_t(in[i + 1]) << 8;
    i += 2;
    size_t length = (token & 15) + 4;
    if ((token & 15) == 15) {
      uint8_t b;
      do {
        if (i >= inSize) return false;
        b = in[i++], length += b;
      } while (b == 255);
    }
    if (back == 0 || back > o || o + length > outSize) return false;
    for (size_t k = 0; k < length; ++k, ++o) out[o] = out[o - back];
  }
  return o == outSize;
}

// Newer games keep their files in blocks, each as it is, all zeros, or packed with LZ4, as a table says.
class CompressedSource : public BlockSource {
public:
  struct Piece { int64_t virt, phys; uint8_t type; uint32_t physSize; };
  CompressedSource(std::shared_ptr<Source> data, int64_t size, std::vector<Piece> pieces)
      : BlockSource(size, 64 << 10, 16), data_(std::move(data)), pieces_(std::move(pieces)) {}

protected:
  bool load(int64_t number, uint8_t* out) override {
    const int64_t at = number * block_;
    const size_t length = size_t(std::min<int64_t>(block_, size_ - at));
    for (size_t done = 0; done < length;) {
      const int64_t v = at + int64_t(done);
      auto next = std::upper_bound(pieces_.begin(), pieces_.end(), v, [](int64_t x, const Piece& p) { return x < p.virt; });
      if (next == pieces_.begin()) return false;
      const Piece& piece = *std::prev(next);
      const int64_t end = next == pieces_.end() ? size_ : next->virt;
      const size_t take = size_t(std::min<int64_t>(int64_t(length - done), end - v));
      if (take == 0) return false;
      if (piece.type == 0) {
        if (!data_->read(piece.phys + (v - piece.virt), out + done, take)) return false;
      } else if (piece.type == 1) {
        std::memset(out + done, 0, take);
      } else if (piece.type == 3) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (unpackedAt_ != piece.virt) {
          const int64_t whole = end - piece.virt;
          if (whole <= 0 || whole > (64 << 20) || piece.physSize > (64u << 20)) return false;
          packed_.resize(piece.physSize);
          unpacked_.resize(size_t(whole));
          unpackedAt_ = -1;
          if (!data_->read(piece.phys, packed_.data(), packed_.size()) || !lz4Block(packed_.data(), packed_.size(), unpacked_.data(), unpacked_.size())) return false;
          unpackedAt_ = piece.virt;
        }
        std::memcpy(out + done, unpacked_.data() + (v - piece.virt), take);
      } else {
        return false;
      }
      done += take;
    }
    return true;
  }

private:
  std::shared_ptr<Source> data_;
  std::vector<Piece> pieces_;
  std::mutex mutex_;
  int64_t unpackedAt_ = -1;
  std::vector<uint8_t> packed_, unpacked_;
};

template <typename Each>
bool bucketEntries(Source& table, int64_t size, size_t entrySize, int64_t& end, Each each);

// The files' level of a section, unpacked when the section keeps it in compressed blocks.
std::shared_ptr<Source> unpacked(std::shared_ptr<Source> level, const Section& s) {
  if (!level || s.compSize <= 0) return level;
  if (s.compAt < 0 || s.compAt + s.compSize > level->size()) return nullptr;
  auto table = slice(level, s.compAt, s.compSize);
  std::vector<CompressedSource::Piece> pieces;
  int64_t size = 0;
  if (!table || !bucketEntries(*table, s.compSize, 0x18, size, [&](const uint8_t* e) {
        pieces.push_back({int64_t(le64(e)), int64_t(le64(e + 8)), e[16], le32(e + 20)});
      }))
    return nullptr;
  if (pieces.empty() || size <= 0) return nullptr;
  std::sort(pieces.begin(), pieces.end(), [](const auto& a, const auto& b) { return a.virt < b.virt; });
  return std::make_shared<CompressedSource>(std::move(level), size, std::move(pieces));
}

std::shared_ptr<Source> romOf(const Section& s) {
  if (!s.data || s.romAt < 0 || s.romAt >= s.data->size()) return nullptr;
  return unpacked(slice(s.data, s.romAt, std::min<int64_t>(s.romSize, s.data->size() - s.romAt)), s);
}

// A bucket tree (BKTR): a node saying where each set of entries begins, then the sets, 0x4000 bytes each.
template <typename Each>
bool bucketEntries(Source& table, int64_t size, size_t entrySize, int64_t& end, Each each) {
  constexpr size_t kNode = 0x4000;
  std::vector<uint8_t> node(kNode);
  if (size < int64_t(2 * kNode) || !table.read(0, node.data(), kNode)) return false;
  const uint32_t sets = le32(node.data() + 4);
  end = int64_t(le64(node.data() + 8));
  if (sets == 0 || sets > (kNode - 16) / 8 || int64_t(sets + 1) * int64_t(kNode) > size) return false;
  std::vector<uint8_t> set(kNode);
  for (uint32_t s = 0; s < sets; ++s) {
    if (!table.read(int64_t(s + 1) * int64_t(kNode), set.data(), kNode)) return false;
    const uint32_t count = le32(set.data() + 4);
    if (16 + size_t(count) * entrySize > kNode) return false;
    for (uint32_t e = 0; e < count; ++e) each(set.data() + 16 + e * entrySize);
  }
  return true;
}

// An update laid over its game: its file system is made of pieces of the game's and pieces of its own, as the first
// table says; its own are encrypted with a counter that also holds a number the second table gives for each stretch.
class PatchSource : public BlockSource {
public:
  struct Piece { int64_t virt, phys; bool own; };
  struct Stretch { int64_t at; uint32_t generation; };
  PatchSource(std::shared_ptr<Source> game, const Section& update, int64_t size, std::vector<Piece> pieces, std::vector<Stretch> stretches)
      : BlockSource(size, 64 << 10, 8), game_(std::move(game)), nca_(update.nca), plain_(update.plain), start_(update.start), length_(update.stop - update.start),
        aes_(update.key), pieces_(std::move(pieces)), stretches_(std::move(stretches)) { std::memcpy(nonce_, update.nonce, 8); }

protected:
  bool load(int64_t number, uint8_t* out) override {
    const int64_t at = number * block_;
    const size_t length = size_t(std::min<int64_t>(block_, size_ - at));
    for (size_t done = 0; done < length;) {
      const int64_t v = at + int64_t(done);
      auto next = std::upper_bound(pieces_.begin(), pieces_.end(), v, [](int64_t x, const Piece& p) { return x < p.virt; });
      if (next == pieces_.begin()) return false;
      const Piece& piece = *std::prev(next);
      const int64_t end = next == pieces_.end() ? size_ : next->virt;
      const size_t take = size_t(std::min<int64_t>(int64_t(length - done), end - v));
      const int64_t phys = piece.phys + (v - piece.virt);
      if (take == 0) return false;
      if (!(piece.own ? own(phys, out + done, take) : game_->read(phys, out + done, take))) return false;
      done += take;
    }
    return true;
  }

private:
  bool own(int64_t at, uint8_t* out, size_t length) {
    if (plain_) return plain_->read(at, out, length);
    while (length > 0) {
      auto next = std::upper_bound(stretches_.begin(), stretches_.end(), at, [](int64_t x, const Stretch& s) { return x < s.at; });
      if (next == stretches_.begin()) return false;
      const uint32_t generation = std::prev(next)->generation;
      const int64_t end = next == stretches_.end() ? length_ : next->at;
      if (end <= at) return false;
      const size_t take = size_t(std::min<int64_t>(int64_t(length), end - at));
      if (!liesIn(start_ + at, take, nca_->size())) return false;
      const int64_t from = (start_ + at) & ~int64_t(15), to = (start_ + at + int64_t(take) + 15) & ~int64_t(15);
      buffer_.resize(size_t(to - from));
      if (!nca_->read(from, buffer_.data(), buffer_.size())) return false;
      uint8_t counter[16];
      std::memcpy(counter, nonce_, 4);
      for (int i = 0; i < 4; ++i) counter[4 + i] = uint8_t(generation >> (24 - 8 * i));
      uint64_t place = uint64_t(from) >> 4;
      for (int i = 15; i >= 8; --i, place >>= 8) counter[i] = uint8_t(place);
      aes_.cryptCtr(counter, buffer_.data(), buffer_.size());
      std::memcpy(out, buffer_.data() + (start_ + at - from), take);
      at += int64_t(take), out += take, length -= take;
    }
    return true;
  }
  std::shared_ptr<Source> game_, nca_, plain_;
  int64_t start_, length_;
  Aes128 aes_;
  uint8_t nonce_[8];
  std::vector<Piece> pieces_;
  std::vector<Stretch> stretches_;
  std::vector<uint8_t> buffer_;
};

std::shared_ptr<Source> patched(const Section& game, const Section& update) {
  const uint8_t* fs = update.fs;
  if (!game.data || std::memcmp(fs + 0x110, "BKTR", 4) != 0 || std::memcmp(fs + 0x130, "BKTR", 4) != 0) return nullptr;
  const int64_t piecesAt = int64_t(le64(fs + 0x100)), piecesSize = int64_t(le64(fs + 0x108));
  const int64_t stretchesAt = int64_t(le64(fs + 0x120)), stretchesSize = int64_t(le64(fs + 0x128));
  const int64_t length = update.plain ? update.plain->size() : update.stop - update.start;
  if (piecesAt < 0 || stretchesAt < 0 || piecesAt + piecesSize > length || stretchesAt + stretchesSize > length || piecesSize > (256 << 20) || stretchesSize > (256 << 20)) return nullptr;
  // (The tables are encrypted as the rest of the section is, but in a .ncz.)
  std::shared_ptr<Source> pieceTable, stretchTable;
  if (update.plain) {
    pieceTable = slice(update.plain, piecesAt, piecesSize);
  } else {
    pieceTable = std::make_shared<CounterSource>(update.nca, update.start + piecesAt, piecesSize, update.key, update.nonce);
    stretchTable = std::make_shared<CounterSource>(update.nca, update.start + stretchesAt, stretchesSize, update.key, update.nonce);
  }
  std::vector<PatchSource::Piece> pieces;
  std::vector<PatchSource::Stretch> stretches;
  int64_t size = 0, stretched = 0;
  if (!pieceTable || !bucketEntries(*pieceTable, piecesSize, 0x14, size, [&](const uint8_t* e) { pieces.push_back({int64_t(le64(e)), int64_t(le64(e + 8)), le32(e + 16) != 0}); })) return nullptr;
  if (stretchTable && !bucketEntries(*stretchTable, stretchesSize, 0x10, stretched, [&](const uint8_t* e) { stretches.push_back({int64_t(le64(e)), le32(e + 12)}); })) return nullptr;
  if (pieces.empty() || (!update.plain && stretches.empty()) || size <= 0) return nullptr;
  std::sort(pieces.begin(), pieces.end(), [](const auto& a, const auto& b) { return a.virt < b.virt; });
  std::sort(stretches.begin(), stretches.end(), [](const auto& a, const auto& b) { return a.at < b.at; });
  if (pieces.front().virt != 0 || update.romAt < 0 || update.romAt >= size) return nullptr;
  auto over = std::make_shared<PatchSource>(game.data, update, size, std::move(pieces), std::move(stretches));
  return unpacked(slice(over, update.romAt, std::min<int64_t>(update.romSize, size - update.romAt)), update);
}


} // namespace

void setSwitchKeys(const std::string& text) {
  std::map<std::string, std::vector<uint8_t>> found;
  size_t at = 0;
  while (at < text.size()) {
    size_t end = text.find('\n', at);
    if (end == std::string::npos) end = text.size();
    const std::string line = text.substr(at, end - at);
    at = end + 1;
    const size_t equals = line.find('=');
    if (equals == std::string::npos) continue;
    std::string name, hex;
    for (char c : line.substr(0, equals)) if (!std::isspace(static_cast<unsigned char>(c))) name += char(std::tolower(static_cast<unsigned char>(c)));
    for (char c : line.substr(equals + 1)) if (std::isxdigit(static_cast<unsigned char>(c))) hex += c;
    std::vector<uint8_t> bytes;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) bytes.push_back(uint8_t(std::stoi(hex.substr(i, 2), nullptr, 16)));
    if (!name.empty() && !bytes.empty()) found[name] = std::move(bytes);
  }
  std::lock_guard<std::mutex> lock(keysMutex);
  for (auto& [name, bytes] : found) keys[name] = std::move(bytes);
}

namespace {

std::mutex companionsMutex;
std::map<std::string, std::vector<std::string>> companionFiles;

std::string forwardSlashes(std::string path) {
  std::replace(path.begin(), path.end(), '\\', '/');
  return path;
}

// The content files of a .nsp / .nsz (PFS0) or of a game card's secure part (.xci / .xcz).
std::vector<Entry> partsOf(Source& image) {
  uint8_t head[0x200];
  if (image.size() < 0x1000 || !image.read(0, head, sizeof head)) return {};
  if (std::memcmp(head, "PFS0", 4) == 0) return archive(image, 0);
  if (std::memcmp(head + 0x100, "HEAD", 4) == 0) {
    for (const Entry& part : archive(image, int64_t(le64(head + 0x130)))) {
      if (part.path == "secure") return archive(image, part.offset);
    }
  }
  return {};
}

} // namespace

void setSwitchCompanions(const std::string& game, const std::vector<std::string>& files) {
  std::lock_guard<std::mutex> lock(companionsMutex);
  if (files.empty()) companionFiles.erase(forwardSlashes(game));
  else companionFiles[forwardSlashes(game)] = files;
}

namespace {

// A file of a .nup kept packed with zstd (one frame): unpacked whole the first time it is read.
class NupPackedSource : public Source {
public:
  NupPackedSource(std::shared_ptr<Source> image, int64_t at, int64_t packed, int64_t size) : image_(std::move(image)), at_(at), packed_(packed), size_(size) {}
  int64_t size() const override { return size_; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size_)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (bytes_.empty() && size_ > 0) {
      std::vector<uint8_t> packed(static_cast<size_t>(packed_));
      if (!image_->read(at_, packed.data(), packed.size())) return false;
      std::vector<uint8_t> out(static_cast<size_t>(size_));
      const size_t made = ZSTD_decompress(out.data(), out.size(), packed.data(), packed.size());
      if (ZSTD_isError(made) || made != out.size()) return false;
      bytes_ = std::move(out);
    }
    std::memcpy(destination, bytes_.data() + offset, length);
    return true;
  }

private:
  std::shared_ptr<Source> image_;
  int64_t at_, packed_, size_;
  std::mutex mutex_;
  std::vector<uint8_t> bytes_;
};

} // namespace

// A .nup: Peanuts Native's and Banana Native's own game file (peanuts-native, android/.../Nup.java and NUP.md, format 1).
// The game's files lie in it as they are, or packed with zstd, behind a table of contents: no keys are needed. Its newest
// update's files are used (an update's tree in a .nup is the whole game), the base's for any the update lacks, and each
// add-on's under dlc/<number>/, as for the other Switch files.
std::unique_ptr<Container> openNup(const std::shared_ptr<Source>& image) {
  uint8_t head[0x80];
  if (image->size() < 0x100 || !image->read(0, head, sizeof head) || std::memcmp(head, "NUP\x01", 4) != 0) return nullptr;
  const uint64_t tocAt = le64(head + 8), tocSize = le64(head + 0x10), blob = le64(head + 0x38);
  const uint32_t count = le32(head + 0x48);
  if (tocAt < 0x80 || tocSize < 0x30 || tocSize > (1ull << 31) || !liesIn(int64_t(tocAt), tocSize, image->size()) || count < 1 || count > 65536 || 0x30 + 0x40ull * count > tocSize) return nullptr;
  std::vector<uint8_t> toc(static_cast<size_t>(tocSize));
  if (!image->read(int64_t(tocAt), toc.data(), toc.size()) || std::memcmp(toc.data(), "TOC\x01", 4) != 0) return nullptr;
  const uint64_t dirs = le64(&toc[8]), files = le64(&toc[0x10]), poolAt = le64(&toc[0x18]), poolSize = le64(&toc[0x20]);
  const uint64_t dirsAt = 0x30 + 0x40ull * count, filesAt = dirsAt + 0x18 * dirs, kidsAt = filesAt + 0x50 * files;
  if (dirs > tocSize / 0x18 || files > tocSize / 0x50 || kidsAt > poolAt || poolAt > tocSize || poolSize > tocSize - poolAt) return nullptr;
  auto name = [&](const uint8_t* rec) {
    const uint32_t at = le32(rec), length = le32(rec + 4);
    if (uint64_t(at) + length > poolSize) return std::string();
    return length ? std::string(reinterpret_cast<const char*>(&toc[size_t(poolAt + at)]), std::min<uint32_t>(length, 1024)) : std::string();
  };
  struct Packed { int64_t at, packed; };
  std::map<std::string, Packed> packed;  // (by the path given out)
  size_t steps = 0;  // (a folder that holds itself twice, in a damaged file, would be walked for ever)
  std::function<void(uint32_t, const std::string&, std::map<std::string, Entry>&, int)> walk = [&](uint32_t dir, const std::string& under,
                                                                                                    std::map<std::string, Entry>& out, int depth) {
    if (dir >= dirs || depth > 64) return;
    const uint8_t* d = &toc[size_t(dirsAt + 0x18ull * dir)];
    const uint32_t first = le32(d + 8), kids = le32(d + 12);
    if (kidsAt + 4ull * (uint64_t(first) + kids) > poolAt) return;
    for (uint32_t k = 0; k < kids; ++k) {
      if (++steps > 4000000) return;
      const uint32_t id = le32(&toc[size_t(kidsAt + 4ull * (uint64_t(first) + k))]);
      if (id < dirs) {
        walk(id, under + name(&toc[size_t(dirsAt + 0x18ull * id)]) + "/", out, depth + 1);
        continue;
      }
      if (id - dirs >= files) continue;
      const uint8_t* f = &toc[size_t(filesAt + 0x50ull * (id - dirs))];
      const int64_t size = int64_t(le64(f + 8)), at = int64_t(le64(f + 0x10)), stored = int64_t(le64(f + 0x18));
      const int codec = f[0x40];
      if (codec > 1 || size < 0 || stored < 0 || (stored > 0 && (uint64_t(at) < blob || !liesIn(at, uint64_t(stored), image->size())))) continue;
      if (codec == 0 && stored != size) continue;
      if (codec == 1 && size > (int64_t(1) << 31)) continue;  // (unpacked whole, into memory)
      const std::string path = under + name(f);
      out[path] = {path, at, size};
      if (codec == 1) packed[path] = {at, stored};
    }
  };
  struct Package { uint64_t title; uint32_t rom, version; int kind; };
  std::vector<Package> packages;
  int own = 15;  // (the file's own program: the lowest among its base and update packages)
  for (uint32_t i = 0; i < count; ++i) {
    const uint8_t* p = &toc[0x30 + 0x40 * size_t(i)];
    packages.push_back({le64(p), le32(p + 0x10), le32(p + 0x14), p[0x18]});
    if (p[0x18] <= 1) own = std::min(own, int(le64(p) & 0xF));
  }
  const Package* base = nullptr;
  const Package* newest = nullptr;
  for (const Package& p : packages) {
    if (p.kind > 1 || int(p.title & 0xF) != own) continue;
    if (p.kind == 0 && !base) base = &p;
    if (p.kind == 1 && (!newest || p.version > newest->version)) newest = &p;
  }
  std::map<std::string, Entry> tree;
  if (newest && newest->rom != 0xFFFFFFFFu) walk(newest->rom, "", tree, 0);
  if (base && base->rom != 0xFFFFFFFFu) {
    std::map<std::string, Entry> under;
    walk(base->rom, "", under, 0);
    for (auto& [path, e] : under) tree.emplace(path, e);
  }
  const uint64_t game = (base ? base->title : newest ? newest->title : 0) & ~uint64_t(0xFFF);
  std::vector<const Package*> dlcs;
  for (const Package& p : packages) if (p.kind == 2 && p.rom != 0xFFFFFFFFu && (p.title & ~uint64_t(0xFFF)) - 0x1000 == game) dlcs.push_back(&p);
  std::sort(dlcs.begin(), dlcs.end(), [](const Package* a, const Package* b) { return a->title < b->title; });
  for (const Package* dlc : dlcs) {
    std::map<std::string, Entry> found;
    char prefix[32];
    std::snprintf(prefix, sizeof prefix, "dlc/%03X/", unsigned(dlc->title & 0xFFF));
    walk(dlc->rom, prefix, found, 0);
    tree.insert(found.begin(), found.end());
  }
  std::vector<Entry> list;
  list.reserve(tree.size());
  for (auto& [path, e] : tree) list.push_back(e);
  const char* format = newest ? (dlcs.empty() ? "Nintendo Switch .nup (with its update)" : "Nintendo Switch .nup (with its update and DLC)")
                              : (dlcs.empty() ? "Nintendo Switch .nup" : "Nintendo Switch .nup (with its DLC)");
  if (packed.empty()) return std::make_unique<ListedContainer>(format, image, std::move(list));
  auto opener = [image, packed](const Entry& e) -> std::shared_ptr<Source> {
    const auto found = packed.find(e.path);
    if (found == packed.end()) return slice(image, e.offset, e.size);
    return std::make_shared<NupPackedSource>(image, found->second.at, found->second.packed, e.size);
  };
  return std::make_unique<ListedContainer>(format, image, std::move(list), opener, image);
}

std::unique_ptr<Container> openSwitch(const std::shared_ptr<Source>& image, const std::string& path) {
  struct File {
    std::shared_ptr<Source> image;
    std::vector<Entry> parts;
    bool companion;
  };
  std::vector<File> files;
  if (auto parts = partsOf(*image); !parts.empty()) files.push_back({image, std::move(parts), false});
  if (files.empty()) return nullptr;
  // The game's update and DLC in files of their own, as the app found them beside it.
  std::vector<std::string> others;
  {
    std::lock_guard<std::mutex> lock(companionsMutex);
    const auto found = companionFiles.find(forwardSlashes(path));
    if (found != companionFiles.end()) others = found->second;
  }
  for (const std::string& other : others) {
    auto source = openFile(other);
    auto parts = source ? partsOf(*source) : std::vector<Entry>{};
    if (!parts.empty()) files.push_back({source, std::move(parts), true});
  }
  // Title keys ride along in tickets.
  std::map<std::string, std::vector<uint8_t>> titles;
  for (const File& file : files) {
    for (const Entry& part : file.parts) {
      uint8_t ticket[0x2C0];
      if (!hasSuffix(part.path, ".tik") || part.size < int64_t(sizeof ticket) || !file.image->read(part.offset, ticket, sizeof ticket)) continue;
      titles[std::string(reinterpret_cast<const char*>(ticket + 0x2A0), 16)] = std::vector<uint8_t>(ticket + 0x180, ticket + 0x190);
    }
  }
  bool missing = false;
  std::vector<Section> games, updates, dlcs;
  for (File& file : files) {
    std::sort(file.parts.begin(), file.parts.end(), [](const Entry& a, const Entry& b) { return a.size > b.size; });
    for (const Entry& part : file.parts) {
      const bool packed = hasSuffix(part.path, ".ncz");
      if (!packed && !hasSuffix(part.path, ".nca")) continue;
      auto content = slice(file.image, part.offset, part.size);
      Section s;
      if (!content || !contentSection(content, packed, titles, missing, s)) continue;
      s.companion = file.companion;
      if (s.patch) updates.push_back(std::move(s));
      else if (s.dlc) dlcs.push_back(std::move(s));
      else if (!file.companion) games.push_back(std::move(s));
    }
  }
  // The game, with its update laid over it (from a file of its own before one in the game's file: the app hands over
  // only one newer than that), so what the update added is there too.
  std::stable_sort(updates.begin(), updates.end(), [](const Section& a, const Section& b) { return a.companion > b.companion; });
  std::shared_ptr<Source> data;
  std::vector<Entry> list;
  uint64_t title = 0;
  bool updated = false;
  for (const Section& game : games) {
    for (const Section& update : updates) {
      if ((game.title & ~uint64_t(0xFFF)) != (update.title & ~uint64_t(0xFFF))) continue;
      auto over = patched(game, update);
      std::vector<Entry> found;
      if (over && romFiles(over, found)) {
        data = over, list = std::move(found), title = game.title, updated = true;
        break;
      }
    }
    if (data) break;
    auto plain = romOf(game);
    std::vector<Entry> found;
    if (plain && romFiles(plain, found)) {
      data = plain, list = std::move(found), title = game.title;
      break;
    }
  }
  if (!data) return std::make_unique<ListedContainer>(missing ? "Nintendo Switch (keys missing)" : "Nintendo Switch", image, std::vector<Entry>{});
  // Its DLC (each once, in the order of their numbers): their files under dlc/<number>/.
  std::sort(dlcs.begin(), dlcs.end(), [](const Section& a, const Section& b) { return a.title < b.title; });
  std::vector<std::pair<std::string, std::shared_ptr<Source>>> extra;
  uint64_t last = 0;
  for (const Section& dlc : dlcs) {
    if (dlc.title == last || ((dlc.title & ~uint64_t(0xFFF)) - 0x1000) != (title & ~uint64_t(0xFFF))) continue;
    auto rom = romOf(dlc);
    std::vector<Entry> found;
    if (!rom || !romFiles(rom, found)) continue;
    last = dlc.title;
    char prefix[32];
    std::snprintf(prefix, sizeof prefix, "dlc/%03X/", unsigned(dlc.title & 0xFFF));
    for (Entry& e : found) e.path = prefix + e.path;
    list.insert(list.end(), found.begin(), found.end());
    extra.emplace_back(prefix, rom);
  }
  if (extra.empty()) return std::make_unique<ListedContainer>(updated ? "Nintendo Switch (with its update)" : "Nintendo Switch", data, std::move(list));
  auto opener = [data, extra](const Entry& e) -> std::shared_ptr<Source> {
    for (const auto& [prefix, rom] : extra)
      if (e.path.compare(0, prefix.size(), prefix) == 0) return slice(rom, e.offset, e.size);
    return slice(data, e.offset, e.size);
  };
  return std::make_unique<ListedContainer>(updated ? "Nintendo Switch (with its update and DLC)" : "Nintendo Switch (with its DLC)", data, std::move(list),
                                           opener, data);
}

} // namespace gamemusic
