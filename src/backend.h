// backend —— go-novel-dl 进程管理与 JSON API 客户端
#pragma once

#include <string>
#include <vector>

#include "core.h"

namespace fq {

struct SourceVariant {
  std::string site;
  std::string bookId;
  std::string title;
  std::string latest;
};

struct SearchItem {
  std::string site;
  std::string bookId;
  std::string title;
  std::string author;
  std::string description;
  std::string latest;
  std::string coverUrl;
  int sourceCount = 1;
  std::vector<SourceVariant> sources;  // 合并进这条结果的所有源
};

struct ChapterItem {
  std::string id;
  std::string title;
  std::string url;
  bool locked = false;
};

struct BookInfo {
  std::string site;
  std::string id;
  std::string title;
  std::string author;
  std::string description;
  std::string coverUrl;
  std::vector<ChapterItem> chapters;
  int totalChapters = 0;
};

struct ChapterText {
  std::string title;
  std::string content;
};

struct DownloadInfo {
  std::string id;
  std::string status;   // queued/running/completed/failed/cancelled
  std::string phase;
  int total = 0;
  int done = 0;
  std::string current;
  std::string error;
  std::vector<std::string> exported;
  bool finished() const { return status == "completed" || status == "failed" || status == "cancelled"; }
  int percent() const { return total > 0 ? (done * 100 + total / 2) / total : 0; }
};

class Backend {
 public:
  Backend() = default;
  ~Backend() { stop(); }

  // 启动内置 novel-dl（cwd=data/backend）。已有同端口服务时直接复用。
  bool start(const Paths& paths, int port = 18080);
  void stop();
  bool ready() const { return ready_; }
  bool external() const { return external_; }
  bool managed() const { return pid_ > 0 && !external_; }
  int port() const { return port_; }
  std::string baseUrl() const;
  std::string lastError() const { return lastError_; }
  // 内置后端可执行文件是否存在（打包缺失时用于提示）
  static std::string findExecutable(const Paths& paths);
  // 进程还活着吗？返回 false 时 lastError 给出原因
  bool checkAlive();

  bool search(const std::string& keyword, const std::vector<std::string>& sites,
              std::vector<SearchItem>& out, std::string* err, int limit = 40);
  bool detail(const std::string& site, const std::string& bookId, int chapterPage, int pageSize,
              BookInfo& out, int* totalChapters, int* totalPages, std::string* err);
  bool chapter(const std::string& site, const std::string& bookId, const ChapterItem& ch,
               bool localFirst, ChapterText& out, std::string* err);
  bool createDownload(const std::string& site, const std::string& bookId, const std::string& title,
                      const std::string& coverUrl, std::string& taskId, std::string* err);
  bool downloadStatus(const std::string& taskId, DownloadInfo& out, std::string* err);
  bool chapterCached(const std::string& site, const std::string& bookId, bool& cached,
                     std::string* err);
  bool meta(std::vector<std::string>& searchableSites, std::string* err);

 private:
  bool health(int timeoutSec = 2);
  bool api(const std::string& path, const std::string& method, const std::string& body,
           Json& out, std::string* err, int timeoutSec = 20);

  int port_ = 18080;
  pid_t pid_ = -1;
  bool ready_ = false;
  bool external_ = false;
  std::string lastError_;
  Paths paths_;
};

}  // namespace fq
