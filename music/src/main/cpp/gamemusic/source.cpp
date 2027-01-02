#include "internal.h"

#include <algorithm>
#include <cctype>
#include <cstdio>

#ifdef _WIN32
#include <io.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace gamemusic {

namespace {

class FileSource : public Source {
public:
  FileSource(FILE* file, int64_t size) : file_(file), size_(size) {}
  ~FileSource() override { std::fclose(file_); }
  int64_t size() const override { return size_; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size_)) return false;
    if (scanStopped()) return false;  // Stop, on a thread that looks through games
#ifdef _WIN32
    // A big game on a hard drive: once several small reads fall into one stretch of four megabytes, or it follows the
    // last such stretch, the whole of it is fetched at once, so that the drive does not travel for every few kilobytes.
    if (size_ >= (64 << 20) && length < (1 << 20)) {
      auto* out = static_cast<uint8_t*>(destination);
      while (length > 0) {
        const int64_t which = offset / kStretch;
        const size_t in = size_t(offset % kStretch), take = std::min(length, size_t(kStretch) - in);
        Stretch* here = nullptr;
        for (Stretch& s : stretches_) if (s.which == which) here = &s;
        if (!here) {
          Stretch* oldest = &stretches_[0];
          for (Stretch& s : stretches_) if (s.used < oldest->used) oldest = &s;
          *oldest = {which, 0, 0, std::move(oldest->bytes)};
          oldest->bytes.clear();
          here = oldest;
        }
        here->used = ++clock_;
        if (here->bytes.empty() && (++here->asked > 3 || which == last_ + 1)) {
          here->bytes.resize(size_t(std::min(kStretch, size_ - which * kStretch)));
          if (!direct(which * kStretch, here->bytes.data(), here->bytes.size())) return here->bytes.clear(), false;
          last_ = which;
        }
        if (here->bytes.empty()) {
          if (!direct(offset, out, take)) return false;
        } else {
          std::memcpy(out, &here->bytes[in], take);
        }
        out += take, offset += int64_t(take), length -= take;
      }
      return true;
    }
#endif
    return direct(offset, destination, length);
  }

private:
  bool direct(int64_t offset, void* destination, size_t length) {
#ifdef _WIN32
    if (_fseeki64(file_, offset, SEEK_SET) != 0) return false;
#else
    if (fseeko(file_, offset, SEEK_SET) != 0) return false;
#endif
    return std::fread(destination, 1, length, file_) == length;
  }
  FILE* file_;
  int64_t size_;
#ifdef _WIN32
  static constexpr int64_t kStretch = 4 << 20;
  struct Stretch {
    int64_t which = -1;
    uint64_t used = 0;
    int asked = 0;
    std::vector<uint8_t> bytes;
  };
  Stretch stretches_[6];
  uint64_t clock_ = 0;
  int64_t last_ = -2;
#endif
};

#ifndef _WIN32
class DescriptorSource : public Source {
public:
  DescriptorSource(int fd, int64_t size) : fd_(fd), size_(size) {}
  ~DescriptorSource() override { close(fd_); }
  int64_t size() const override { return size_; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size_)) return false;
    if (scanStopped()) return false;  // Stop, on a thread that looks through games
    auto* out = static_cast<uint8_t*>(destination);
    while (length > 0) {
      const ssize_t count = pread(fd_, out, length, offset);
      if (count <= 0) return false;
      out += count;
      offset += count;
      length -= size_t(count);
    }
    return true;
  }

private:
  int fd_;
  int64_t size_;
};
#endif

class SliceSource : public Source {
public:
  SliceSource(std::shared_ptr<Source> parent, int64_t offset, int64_t size)
      : parent_(std::move(parent)), offset_(offset), size_(size) {}
  int64_t size() const override { return size_; }
  bool read(int64_t offset, void* destination, size_t length) override {
    if (!liesIn(offset, length, size_)) return false;
    return parent_->read(offset_ + offset, destination, length);
  }

private:
  std::shared_ptr<Source> parent_;
  int64_t offset_;
  int64_t size_;
};

std::string folded(const std::string& path) {
  std::string out;
  out.reserve(path.size());
  for (char c : path) out += c == '\\' ? '/' : char(std::tolower(static_cast<unsigned char>(c)));
  while (!out.empty() && out.front() == '/') out.erase(out.begin());
  return out;
}

} // namespace

std::shared_ptr<Source> openFile(const std::string& path) {
  FILE* file = std::fopen(path.c_str(), "rb");
  if (!file) return nullptr;
#ifdef _WIN32
  _fseeki64(file, 0, SEEK_END);
  const int64_t size = _ftelli64(file);
#else
  fseeko(file, 0, SEEK_END);
  const int64_t size = ftello(file);
#endif
  if (size <= 0) {
    std::fclose(file);
    return nullptr;
  }
  return std::make_shared<FileSource>(file, size);
}

std::shared_ptr<Source> openDescriptor(int fd) {
#ifdef _WIN32
  (void)fd;
  return nullptr;
#else
  struct stat info {};
  if (fstat(fd, &info) != 0 || info.st_size <= 0) {
    close(fd);
    return nullptr;
  }
  return std::make_shared<DescriptorSource>(fd, info.st_size);
#endif
}

std::shared_ptr<Source> slice(std::shared_ptr<Source> parent, int64_t offset, int64_t size) {
  if (!parent || size < 0 || !liesIn(offset, uint64_t(size), parent->size())) return nullptr;
  return std::make_shared<SliceSource>(std::move(parent), offset, size);
}

const Entry* Container::find(const std::string& path) const {
  return findFolded(folded(path));
}

std::vector<Entry> Container::under(const std::string& folder) const {
  std::vector<Entry> out;
  for (const Entry& e : files()) if (e.path.compare(0, folder.size(), folder) == 0) out.push_back(e);
  return out;
}

const Entry* Container::findFolded(const std::string& path) const {
  for (const auto& entry : files()) {
    if (folded(entry.path) == path) return &entry;
  }
  return nullptr;
}

const Entry* ListedContainer::findFolded(const std::string& path) const {
  std::call_once(indexReady_, [this] {
    std::unordered_map<std::string, size_t> index;
    index.reserve(files_.size());
    for (size_t i = 0; i < files_.size(); ++i) index.try_emplace(folded(files_[i].path), i);
    fileIndex_ = std::move(index);
  });
  const auto found = fileIndex_.find(path);
  return found == fileIndex_.end() ? nullptr : &files_[found->second];
}

} // namespace gamemusic
