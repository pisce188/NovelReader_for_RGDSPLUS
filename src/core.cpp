#include "core.h"
#include "http.h"

#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <sys/wait.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <mutex>
#include <thread>
#include <chrono>

namespace fq {

// ================================================================ 日志
namespace {
FILE* g_log = nullptr;
constexpr long kLogMaxBytes = 512 * 1024;
std::mutex g_logMutex;

void logWrite(const char* level, const char* fmt, va_list ap) {
  char msg[2048];
  vsnprintf(msg, sizeof(msg), fmt, ap);
  char line[2200];
  snprintf(line, sizeof(line), "[%s] %s\n", level, msg);
  std::lock_guard<std::mutex> lk(g_logMutex);
  if (g_log) {
    fputs(line, g_log);
    fflush(g_log);
  }
  fputs(line, stderr);
}
}  // namespace

void logInit(const std::string& dir) {
  std::string path = dir + "/novel_dl.log";
  struct stat st {};
  if (stat(path.c_str(), &st) == 0 && st.st_size > kLogMaxBytes) {
    std::string old = path + ".1";
    ::remove(old.c_str());
    ::rename(path.c_str(), old.c_str());
  }
  std::lock_guard<std::mutex> lk(g_logMutex);
  if (g_log) fclose(g_log);
  g_log = fopen(path.c_str(), "a");
}

void logInfo(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  logWrite("INFO", fmt, ap);
  va_end(ap);
}
void logWarn(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  logWrite("WARN", fmt, ap);
  va_end(ap);
}
void logError(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  logWrite("ERR", fmt, ap);
  va_end(ap);
}

// ================================================================ 路径
namespace {
std::string dirOf(const std::string& p) {
  size_t s = p.find_last_of('/');
  return s == std::string::npos ? std::string(".") : p.substr(0, s);
}
bool dirExists(const std::string& p) {
  struct stat st {};
  return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}
void mkdirs(const std::string& p) {
  std::string cur;
  for (size_t i = 0; i < p.size(); ++i) {
    cur.push_back(p[i]);
    if (p[i] == '/' && cur.size() > 1) mkdir(cur.c_str(), 0755);
  }
  if (!p.empty()) mkdir(p.c_str(), 0755);
}
}  // namespace

Paths Paths::detect() {
  Paths p;
  char buf[4096];
  ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  std::string exe = (n > 0) ? std::string(buf, static_cast<size_t>(n)) : ".";
  p.root = dirOf(exe);
  if (const char* env = getenv("NOVELDL_ROOT")) {
    if (*env) p.root = env;
  }
  p.data = p.root + "/data";
  p.cache = p.root + "/cache";
  p.assets = p.root + "/assets";
  if (const char* env = getenv("NOVELDL_DATA")) {
    if (*env) p.data = env;
  }
  if (const char* env = getenv("NOVELDL_CACHE")) {
    if (*env) p.cache = env;
  }
  return p;
}

void Paths::ensure() const {
  mkdirs(root);
  mkdirs(data);
  mkdirs(cache);
  mkdirs(cache + "/covers");
  mkdirs(cache + "/chapters");
  mkdirs(data + "/backend");
  mkdirs(data + "/app");
}

// ================================================================ UTF-8
std::vector<uint32_t> utf8Decode(const std::string& s) {
  std::vector<uint32_t> out;
  out.reserve(s.size());
  size_t i = 0;
  while (i < s.size()) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    uint32_t cp = 0;
    int extra = 0;
    if (c < 0x80) {
      cp = c;
    } else if ((c & 0xE0) == 0xC0) {
      cp = c & 0x1F;
      extra = 1;
    } else if ((c & 0xF0) == 0xE0) {
      cp = c & 0x0F;
      extra = 2;
    } else if ((c & 0xF8) == 0xF0) {
      cp = c & 0x07;
      extra = 3;
    } else {
      ++i;  // 跳过非法字节
      continue;
    }
    if (i + static_cast<size_t>(extra) >= s.size()) break;
    bool good = true;
    for (int k = 1; k <= extra; ++k) {
      unsigned char cc = static_cast<unsigned char>(s[i + static_cast<size_t>(k)]);
      if ((cc & 0xC0) != 0x80) {
        good = false;
        break;
      }
      cp = (cp << 6) | (cc & 0x3F);
    }
    if (!good) {
      ++i;
      continue;
    }
    out.push_back(cp);
    i += static_cast<size_t>(extra) + 1;
  }
  return out;
}

std::string utf8Encode(uint32_t cp) {
  std::string s;
  if (cp < 0x80) {
    s.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    s.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    s.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    s.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    s.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
  return s;
}

size_t utf8Length(const std::string& s) {
  size_t n = 0;
  for (size_t i = 0; i < s.size(); ++i) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    if ((c & 0xC0) != 0x80) ++n;
  }
  return n;
}

std::string utf8Head(const std::string& s, size_t n) {
  return utf8Slice(s, 0, n);
}

std::string utf8Slice(const std::string& s, size_t start, size_t n) {
  size_t idx = 0;
  size_t begin = s.size();
  size_t end = s.size();
  for (size_t i = 0; i < s.size(); ++i) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    if ((c & 0xC0) == 0x80) continue;
    if (idx == start) begin = i;
    if (idx == start + n) {
      end = i;
      break;
    }
    ++idx;
  }
  if (begin == s.size()) return "";
  if (end > s.size()) end = s.size();
  return s.substr(begin, end - begin);
}

std::string trim(const std::string& s) {
  size_t a = 0;
  size_t b = s.size();
  auto isWs = [](char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
  };
  while (a < b && isWs(s[a])) ++a;
  while (b > a && isWs(s[b - 1])) --b;
  return s.substr(a, b - a);
}

std::string lowerAscii(const std::string& s) {
  std::string o = s;
  for (auto& c : o) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return o;
}

bool startsWith(const std::string& s, const std::string& p) {
  return s.size() >= p.size() && s.compare(0, p.size(), p) == 0;
}
bool endsWith(const std::string& s, const std::string& p) {
  return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}

std::string replaceAll(std::string s, const std::string& from, const std::string& to) {
  if (from.empty()) return s;
  size_t pos = 0;
  while ((pos = s.find(from, pos)) != std::string::npos) {
    s.replace(pos, from.size(), to);
    pos += to.size();
  }
  return s;
}

std::string urlEncode(const std::string& s) {
  static const char* hex = "0123456789ABCDEF";
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
        c == '-' || c == '.' || c == '_' || c == '~') {
      out += static_cast<char>(c);
    } else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}

bool containsAsciiCase(const std::string& hay, const std::string& needle) {
  if (needle.empty()) return true;
  return lowerAscii(hay).find(lowerAscii(needle)) != std::string::npos;
}

std::string formatNumber(double v, int decimals) {
  char buf[64];
  snprintf(buf, sizeof(buf), "%.*f", decimals, v);
  return buf;
}

// ================================================================ JSON
namespace {
struct JsonParser {
  const char* p;
  const char* e;
  int depth = 0;
  bool overflow = false;

  void skipWs() {
    while (p < e) {
      char c = *p;
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        ++p;
      } else if (c == '/' && p + 1 < e && p[1] == '/') {
        p += 2;
        while (p < e && *p != '\n') ++p;
      } else if (c == '/' && p + 1 < e && p[1] == '*') {
        p += 2;
        while (p + 1 < e && !(p[0] == '*' && p[1] == '/')) ++p;
        if (p + 1 < e) p += 2;
      } else {
        break;
      }
    }
  }

  void putUtf8(std::string& out, uint32_t cp) { out += utf8Encode(cp); }

  static int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  }

  bool parseString(std::string& out) {
    if (p >= e) return false;
    char q = *p;
    if (q != '"' && q != '\'') return false;
    ++p;
    out.clear();
    while (p < e) {
      char c = *p++;
      if (c == q) return true;
      if (c != '\\') {
        out.push_back(c);
        continue;
      }
      if (p >= e) return false;
      char esc = *p++;
      switch (esc) {
        case 'n': out.push_back('\n'); break;
        case 't': out.push_back('\t'); break;
        case 'r': out.push_back('\r'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case '/': out.push_back('/'); break;
        case '\\': out.push_back('\\'); break;
        case '"': out.push_back('"'); break;
        case '\'': out.push_back('\''); break;
        case 'u': {
          if (p + 4 > e) return false;
          int h0 = hexVal(p[0]), h1 = hexVal(p[1]), h2 = hexVal(p[2]), h3 = hexVal(p[3]);
          if (h0 < 0 || h1 < 0 || h2 < 0 || h3 < 0) return false;
          uint32_t cp = static_cast<uint32_t>(h0 << 12 | h1 << 8 | h2 << 4 | h3);
          p += 4;
          if (cp >= 0xD800 && cp <= 0xDBFF && p + 6 <= e && p[0] == '\\' && p[1] == 'u') {
            int g0 = hexVal(p[2]), g1 = hexVal(p[3]), g2 = hexVal(p[4]), g3 = hexVal(p[5]);
            if (g0 >= 0 && g1 >= 0 && g2 >= 0 && g3 >= 0) {
              uint32_t lo = static_cast<uint32_t>(g0 << 12 | g1 << 8 | g2 << 4 | g3);
              if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                p += 6;
              }
            }
          }
          putUtf8(out, cp);
          break;
        }
        default: out.push_back(esc); break;
      }
    }
    return false;
  }

  bool parseValue(Json& out) {
    if (++depth > 200) {
      overflow = true;
      return false;
    }
    skipWs();
    if (p >= e) {
      --depth;
      return false;
    }
    bool ok = false;
    char c = *p;
    if (c == '{') {
      ok = parseObject(out);
    } else if (c == '[') {
      ok = parseArray(out);
    } else if (c == '"' || c == '\'') {
      out.type = Json::STR;
      ok = parseString(out.str);
    } else if (c == 't' || c == 'f') {
      if (e - p >= 4 && strncmp(p, "true", 4) == 0) {
        out.type = Json::BOOL;
        out.b = true;
        p += 4;
        ok = true;
      } else if (e - p >= 5 && strncmp(p, "false", 5) == 0) {
        out.type = Json::BOOL;
        out.b = false;
        p += 5;
        ok = true;
      }
    } else if (c == 'n' || c == 'u') {
      if (e - p >= 4 && strncmp(p, "null", 4) == 0) {
        p += 4;
        out.type = Json::NUL;
        ok = true;
      } else if (e - p >= 9 && strncmp(p, "undefined", 9) == 0) {
        p += 9;
        out.type = Json::NUL;
        ok = true;
      }
    } else {
      char* endp = nullptr;
      std::string tmp(p, static_cast<size_t>(e - p));
      double v = strtod(tmp.c_str(), &endp);
      if (endp != tmp.c_str()) {
        out.type = Json::NUM;
        out.num = v;
        p += (endp - tmp.c_str());
        ok = true;
      }
    }
    --depth;
    return ok;
  }

  bool parseArray(Json& out) {
    out.type = Json::ARR;
    ++p;  // [
    for (;;) {
      skipWs();
      if (p >= e) return false;
      if (*p == ']') {
        ++p;
        return true;
      }
      Json v;
      if (!parseValue(v)) return false;
      out.arr.push_back(std::move(v));
      skipWs();
      if (p < e && *p == ',') {
        ++p;
        continue;
      }
      if (p < e && *p == ']') {
        ++p;
        return true;
      }
      return false;
    }
  }

  bool parseObject(Json& out) {
    out.type = Json::OBJ;
    ++p;  // {
    for (;;) {
      skipWs();
      if (p >= e) return false;
      if (*p == '}') {
        ++p;
        return true;
      }
      std::string key;
      if (*p == '"' || *p == '\'') {
        if (!parseString(key)) return false;
      } else {
        const char* s = p;
        while (p < e && *p != ':' && *p != ' ') ++p;
        key.assign(s, static_cast<size_t>(p - s));
      }
      skipWs();
      if (p >= e || *p != ':') return false;
      ++p;
      Json v;
      if (!parseValue(v)) return false;
      out.obj.emplace_back(std::move(key), std::move(v));
      skipWs();
      if (p < e && *p == ',') {
        ++p;
        continue;
      }
      if (p < e && *p == '}') {
        ++p;
        return true;
      }
      return false;
    }
  }
};
}  // namespace

bool jsonParse(const std::string& text, Json& out) {
  JsonParser ps{text.data(), text.data() + text.size()};
  out = Json{};
  if (!ps.parseValue(out)) return false;
  return !ps.overflow;
}

bool jsonParseAfterKey(const std::string& text, const std::string& key, Json& out) {
  size_t pos = text.find(key);
  if (pos == std::string::npos) return false;
  size_t start = text.find('{', pos);
  if (start == std::string::npos) return false;
  // 手工配对花括号，跳过字符串
  int depth = 0;
  bool inStr = false;
  bool esc = false;
  size_t i = start;
  for (; i < text.size(); ++i) {
    char c = text[i];
    if (inStr) {
      if (esc) {
        esc = false;
      } else if (c == '\\') {
        esc = true;
      } else if (c == '"') {
        inStr = false;
      }
      continue;
    }
    if (c == '"') {
      inStr = true;
    } else if (c == '{') {
      ++depth;
    } else if (c == '}') {
      --depth;
      if (depth == 0) {
        ++i;
        break;
      }
    }
  }
  if (depth != 0) return false;
  return jsonParse(text.substr(start, i - start), out);
}

const Json* Json::get(const char* key) const {
  if (type != OBJ) return nullptr;
  for (const auto& kv : obj) {
    if (kv.first == key) return &kv.second;
  }
  return nullptr;
}

const Json* Json::at(size_t i) const {
  if (type != ARR || i >= arr.size()) return nullptr;
  return &arr[i];
}

std::string Json::strOf(const char* key, const std::string& def) const {
  const Json* v = get(key);
  if (!v) return def;
  return v->strRaw(def);
}

std::string Json::strRaw(const std::string& def) const {
  if (type == STR) return str;
  if (type == NUM) return formatNumber(num, 0);
  if (type == BOOL) return b ? "true" : "false";
  return def;
}

double Json::numOf(const char* key, double def) const {
  const Json* v = get(key);
  if (!v) return def;
  if (v->type == NUM) return v->num;
  if (v->type == STR) return atof(v->str.c_str());
  return def;
}

int Json::intOf(const char* key, int def) const {
  return static_cast<int>(numOf(key, static_cast<double>(def)));
}

bool Json::boolOf(const char* key, bool def) const {
  const Json* v = get(key);
  if (!v) return def;
  if (v->type == BOOL) return v->b;
  if (v->type == NUM) return v->num != 0;
  return def;
}

namespace {
void dumpStr(std::string& o, const std::string& s) {
  o.push_back('"');
  for (char c : s) {
    switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char buf[8];
          snprintf(buf, sizeof(buf), "\\u%04x", c);
          o += buf;
        } else {
          o.push_back(c);
        }
    }
  }
  o.push_back('"');
}
void dumpValue(std::string& o, const Json& j, int indent, int level) {
  std::string pad = indent >= 0 ? std::string(static_cast<size_t>((level + 1) * indent), ' ') : "";
  std::string padEnd = indent >= 0 ? std::string(static_cast<size_t>(level * indent), ' ') : "";
  std::string nl = indent >= 0 ? "\n" : "";
  switch (j.type) {
    case Json::NUL: o += "null"; break;
    case Json::BOOL: o += j.b ? "true" : "false"; break;
    case Json::NUM: o += formatNumber(j.num, (j.num == std::floor(j.num)) ? 0 : 6); break;
    case Json::STR: dumpStr(o, j.str); break;
    case Json::ARR: {
      o += "[" + nl;
      for (size_t i = 0; i < j.arr.size(); ++i) {
        o += pad;
        dumpValue(o, j.arr[i], indent, level + 1);
        if (i + 1 < j.arr.size()) o += ",";
        o += nl;
      }
      o += padEnd + "]";
      break;
    }
    case Json::OBJ: {
      o += "{" + nl;
      for (size_t i = 0; i < j.obj.size(); ++i) {
        o += pad;
        dumpStr(o, j.obj[i].first);
        o += indent >= 0 ? ": " : ":";
        dumpValue(o, j.obj[i].second, indent, level + 1);
        if (i + 1 < j.obj.size()) o += ",";
        o += nl;
      }
      o += padEnd + "}";
      break;
    }
  }
}
}  // namespace

std::string Json::dump(int indent) const {
  std::string o;
  dumpValue(o, *this, indent, 0);
  return o;
}

// ================================================================ TaskRunner
struct TaskRunner::Impl {
  std::vector<std::thread> workers;
  std::mutex m;
  std::condition_variable cv;
  std::deque<std::function<void()>> jobs;
  std::deque<std::function<void()>> mainCbs;
  std::atomic<bool> stop{false};
  std::atomic<int> alive{0};
  int nextId = 1;
};

TaskRunner::TaskRunner() : impl_(new Impl) {
  // 封面/漫画页是多张小图，串行下载会把首页拖到几十秒；开 3 个工作线程并发取图。
  const int kWorkers = 3;
  impl_->alive = kWorkers;
  for (int i = 0; i < kWorkers; ++i) {
    impl_->workers.emplace_back([this] {
      for (;;) {
        std::function<void()> job;
        {
          std::unique_lock<std::mutex> lk(impl_->m);
          impl_->cv.wait(lk, [this] { return impl_->stop || !impl_->jobs.empty(); });
          if (impl_->stop && impl_->jobs.empty()) break;
          job = std::move(impl_->jobs.front());
          impl_->jobs.pop_front();
        }
        job();
      }
      impl_->alive.fetch_sub(1);
    });
  }
}

TaskRunner::~TaskRunner() {
  join();
  delete impl_;
}

int TaskRunner::post(std::function<void()> job) {
  std::lock_guard<std::mutex> lk(impl_->m);
  int id = impl_->nextId++;
  impl_->jobs.push_back(std::move(job));
  impl_->cv.notify_one();
  return id;
}

void TaskRunner::postMain(std::function<void()> fn) {
  std::lock_guard<std::mutex> lk(impl_->m);
  impl_->mainCbs.push_back(std::move(fn));
}

void TaskRunner::poll() {
  std::deque<std::function<void()>> cbs;
  {
    std::lock_guard<std::mutex> lk(impl_->m);
    cbs.swap(impl_->mainCbs);
  }
  for (auto& fn : cbs) fn();
}

int TaskRunner::pendingMain() const {
  std::lock_guard<std::mutex> lk(impl_->m);
  return static_cast<int>(impl_->mainCbs.size());
}

void TaskRunner::join(int timeoutMs) {
  if (impl_->workers.empty()) return;
  {
    std::lock_guard<std::mutex> lk(impl_->m);
    impl_->stop = true;
  }
  impl_->cv.notify_all();
  // 工作线程可能正卡在网络读写上，不能无限等：超时就 detach，让进程直接退。
  long waited = 0;
  while (impl_->alive.load() > 0) {
    if (waited >= timeoutMs) {
      for (auto& t : impl_->workers) {
        if (t.joinable()) t.detach();
      }
      impl_->workers.clear();
      logWarn("task runner join timeout, detach worker");
      return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    waited += 10;
  }
  for (auto& t : impl_->workers) {
    if (t.joinable()) t.join();
  }
  impl_->workers.clear();
}

// ================================================================ 时间
double nowSeconds() {
  struct timespec ts {};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) / 1e9;
}

std::string nowClockString() {
  time_t t = time(nullptr);
  struct tm tmv {};
  localtime_r(&t, &tmv);
  char buf[16];
  snprintf(buf, sizeof(buf), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
  return buf;
}

}  // namespace fq
