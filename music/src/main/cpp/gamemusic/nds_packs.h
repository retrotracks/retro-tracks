// Sound that lies packed or without a header in a DS game's own files, given as files our players know.
#pragma once

#include "internal.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace gamemusic {

struct MadeFile {
  std::string path;
  int64_t size = 0;
  std::function<std::shared_ptr<Source>()> open;
};
std::shared_ptr<Source> bytesSource(std::vector<uint8_t> bytes);
std::vector<MadeFile> dsMadeFiles(const std::shared_ptr<Source>& image, const std::vector<Entry>& files);

} // namespace gamemusic
