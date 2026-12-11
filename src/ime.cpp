#include "ime.h"

#include <cstdint>
#include <cstring>
#include <fstream>

namespace ime {

namespace {
constexpr const char* kMagic = "PIN1";
}

bool Engine::load(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  f.seekg(0, std::ios::end);
  std::streamoff total = f.tellg();
  if (total < 8 || total > 32 * 1024 * 1024) return false;
  f.seekg(0, std::ios::beg);

  char magic[4];
  f.read(magic, 4);
  if (!f || std::memcmp(magic, kMagic, 4) != 0) return false;

  uint32_t count = 0;
  f.read(reinterpret_cast<char*>(&count), 4);
  if (!f || count == 0 || count > 200000) return false;

  std::vector<char> buf(static_cast<size_t>(total));
  f.seekg(0, std::ios::beg);
  f.read(buf.data(), static_cast<std::streamsize>(total));
  if (!f) return false;

  const unsigned char* p = reinterpret_cast<const unsigned char*>(buf.data()) + 8;
  const unsigned char* end = reinterpret_cast<const unsigned char*>(buf.data()) + total;
  table_.clear();
  count_ = 0;
  for (uint32_t i = 0; i < count; ++i) {
    if (p >= end) break;
    unsigned pyLen = *p++;
    if (pyLen == 0 || pyLen > 64 || p + pyLen + 1 > end) break;
    std::string py(reinterpret_cast<const char*>(p), pyLen);
    p += pyLen;
    unsigned wLen = *p++;
    if (wLen == 0 || wLen > 96 || p + wLen > end) break;
    std::string word(reinterpret_cast<const char*>(p), wLen);
    p += wLen;
    table_[py].push_back(word);
    ++count_;
  }
  ready_ = !table_.empty();
  return ready_;
}

void Engine::candidates(const std::string& pinyin, std::vector<std::string>& out,
                        std::size_t maxN) const {
  out.clear();
  if (!ready_ || pinyin.empty()) return;
  auto exact = table_.find(pinyin);
  if (exact != table_.end()) {
    for (const auto& w : exact->second) {
      out.push_back(w);
      if (out.size() >= maxN) return;
    }
  }
  // 前缀匹配：拼音可能是词的一部分（比如打进 gui 时希望看到 guimie 开头的词）
  for (auto it = table_.lower_bound(pinyin); it != table_.end(); ++it) {
    if (it->first.compare(0, pinyin.size(), pinyin) != 0) break;
    if (it == exact) continue;
    for (const auto& w : it->second) {
      out.push_back(w);
      if (out.size() >= maxN) return;
    }
  }
}

}  // namespace ime
