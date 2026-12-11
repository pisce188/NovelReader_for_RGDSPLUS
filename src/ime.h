// ime.h —— 离线拼音输入法（assets/pinyin.dat，由 tools/gen_pinyin.py 生成）
//
// 词库把「简体拼音 → 候选字/词」按常见度排在前面，这里只做查表和前缀匹配，
// 不做音节切分：用户逐字/逐词输入拼音，候选里直接上屏。
#pragma once

#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace ime {

class Engine {
 public:
  // 加载 pinyin.dat；文件不存在或格式不对返回 false（输入法自动退化成纯英文）
  bool load(const std::string& path);
  bool ready() const { return ready_; }
  size_t size() const { return count_; }

  // 拼音前缀取候选：先精确匹配整串，再前缀匹配（限 maxN 条，去重）
  void candidates(const std::string& pinyin, std::vector<std::string>& out,
                  std::size_t maxN = 8) const;

 private:
  std::map<std::string, std::vector<std::string>> table_;
  bool ready_ = false;
  std::size_t count_ = 0;
};

}  // namespace ime
