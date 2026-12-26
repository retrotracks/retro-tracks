// Konami's streams (Kojima's studio: Metal Gear Solid 2 and 3, Zone of the Enders 2): music, speech and the pictures'
// text run side by side in one big file, cut into blocks. Each block says in 16 bytes what it is, how long it is and
// when it is wanted; a stream begins on a sector with a list of the kinds in it, and ends with a block of kind F0.
// Here the blocks of sound are put back together. "<file>/@<from>-<length>.kcej.genh" (PlayStation sound) or ".mta".
#include "psadpcm.h"
#include "readers.h"

#include <algorithm>
#include <cstring>

namespace gamemusic {

namespace {

struct Blocks {
  struct Piece { int64_t starts, lies; };
  std::vector<Piece> pieces;
  int64_t size = 0, until = 0;  // of the sound; where the stream ends
  uint32_t kind = 0;
  uint8_t head[16] = {};
  bool good = false;
};

// Worth keeping, as the first block of sound tells: stereo, or one channel for more than twenty seconds.
bool worth(uint32_t kind, const uint8_t* head) {
  if (kind == 0x110001) return std::memcmp(head, "MTAF", 4) == 0;
  const int channels = head[8], rate = be16(head + 6);
  return kind == 1 && head[10] == 0 && rate >= 8000 && rate <= 48000 && (channels == 2 || (channels == 1 && be32(head) > uint32_t(rate) * 16 / 28 * 20));
}

Blocks blocksOf(Source& file, int64_t at, int64_t limit) {
  Blocks all;
  uint8_t h[48];
  for (int n = 0; n < 200000 && at + 16 <= limit; ++n) {
    const size_t some = size_t(std::min<int64_t>(sizeof h, limit - at));
    if (!file.read(at, h, some)) return all;
    const uint32_t kind = le32(h), size = le32(h + 4);
    if (size < 16 || size > (4 << 20) || at + int64_t(size) > limit) return all;
    if ((kind & 0xFFFF) == 1 && (!all.kind || kind == all.kind)) {
      const bool first = !all.kind;
      all.kind = kind;
      // PlayStation sound has a head of its own first: bytes in all, loudness, speed, channels, how it is packed.
      if (first) std::memcpy(all.head, h + 16, 16);
      if (first && ((kind == 1 && size != 32) || !worth(kind, all.head))) return all;
      if (!first || kind != 1) all.pieces.push_back({all.size, at + 16}), all.size += size - 16;
    }
    at += size;
    if (kind == 0xF0) return all.until = at, all.good = !all.pieces.empty(), all;
  }
  return all;
}

class WovenSource : public Source {
public:
  WovenSource(std::shared_ptr<Source> file, Blocks blocks) : file_(std::move(file)), all_(std::move(blocks)) {}
  int64_t size() const override { return all_.size; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, all_.size)) return false;
    auto* out = static_cast<uint8_t*>(destination);
    auto it = std::upper_bound(all_.pieces.begin(), all_.pieces.end(), offset, [](int64_t o, const Blocks::Piece& p) { return o < p.starts; });
    for (--it; length > 0; ++it) {
      const int64_t end = it + 1 == all_.pieces.end() ? all_.size : (it + 1)->starts;
      const size_t take = size_t(std::min<int64_t>(int64_t(length), end - offset));
      if (!file_->read(it->lies + offset - it->starts, out, take)) return false;
      out += take, offset += int64_t(take), length -= take;
    }
    return true;
  }

private:
  std::shared_ptr<Source> file_;
  Blocks all_;
};

} // namespace

bool isBlocked(const std::string& path) {
  return madeUp(path, true) != std::string::npos && (hasSuffix(path, ".kcej.genh") || hasSuffix(path, ".mta"));
}

int64_t blockedLength(Source& file, int64_t at, const uint8_t* h, const char*& kind) {
  if (le32(h) != 16 || le32(h + 4) != 16 || le32(h + 8) != 0 || at % 2048 != 0) return 0;
  const Blocks all = blocksOf(file, at, file.size());
  if (!all.good) return 0;
  kind = all.kind == 1 ? ".kcej.genh" : ".mta";
  return all.until - at;
}

std::shared_ptr<Source> openBlocked(const std::shared_ptr<Source>& file, int64_t at, int64_t size) {
  Blocks all = blocksOf(*file, at, std::min(file->size(), at + size));
  if (!all.good) return nullptr;
  RawSound sound;
  sound.codec = 'p', sound.rate = be16(all.head + 6), sound.channels = all.head[8], sound.block = 2048;
  const bool plain = all.kind == 1;
  sound.size = std::min<int64_t>(all.size, be32(all.head));
  auto blocks = std::make_shared<WovenSource>(file, std::move(all));
  return plain ? openRaw(blocks, sound) : blocks;
}

} // namespace gamemusic
