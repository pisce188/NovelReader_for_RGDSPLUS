// catalog.h —— 目录本地缓存
//
// 书架里的书每次都从源站重新拉目录，几十页、几千章会卡十几秒；
// 下载完整本后仍然要走一遍网络，纯属浪费。这里把详情页加载到的
// 完整目录落到 cache/catalog/<site>__<book>.json，下次打开先秒开
// 本地目录，再后台校验首页章数/首章 id，变化了才整本重拉。
#pragma once

#include <string>
#include <vector>

#include "backend.h"
#include "core.h"

namespace fq {

struct Catalog {
  std::string site;
  std::string bookId;
  std::string title;
  std::string author;
  int total = 0;
  long long savedAt = 0;
  std::vector<ChapterItem> chapters;
};

class CatalogStore {
 public:
  void setPaths(const Paths& p) { paths_ = p; }

  // 命中且章节非空才返回 true
  bool load(const std::string& site, const std::string& id, Catalog& out) const;
  bool save(const Catalog& catalog) const;
  void remove(const std::string& site, const std::string& id) const;
  void clearAll() const;

 private:
  std::string dir() const;
  std::string fileFor(const std::string& site, const std::string& id) const;
  Paths paths_;
};

}  // namespace fq
