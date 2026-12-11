// backend —— go-novel-dl 进程管理与 JSON API 客户端
#include "backend.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <sstream>

#include "http.h"

namespace fq {
namespace {

std::string toStr(int v) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%d", v);
  return buf;
}

bool hasTag(const std::string& s) {
  return s.find("<p") != std::string::npos || s.find("<br") != std::string::npos ||
         s.find("</p>") != std::string::npos || s.find("<div") != std::string::npos;
}

std::string decodeEntities(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size();) {
    if (in[i] != '&') {
      out.push_back(in[i++]);
      continue;
    }
    size_t semi = in.find(';', i);
    if (semi == std::string::npos || semi - i > 10) {
      out.push_back(in[i++]);
      continue;
    }
    std::string ent = in.substr(i + 1, semi - i - 1);
    if (ent == "nbsp") out += " ";
    else if (ent == "amp") out += "&";
    else if (ent == "lt") out += "<";
    else if (ent == "gt") out += ">";
    else if (ent == "quot") out += "\"";
    else if (ent == "apos") out += "'";
    else if (!ent.empty() && ent[0] == '#') {
      long cp = 0;
      if (ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X'))
        cp = std::strtol(ent.c_str() + 2, nullptr, 16);
      else
        cp = std::strtol(ent.c_str() + 1, nullptr, 10);
      if (cp > 0 && cp < 0x110000) out += utf8Encode(static_cast<uint32_t>(cp));
    } else {
      out += in.substr(i, semi - i + 1);
    }
    i = semi + 1;
  }
  return out;
}

// 章节正文归一：HTML → 纯文本，统一换行，压缩空行
std::string normalizeChapter(const std::string& raw) {
  std::string s = raw;
  if (hasTag(s)) {
    std::string t;
    t.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
      if (s[i] == '<') {
        size_t e = s.find('>', i);
        if (e == std::string::npos) break;
        std::string tag = lowerAscii(s.substr(i, e - i + 1));
        if (startsWith(tag, "<br") || startsWith(tag, "</p") || startsWith(tag, "</div") ||
            startsWith(tag, "<p ") || startsWith(tag, "<p>")) {
          t += '\n';
        }
        i = e + 1;
        continue;
      }
      t.push_back(s[i++]);
    }
    s.swap(t);
    s = decodeEntities(s);
  }
  s = replaceAll(s, "\r\n", "\n");
  s = replaceAll(s, "\r", "\n");
  s = replaceAll(s, "\u00a0", " ");
  s = replaceAll(s, "\u200b", "");
  s = replaceAll(s, "\ufeff", "");

  std::vector<std::string> lines;
  std::string cur;
  for (char c : s) {
    if (c == '\n') {
      lines.push_back(cur);
      cur.clear();
    } else {
      cur.push_back(c);
    }
  }
  lines.push_back(cur);

  std::string out;
  int blank = 0;
  for (std::string& line : lines) {
    while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.pop_back();
    size_t b = 0;
    while (b < line.size() && line[b] == ' ') ++b;
    std::string body = line.substr(b);
    if (body.empty()) {
      if (++blank > 1) continue;
      if (!out.empty()) out += '\n';
      continue;
    }
    blank = 0;
    out += body;
    out += '\n';
  }
  while (!out.empty() && out.back() == '\n') out.pop_back();
  return out;
}

}  // namespace

std::string Backend::findExecutable(const Paths& paths) {
  const char* candidates[] = {"/novel-dl", "/bin/novel-dl", "/backend/novel-dl"};
  for (const char* rel : candidates) {
    std::string p = paths.root + rel;
    if (access(p.c_str(), X_OK) == 0) return p;
  }
  return "";
}

std::string Backend::baseUrl() const { return "http://127.0.0.1:" + toStr(port_); }

bool Backend::health(int timeoutSec) {
  HttpResult r;
  std::string err;
  if (!builtinFetch(baseUrl() + "/novel/healthz", "", timeoutSec, r, &err)) return false;
  return r.ok();
}

bool Backend::start(const Paths& paths, int port) {
  paths_ = paths;
  port_ = port;
  lastError_.clear();
  if (health(2)) {
    external_ = true;
    ready_ = true;
    logInfo("backend: reuse existing service on %s", baseUrl().c_str());
    return true;
  }
  const std::string exe = findExecutable(paths);
  if (exe.empty()) {
    lastError_ = "找不到内置 novel-dl（应为 " + paths.root + "/novel-dl）";
    logError("backend: %s", lastError_.c_str());
    return false;
  }
  std::string cwd = paths.data + "/backend";
  mkdir(cwd.c_str(), 0755);
  std::string logPath = paths.cache + "/backend.log";
  mkdir(paths.cache.c_str(), 0755);

  pid_t pid = fork();
  if (pid < 0) {
    lastError_ = std::string("fork 失败: ") + std::strerror(errno);
    return false;
  }
  if (pid == 0) {
    setsid();
    if (chdir(cwd.c_str()) != 0) _exit(126);
    int fd = open(logPath.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) {
      dup2(fd, STDOUT_FILENO);
      dup2(fd, STDERR_FILENO);
      close(fd);
    }
    int devnull = open("/dev/null", O_RDONLY);
    if (devnull >= 0) {
      dup2(devnull, STDIN_FILENO);
      close(devnull);
    }
    // 关键：不要继承父进程的 evdev fd。EVIOCGRAB 是 fd/file 级状态，
    // 父进程独占的触摸 fd 一旦被 Go 后端继承，触摸设备会一直被占住，
    // 下次启动应用就再也 grab 不到（Device or resource busy）。
    for (int fd = 3; fd < 1024; ++fd) close(fd);
    std::string portStr = toStr(port);
    // Go 后端用系统根证书；设备/容器常缺 ca-certificates，带上随包的 ca.pem
    std::string ca = paths_.assets + "/ca.pem";
    if (access(ca.c_str(), R_OK) == 0) {
      setenv("SSL_CERT_FILE", ca.c_str(), 1);
      setenv("SSL_CERT_DIR", paths_.assets.c_str(), 0);
    }
    execl(exe.c_str(), "novel-dl", "web", "--port", portStr.c_str(), "--no-browser",
          static_cast<char*>(nullptr));
    _exit(127);
  }
  pid_ = pid;
  logInfo("backend: spawned pid=%d exe=%s cwd=%s", static_cast<int>(pid), exe.c_str(), cwd.c_str());

  // 首次启动要建库/装载站点，留足 15 秒
  for (int i = 0; i < 75; ++i) {
    usleep(200 * 1000);
    int status = 0;
    pid_t w = waitpid(pid_, &status, WNOHANG);
    if (w == pid_) {
      lastError_ = "内置后端启动后立即退出（见 " + logPath + "）";
      pid_ = -1;
      logError("backend: %s", lastError_.c_str());
      return false;
    }
    if (health(1)) {
      ready_ = true;
      logInfo("backend: ready on %s", baseUrl().c_str());
      return true;
    }
  }
  lastError_ = "内置后端 15 秒内未就绪（见 " + logPath + "）";
  logError("backend: %s", lastError_.c_str());
  return false;
}

void Backend::stop() {
  if (pid_ > 0 && !external_) {
    logInfo("backend: stopping pid=%d", static_cast<int>(pid_));
    kill(pid_, SIGTERM);
    for (int i = 0; i < 30; ++i) {
      int status = 0;
      if (waitpid(pid_, &status, WNOHANG) == pid_) {
        pid_ = -1;
        break;
      }
      usleep(100 * 1000);
    }
    if (pid_ > 0) {
      kill(pid_, SIGKILL);
      int status = 0;
      waitpid(pid_, &status, 0);
      pid_ = -1;
    }
  }
  ready_ = false;
}

bool Backend::checkAlive() {
  if (external_) return ready_;
  if (pid_ <= 0) return false;
  int status = 0;
  pid_t w = waitpid(pid_, &status, WNOHANG);
  if (w == pid_) {
    pid_ = -1;
    ready_ = false;
    lastError_ = "内置后端已退出";
    logError("backend: process exited");
    return false;
  }
  return true;
}

bool Backend::api(const std::string& path, const std::string& method, const std::string& body,
                  Json& out, std::string* err, int timeoutSec) {
  HttpResult r;
  std::string e;
  std::string url = baseUrl() + "/novel" + path;
  bool sent = false;
  if (method == "POST") {
    sent = builtinPostJson(url, body, "", timeoutSec, r, &e);
  } else {
    sent = builtinFetch(url, "", timeoutSec, r, &e);
  }
  if (!sent) {
    if (err) *err = "连接后端失败：" + e;
    return false;
  }
  if (r.body.empty()) {
    if (err) *err = "后端返回空响应（HTTP " + toStr(r.status) + "）";
    return false;
  }
  if (!jsonParse(r.body, out)) {
    if (err) *err = "后端响应不是 JSON（HTTP " + toStr(r.status) + "）";
    return false;
  }
  if (!r.ok()) {
    std::string msg = out.strOf("error");
    if (msg.empty()) msg = "HTTP " + toStr(r.status);
    if (err) *err = msg;
    return false;
  }
  return true;
}

bool Backend::search(const std::string& keyword, const std::vector<std::string>& sites,
                     std::vector<SearchItem>& out, std::string* err, int limit) {
  out.clear();
  Json req;
  req.type = Json::OBJ;
  req.obj.push_back({"keyword", Json()});
  req.obj.back().second.type = Json::STR;
  req.obj.back().second.str = keyword;
  if (!sites.empty()) {
    Json arr;
    arr.type = Json::ARR;
    for (const auto& s : sites) {
      Json one;
      one.type = Json::STR;
      one.str = s;
      arr.arr.push_back(one);
    }
    req.obj.push_back({"sites", arr});
  }
  Json pageSize;
  pageSize.type = Json::NUM;
  pageSize.num = limit;
  req.obj.push_back({"page_size", pageSize});
  Json page;
  page.type = Json::NUM;
  page.num = 1;
  req.obj.push_back({"page", page});
  Json exact;
  exact.type = Json::BOOL;
  exact.b = false;
  req.obj.push_back({"exact", exact});

  Json resp;
  std::string e;
  if (!api("/api/search", "POST", req.dump(), resp, &e, 65)) {
    if (err) *err = e;
    return false;
  }
  const Json* results = resp.get("results");
  if (!results || !results->isArr()) {
    if (err) *err = "搜索响应缺少 results";
    return false;
  }
  for (const Json& item : results->arr) {
    const Json* primary = item.get("primary");
    if (!primary) continue;
    SearchItem it;
    it.site = primary->strOf("site");
    it.bookId = primary->strOf("book_id");
    it.title = primary->strOf("title");
    it.author = primary->strOf("author");
    it.description = primary->strOf("description");
    it.latest = primary->strOf("latest_chapter");
    it.coverUrl = primary->strOf("cover_url");
    const Json* variants = item.get("variants");
    if (variants && variants->isArr()) {
      for (const Json& v : variants->arr) {
        SourceVariant sv;
        sv.site = v.strOf("site");
        sv.bookId = v.strOf("book_id");
        sv.title = v.strOf("title");
        sv.latest = v.strOf("latest_chapter");
        if (!sv.site.empty() && !sv.bookId.empty()) it.sources.push_back(sv);
      }
    }
    if (it.sources.empty()) it.sources.push_back(SourceVariant{it.site, it.bookId, it.title, it.latest});
    it.sourceCount = static_cast<int>(it.sources.size());
    if (!it.title.empty() && !it.bookId.empty()) out.push_back(it);
  }
  logInfo("backend: search '%s' -> %d results", keyword.c_str(), static_cast<int>(out.size()));
  return true;
}

bool Backend::detail(const std::string& site, const std::string& bookId, int chapterPage,
                     int pageSize, BookInfo& out, int* totalChapters, int* totalPages,
                     std::string* err) {
  std::string path = "/api/books/detail?site=" + urlEncode(site) + "&book_id=" + urlEncode(bookId) +
                     "&chapter_page=" + toStr(chapterPage) + "&chapter_page_size=" + toStr(pageSize);
  Json resp;
  std::string e;
  if (!api(path, "GET", "", resp, &e, 40)) {
    if (err) *err = e;
    return false;
  }
  const Json* book = resp.get("book");
  if (!book) {
    if (err) *err = "详情响应缺少 book";
    return false;
  }
  out.site = book->strOf("site", site);
  out.id = book->strOf("id", bookId);
  out.title = book->strOf("title");
  out.author = book->strOf("author");
  out.description = book->strOf("description");
  out.coverUrl = book->strOf("cover_url");
  out.chapters.clear();
  const Json* chapters = book->get("chapters");
  if (chapters && chapters->isArr()) {
    for (const Json& c : chapters->arr) {
      ChapterItem ch;
      ch.id = c.strOf("id");
      ch.title = c.strOf("title");
      ch.url = c.strOf("url");
      ch.locked = c.boolOf("locked");
      if (!ch.id.empty() || !ch.url.empty()) out.chapters.push_back(ch);
    }
  }
  const Json* pg = resp.get("chapter_page");
  int total = 0;
  int pages = 1;
  if (pg) {
    total = pg->intOf("total", static_cast<int>(out.chapters.size()));
    pages = pg->intOf("page_size", pageSize);
    if (pages <= 0) pages = pageSize;
    pages = (total + pages - 1) / pages;
    if (pages <= 0) pages = 1;
  } else {
    total = static_cast<int>(out.chapters.size());
  }
  out.totalChapters = total;
  if (totalChapters) *totalChapters = total;
  if (totalPages) *totalPages = pages;
  return true;
}

bool Backend::chapter(const std::string& site, const std::string& bookId, const ChapterItem& ch,
                      bool localFirst, ChapterText& out, std::string* err) {
  std::string path = "/api/chapter-content?site=" + urlEncode(site) + "&book_id=" + urlEncode(bookId) +
                     "&chapter_id=" + urlEncode(ch.id) + "&title=" + urlEncode(ch.title) +
                     "&url=" + urlEncode(ch.url);
  if (localFirst) path += "&local=1";
  Json resp;
  std::string e;
  if (!api(path, "GET", "", resp, &e, 45)) {
    if (err) *err = e;
    return false;
  }
  const Json* c = resp.get("chapter");
  if (!c) {
    if (err) *err = "章节响应缺少 chapter";
    return false;
  }
  out.title = c->strOf("title", ch.title);
  out.content = normalizeChapter(c->strOf("content"));
  if (out.content.empty()) {
    if (err) *err = "章节内容为空";
    return false;
  }
  return true;
}

bool Backend::createDownload(const std::string& site, const std::string& bookId,
                             const std::string& title, const std::string& coverUrl,
                             std::string& taskId, std::string* err) {
  Json req;
  req.type = Json::OBJ;
  auto addStr = [&req](const char* k, const std::string& v) {
    Json j;
    j.type = Json::STR;
    j.str = v;
    req.obj.push_back({k, j});
  };
  addStr("site", site);
  addStr("book_id", bookId);
  addStr("title", title);
  addStr("cover_url", coverUrl);
  addStr("target", "local");
  Json formats;
  formats.type = Json::ARR;
  req.obj.push_back({"formats", formats});

  Json resp;
  std::string e;
  if (!api("/api/download-tasks", "POST", req.dump(), resp, &e, 30)) {
    if (err) *err = e;
    return false;
  }
  const Json* task = resp.get("task");
  if (!task) {
    if (err) *err = "下载响应缺少 task";
    return false;
  }
  taskId = task->strOf("id");
  return !taskId.empty();
}

bool Backend::downloadStatus(const std::string& taskId, DownloadInfo& out, std::string* err) {
  Json resp;
  std::string e;
  if (!api("/api/download-tasks/" + urlEncode(taskId), "GET", "", resp, &e, 15)) {
    if (err) *err = e;
    return false;
  }
  const Json* task = resp.get("task");
  if (!task) {
    if (err) *err = "任务响应缺少 task";
    return false;
  }
  out.id = task->strOf("id", taskId);
  out.status = task->strOf("status");
  out.phase = task->strOf("phase");
  out.total = task->intOf("total_chapters");
  out.done = task->intOf("completed_chapters");
  out.current = task->strOf("current_chapter");
  out.error = task->strOf("error");
  out.exported.clear();
  const Json* ex = task->get("exported");
  if (ex && ex->isArr()) {
    for (const Json& one : ex->arr) out.exported.push_back(one.strRaw());
  }
  return true;
}

bool Backend::chapterCached(const std::string& site, const std::string& bookId, bool& cached,
                            std::string* err) {
  Json resp;
  std::string e;
  if (!api("/api/books/cached?site=" + urlEncode(site) + "&book_id=" + urlEncode(bookId), "GET", "",
           resp, &e, 15)) {
    if (err) *err = e;
    return false;
  }
  cached = resp.boolOf("cached");
  return true;
}

bool Backend::meta(std::vector<std::string>& searchableSites, std::string* err) {
  searchableSites.clear();
  Json resp;
  std::string e;
  if (!api("/api/meta", "GET", "", resp, &e, 15)) {
    if (err) *err = e;
    return false;
  }
  const Json* arr = resp.get("default_sources");
  if (arr && arr->isArr()) {
    for (const Json& one : arr->arr) {
      std::string key = one.strOf("key");
      if (!key.empty()) searchableSites.push_back(key);
    }
  }
  return true;
}

}  // namespace fq
