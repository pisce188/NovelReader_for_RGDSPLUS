// novel_reader —— 多源小说掌机客户端（RG SD Plus）
// core: 日志 / 路径 / UTF-8 工具 / 宽松 JSON / HTTP
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace fq {

// ---------------------------------------------------------------- 日志
void logInit(const std::string& dir);
void logInfo(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void logWarn(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void logError(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// ---------------------------------------------------------------- 路径
struct Paths {
  std::string root;    // 应用根目录
  std::string data;    // 用户数据：书架、配置
  std::string cache;   // 可删缓存：封面、章节
  std::string assets;  // 内置资源：字体
  static Paths detect();
  void ensure() const;
};

// ---------------------------------------------------------------- UTF-8
std::vector<uint32_t> utf8Decode(const std::string& s);
std::string utf8Encode(uint32_t cp);
size_t utf8Length(const std::string& s);
// 取前 n 个码点
std::string utf8Head(const std::string& s, size_t n);
// 从码点下标 start 起取 n 个
std::string utf8Slice(const std::string& s, size_t start, size_t n);
std::string trim(const std::string& s);
std::string lowerAscii(const std::string& s);
bool startsWith(const std::string& s, const std::string& p);
bool endsWith(const std::string& s, const std::string& p);
std::string replaceAll(std::string s, const std::string& from, const std::string& to);
// RFC 3986 百分号编码（保留 unreserved；其余字节按 UTF-8 逐字节转 %XX）
std::string urlEncode(const std::string& s);
bool containsAsciiCase(const std::string& hay, const std::string& needle);
std::string formatNumber(double v, int decimals);

// ---------------------------------------------------------------- JSON（宽松：允许 undefined / 尾逗号 / 注释）
struct Json {
  enum Type { NUL, BOOL, NUM, STR, ARR, OBJ };
  Type type = NUL;
  bool b = false;
  double num = 0;
  std::string str;
  std::vector<Json> arr;
  std::vector<std::pair<std::string, Json>> obj;

  bool valid() const { return type != NUL; }
  bool isObj() const { return type == OBJ; }
  bool isArr() const { return type == ARR; }
  const Json* get(const char* key) const;
  const Json* at(size_t i) const;
  std::string strOf(const char* key, const std::string& def = "") const;
  std::string strRaw(const std::string& def = "") const;
  double numOf(const char* key, double def = 0) const;
  int intOf(const char* key, int def = 0) const;
  bool boolOf(const char* key, bool def = false) const;
  std::string dump(int indent = -1) const;
};

bool jsonParse(const std::string& text, Json& out);
// 从大文本里截取 `key` 之后配对的花括号对象并解析（用于 window.__INITIAL_STATE__）
bool jsonParseAfterKey(const std::string& text, const std::string& key, Json& out);

// ---------------------------------------------------------------- HTTP
struct HttpResult {
  int status = 0;
  std::string body;
  std::vector<std::string> cookies;   // set-cookie 的 name=value 列表
  bool ok() const { return status >= 200 && status < 300; }
};

// ---------------------------------------------------------------- 后台任务
// 单线程工作队列：网络请求不阻塞渲染。任务结果在主线程 poll 中消费。
class TaskRunner {
 public:
  TaskRunner();
  ~TaskRunner();
  int post(std::function<void()> job);
  // 工作线程里调用，把回调排到主线程（在 poll 中执行）
  void postMain(std::function<void()> fn);
  // 每帧调用：执行主线程回调
  void poll();
  // 最多等待 timeoutMs 让在途任务收尾；超时就 detach（进程要退出了，不必等 curl）
  void join(int timeoutMs = 2000);
  int pendingMain() const;

 private:
  struct Impl;
  Impl* impl_;
};

// ---------------------------------------------------------------- 时间
double nowSeconds();
std::string nowClockString();  // HH:MM

}  // namespace fq
