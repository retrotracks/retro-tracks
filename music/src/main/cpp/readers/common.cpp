#include "readers.h"

#include <algorithm>
#include <cstring>
#include <ctime>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace gamemusic {

double worked() {
#ifdef _WIN32
  FILETIME made, gone, system, own;
  GetThreadTimes(GetCurrentThread(), &made, &gone, &system, &own);
  return double(uint64_t(own.dwHighDateTime) << 32 | own.dwLowDateTime) / 1e7;
#else
  timespec t{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
  return double(t.tv_sec) + double(t.tv_nsec) / 1e9;
#endif
}

bool BlockSource::read(int64_t offset, void* destination, size_t length) {
  if (!liesIn(offset, length, size_)) return false;
  std::lock_guard<std::mutex> lock(mutex_);
  auto* out = static_cast<uint8_t*>(destination);
  while (length > 0) {
    const int64_t number = offset / block_;
    const size_t within = size_t(offset % block_);
    const size_t take = std::min(length, size_t(block_) - within);
    auto found = kept_.begin();
    while (found != kept_.end() && found->first != number) ++found;
    if (found == kept_.end()) {
      if (kept_.size() >= keep_) {
        found = std::prev(kept_.end());
      } else {
        kept_.emplace_front(-1, std::vector<uint8_t>(block_));
        found = kept_.begin();
      }
      found->first = -1;
      std::fill(found->second.begin(), found->second.end(), uint8_t(0));
      if (!load(number, found->second.data())) return false;
      found->first = number;
    }
    kept_.splice(kept_.begin(), kept_, found);
    std::memcpy(out, kept_.front().second.data() + within, take);
    out += take;
    offset += int64_t(take);
    length -= take;
  }
  return true;
}

std::string lowerCase(std::string text) {
  for (char& c : text) if (c >= 'A' && c <= 'Z') c = char(c + 32);
  return text;
}

bool hasSuffix(const std::string& text, const char* suffix) {
  const size_t n = std::strlen(suffix);
  return text.size() >= n && lowerCase(text.substr(text.size() - n)) == suffix;
}

size_t madeUp(const std::string& path, bool first) {
  auto is = [&](size_t at) {
    const size_t next = at + 2;
    if (next < path.size() && path[next] >= '0' && path[next] <= '9') return true;
    for (const char* kind : {"chip~", "song~", "score~", "join~", "film~", "both~"}) if (path.compare(next, std::char_traits<char>::length(kind), kind) == 0) return true;
    return false;
  };
  size_t at = first ? path.find("/@") : path.rfind("/@");
  while (at != std::string::npos && !is(at)) {
    if (!first && at == 0) return std::string::npos;
    at = first ? path.find("/@", at + 2) : path.rfind("/@", at - 1);
  }
  return at;
}

std::string extensionOf(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  const size_t dot = path.find_last_of('.');
  if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return {};
  return lowerCase(path.substr(dot + 1));
}

namespace {
std::mutex folderMutex;
std::string folder;
} // namespace

void setCacheFolder(const std::string& path) {
  std::lock_guard<std::mutex> lock(folderMutex);
  folder = path;
}

std::string cacheFolder() {
  std::lock_guard<std::mutex> lock(folderMutex);
  return folder;
}

} // namespace gamemusic
