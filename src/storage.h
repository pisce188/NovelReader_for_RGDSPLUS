// storage —— 书架、阅读进度与本地配置（TSV / key=value，坏行跳过）
#pragma once

#include <string>
#include <vector>

#include "backend.h"
#include "core.h"

namespace fq {

struct BookRecord {
  std::string site;
  std::string bookId;
  std::string title;
  std::string author;
  std::string description;
  std::string coverUrl;
  int totalChapters = 0;
  int chapterIndex = 0;   // 上次读到的章节（0 基）
  int charOffset = 0;     // 章节内字符偏移，字号变化后仍能定位
  double updatedAt = 0;
  bool downloaded = false;
  std::string key() const { return site + "::" + bookId; }
};

class Library {
 public:
  void load(const Paths& paths);
  bool save();
  std::vector<BookRecord>& items() { return items_; }
  const std::vector<BookRecord>& items() const { return items_; }
  BookRecord* find(const std::string& key);
  // 加入或更新（保留已有阅读进度），并置顶
  BookRecord& touch(const BookInfo& book, bool downloaded = false);
  // 记录进度（只更新已有记录；不存在时用基本信息创建）
  void updateProgress(const BookRecord& rec);
  void remove(const std::string& key);
  void markDownloaded(const std::string& key, bool on);
  bool dirty() const { return dirty_; }
  void clearDirty() { dirty_ = false; }

 private:
  Paths paths_;
  std::vector<BookRecord> items_;
  bool dirty_ = false;
};

struct Settings {
  int fontSize = 30;       // 26..40
  int lineRatio = 155;     // 行距百分比 140..190
  int theme = 0;           // 主题索引
  int brightness = 160;    // 原始亮度 1..255（旧的 0..8 档位在加载时迁移）
  bool brightnessAuto = false;  // 恢复系统原亮度
  int turn = 1;            // 1=左→右（点右侧下一页）；-1=右→左
  bool tapZones = true;    // 下屏左右区域点击翻页
  bool keepAwake = true;
  int sources = 1;         // 0=全部默认源，1=快速源
  std::string searchSites; // 逗号分隔；空=按 sources 决定
  int pageAnim = 1;        // 0=无动画 1=淡入
  int paragraphGap = 1;    // 段间距（0/1）
};

class SettingsStore {
 public:
  void load(const Paths& paths);
  bool save();
  Settings& get() { return cfg_; }
  void setDirty() { dirty_ = true; }
  bool dirty() const { return dirty_; }
  void clearDirty() { dirty_ = false; }

 private:
  Paths paths_;
  Settings cfg_;
  bool dirty_ = false;
};

// 快捷源：既覆盖中文站又控制搜索耗时
std::vector<std::string> fastSourceKeys();

}  // namespace fq
