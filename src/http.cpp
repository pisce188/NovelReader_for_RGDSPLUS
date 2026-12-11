#include "http.h"

#include <fcntl.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include <cstdlib>
#include <cerrno>

#include "core.h"

namespace fq {
namespace {

std::string g_caFile;
std::string g_userAgent =
    "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) "
    "Chrome/120.0.0.0 Safari/537.36";

// 可选 HTTP 代理（调试环境直连不通时用）：FM_PROXY=http://host:port
// https 目标走 CONNECT 隧道，http 目标走绝对形式请求。
struct ProxyCfg {
  bool on = false;
  std::string host;
  std::string port;
};

std::string g_proxySpec;      // 用户在设置页填的代理，形如 192.168.1.5:7890
bool g_proxyReady = false;
ProxyCfg g_proxyCache;
std::mutex g_proxyMu;

const ProxyCfg& proxyCfg() {
  std::lock_guard<std::mutex> lk(g_proxyMu);
  if (g_proxyReady) return g_proxyCache;
  g_proxyCache = ProxyCfg{};
  std::string s = g_proxySpec;
  if (s.empty()) {
    const char* v = ::getenv("FM_PROXY");
    if (v && *v) s = v;
  }
  if (!s.empty()) {
    size_t p = s.find("://");
    if (p != std::string::npos) s = s.substr(p + 3);
    size_t e = s.find('/');
    if (e != std::string::npos) s = s.substr(0, e);
    size_t c = s.find(':');
    if (c != std::string::npos) {
      g_proxyCache.host = s.substr(0, c);
      g_proxyCache.port = s.substr(c + 1);
    } else {
      g_proxyCache.host = s;
      g_proxyCache.port = "8080";
    }
    if (!g_proxyCache.host.empty() && !g_proxyCache.port.empty()) {
      g_proxyCache.on = true;
      logInfo("http: proxy enabled %s:%s", g_proxyCache.host.c_str(), g_proxyCache.port.c_str());
    }
  }
  g_proxyReady = true;
  return g_proxyCache;
}

struct Url {
  bool https = true;
  std::string host;
  std::string port;
  std::string path;
};

bool parseUrl(const std::string& url, Url& u) {
  size_t p = url.find("://");
  if (p == std::string::npos) return false;
  u.https = (url.compare(0, p, "https") == 0);
  size_t s = p + 3;
  size_t e = url.find('/', s);
  std::string hp = url.substr(s, e == std::string::npos ? std::string::npos : e - s);
  u.path = (e == std::string::npos) ? "/" : url.substr(e);
  size_t c = hp.find(':');
  if (c != std::string::npos) {
    u.host = hp.substr(0, c);
    u.port = hp.substr(c + 1);
  } else {
    u.host = hp;
    u.port = u.https ? "443" : "80";
  }
  return !u.host.empty();
}


bool isIpLiteral(const std::string& h) {
  struct in_addr a {};
  return inet_pton(AF_INET, h.c_str(), &a) == 1;
}

// 静态链接的 glibc 无法加载 libnss_dns.so.2，getaddrinfo() 在精简系统上必然
// 返回 EAI_SYSTEM（日志里就是 "dns: System error"）。所以自己查 /etc/resolv.conf
// 并用 UDP 53 直接问 A 记录，完全不依赖 NSS。
void resolvers(std::vector<std::string>& out) {
  static const char* kFiles[] = {"/etc/resolv.conf", "/run/resolv.conf", "/tmp/resolv.conf",
                                 "/etc/resolv.conf.head", nullptr};
  FILE* f = nullptr;
  for (int i = 0; kFiles[i] && !f; ++i) {
    f = fopen(kFiles[i], "r");
    if (f) logInfo("dns: reading %s", kFiles[i]);
  }
  if (f) {
    char line[256];
    while (fgets(line, sizeof line, f)) {
      if (strncmp(line, "nameserver", 10) != 0) continue;
      char* p = line + 10;
      while (*p == ' ' || *p == '\t') ++p;
      std::string s;
      while (*p && *p != '\n' && *p != '\r' && *p != ' ' && *p != '#') s += *p++;
      if (!s.empty()) out.push_back(s);
    }
    fclose(f);
  }
  out.push_back("127.0.0.1");
  out.push_back("8.8.8.8");
  out.push_back("114.114.114.114");
}

// 构造标准 DNS 查询报文（A 记录，RD=1）；返回报文长度
size_t buildQuery(const std::string& host, unsigned char* q, size_t cap) {
  size_t n = 0;
  uint16_t id = static_cast<uint16_t>(::getpid() ^ (host.size() * 31));
  if (n + 12 > cap) return 0;
  q[n++] = static_cast<unsigned char>(id >> 8);
  q[n++] = static_cast<unsigned char>(id & 0xff);
  q[n++] = 0x01;  // recursion desired
  q[n++] = 0x00;
  q[n++] = 0; q[n++] = 1;  // QDCOUNT
  for (int i = 0; i < 6; ++i) q[n++] = 0;
  for (size_t i = 0; i < host.size();) {
    size_t dot = host.find('.', i);
    if (dot == std::string::npos) dot = host.size();
    size_t len = dot - i;
    if (len == 0 || len > 63 || n + len + 2 > cap) return 0;
    q[n++] = static_cast<unsigned char>(len);
    memcpy(q + n, host.data() + i, len);
    n += len;
    i = dot + 1;
  }
  q[n++] = 0;
  q[n++] = 0; q[n++] = 1;  // A
  q[n++] = 0; q[n++] = 1;  // IN
  return n;
}

// 从 DNS 响应里提取全部 A 记录（r[0..1] 必须与查询 id 匹配）
void parseAnswer(const unsigned char* r, size_t rn, const unsigned char* q, size_t qn,
                 std::vector<std::string>& ips) {
  if (rn <= 12 || qn == 0 || r[0] != q[0] || r[1] != q[1]) return;
  size_t off = 12;
  // 跳过 question（可能带压缩指针）
  while (off < rn && r[off] != 0) {
    if ((r[off] & 0xc0) == 0xc0) {
      off += 1;
      break;
    }
    off += static_cast<size_t>(r[off]) + 1;
  }
  off += 1 + 4;
  int ancount = (r[6] << 8) | r[7];
  for (int i = 0; i < ancount && off + 12 <= rn; ++i) {
    if ((r[off] & 0xc0) == 0xc0) {
      off += 2;
    } else {
      while (off < rn && r[off] != 0) off += static_cast<size_t>(r[off]) + 1;
      off += 1;
    }
    if (off + 10 > rn) break;
    int type = (r[off] << 8) | r[off + 1];
    int rdlen = (r[off + 8] << 8) | r[off + 9];
    off += 10;
    if (type == 1 && rdlen == 4 && off + 4 <= rn) {
      char buf[16];
      snprintf(buf, sizeof buf, "%u.%u.%u.%u", r[off], r[off + 1], r[off + 2], r[off + 3]);
      ips.push_back(buf);  // 收集全部 A 记录，CDN 域名往往有一池可换节点
    }
    off += static_cast<size_t>(rdlen);
  }
}

bool dnsQuery(const std::string& server, const std::string& host, int timeoutSec,
              std::vector<std::string>& ips) {
  unsigned char q[512];
  size_t n = buildQuery(host, q, sizeof q);
  if (!n) return false;
  int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
  if (fd < 0) return false;
  struct sockaddr_in sa {};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(53);
  if (inet_pton(AF_INET, server.c_str(), &sa.sin_addr) != 1) {
    ::close(fd);
    return false;
  }
  if (::sendto(fd, q, n, 0, reinterpret_cast<struct sockaddr*>(&sa), sizeof sa) < 0) {
    ::close(fd);
    return false;
  }
  struct pollfd pfd {};
  pfd.fd = fd;
  pfd.events = POLLIN;
  if (::poll(&pfd, 1, timeoutSec * 1000) > 0) {
    unsigned char r[1024];
    ssize_t rn = ::recvfrom(fd, r, sizeof r, 0, nullptr, nullptr);
    if (rn > 0) parseAnswer(r, static_cast<size_t>(rn), q, n, ips);
  }
  ::close(fd);
  return !ips.empty();
}

std::mutex g_dnsMutex;
struct DnsEntry {
  std::vector<std::string> ips;
  std::string via;  // 给出这批记录的 resolver，连接全失败时用来作废它
};
std::map<std::string, DnsEntry> g_dnsCache;
std::map<std::string, int> g_dnsFail;  // 连续连接失败次数 >=1：本地 DNS 答案可疑，优先走 DoH
std::string g_lastConnectIp;          // 最近一次 TCP 连上的对端地址（TLS 失败日志要用）
std::string g_lastGood;

// base64url（RFC 4648 §5，无填充）——DoH GET ?dns= 参数
std::string base64Url(const std::string& in) {
  static const char* kTbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  std::string out;
  for (size_t i = 0; i < in.size(); i += 3) {
    unsigned int a = static_cast<unsigned char>(in[i]);
    unsigned int b = i + 1 < in.size() ? static_cast<unsigned char>(in[i + 1]) : 0;
    unsigned int c = i + 2 < in.size() ? static_cast<unsigned char>(in[i + 2]) : 0;
    out += kTbl[a >> 2];
    out += kTbl[((a & 3) << 4) | (b >> 4)];
    if (i + 1 < in.size()) out += kTbl[((b & 15) << 2) | (c >> 6)];
    if (i + 2 < in.size()) out += kTbl[c & 63];
  }
  return out;
}

// DoH 端点需要静态引导 IP，否则解析端点自己就要 DNS，形成循环
bool staticHostIp(const std::string& host, std::string& ip) {
  if (host == "cloudflare-dns.com") { ip = "104.16.249.249"; return true; }
  if (host == "dns.alidns.com") { ip = "223.5.5.5"; return true; }
  if (host == "doh.pub") { ip = "120.53.53.53"; return true; }
  return false;
}

// 运营商/墙返回的典型污染地址：连了也没用，直接丢掉换来源
bool looksPolluted(const std::string& ip) {
  if (ip.compare(0, 4, "127.") == 0) return true;      // 被劫持到本机
  if (ip == "0.0.0.0" || ip == "255.255.255.255") return true;
  if (ip.compare(0, 6, "31.13.") == 0) return true;    // Facebook 段，manhuagui 常被污染到这里
  if (ip.compare(0, 7, "199.16.") == 0) return true;   // Twitter 段
  return false;
}

void dropPolluted(std::vector<std::string>& ips) {
  std::vector<std::string> keep;
  keep.reserve(ips.size());
  for (const std::string& ip : ips) {
    if (looksPolluted(ip)) {
      logWarn("dns: drop polluted ip %s", ip.c_str());
      continue;
    }
    keep.push_back(ip);
  }
  ips.swap(keep);
}

// DoH（RFC 8484）：本地 DNS 被污染时，这是拿到真实 A 记录的主通道
bool dohQuery(const std::string& endpointHost, const std::string& host,
              std::vector<std::string>& ips) {
  unsigned char q[512];
  size_t n = buildQuery(host, q, sizeof q);
  if (!n) return false;
  std::string url =
      "https://" + endpointHost + "/dns-query?dns=" + base64Url(std::string(reinterpret_cast<const char*>(q), n));
  HttpResult r;
  std::string e;
  if (!builtinFetch(url, "Accept: application/dns-message\r\n", 8, r, &e) || !r.ok()) {
    logWarn("doh: via %s for %s failed: %s", endpointHost.c_str(), host.c_str(), e.c_str());
    return false;
  }
  parseAnswer(reinterpret_cast<const unsigned char*>(r.body.data()), r.body.size(), q, n, ips);
  dropPolluted(ips);
  if (!ips.empty())
    logInfo("doh: %s -> %zu ips via %s", host.c_str(), ips.size(), endpointHost.c_str());
  return !ips.empty();
}

bool resolveHost(const std::string& host, int timeoutSec, std::vector<std::string>& ips,
                 std::string* err) {
  {
    std::lock_guard<std::mutex> lk(g_dnsMutex);
    auto it = g_dnsCache.find(host);
    if (it != g_dnsCache.end() && !it->second.ips.empty()) {
      ips = it->second.ips;
      return true;
    }
  }
  std::string sip;
  if (staticHostIp(host, sip)) {
    ips.push_back(sip);
    return true;
  }
  if (timeoutSec > 2) timeoutSec = 2;  // 每个 DNS 服务器最多等 2 秒，别让失败的服务器拖死
  if (isIpLiteral(host)) {
    ips.push_back(host);
    return true;
  }

  bool preferDoh = false;
  std::string lastGood;
  {
    std::lock_guard<std::mutex> lk(g_dnsMutex);
    auto it = g_dnsFail.find(host);
    preferDoh = it != g_dnsFail.end() && it->second >= 1;
    lastGood = g_lastGood;
  }

  std::vector<std::string> pool;
  auto merge = [&](std::vector<std::string> got, const std::string& via) {
    dropPolluted(got);
    if (got.empty()) return;
    logInfo("dns: %s -> %zu ips via %s", host.c_str(), got.size(), via.c_str());
    for (const std::string& ip : got) {
      bool dup = false;
      for (const std::string& p : pool) {
        if (p == ip) { dup = true; break; }
      }
      if (!dup) pool.push_back(ip);
    }
  };
  auto tryDoh = [&]() {
    std::vector<std::string> got;
    if (dohQuery("cloudflare-dns.com", host, got)) merge(got, "doh/cloudflare");
    got.clear();
    if (pool.empty() && dohQuery("dns.alidns.com", host, got)) merge(got, "doh/alidns");
    got.clear();
    if (pool.empty() && dohQuery("doh.pub", host, got)) merge(got, "doh/tencent");
  };

  if (preferDoh) {  // 本地 DNS 刚失败过：答案多半被污染，先问 DoH
    tryDoh();
  }
  if (pool.size() < 3) {  // DoH 答案也可能指向被墙的 CDN 节点，本地 DNS 的补充进来一起试
    std::vector<std::string> list;
    resolvers(list);
    // 上次成功的服务器优先，避免每次都要先等 127.0.0.1 / 8.8.8.8 超时
    if (!lastGood.empty()) {
      for (size_t i = 0; i < list.size(); ++i) {
        if (list[i] == lastGood) {
          std::string tmp = list[0];
          list[0] = list[i];
          list[i] = tmp;
          break;
        }
      }
    }
    for (const std::string& srv : list) {
      std::vector<std::string> got;
      if (dnsQuery(srv, host, timeoutSec, got) && !got.empty()) {
        merge(got, srv);
        std::lock_guard<std::mutex> lk(g_dnsMutex);
        g_lastGood = srv;
        break;
      }
    }
  }
  if (pool.empty() && !preferDoh) tryDoh();  // 本地 DNS 全无答案：DoH 兜底

  if (pool.empty()) {
    if (err) *err = "dns: no A record for " + host;
    return false;
  }
  std::lock_guard<std::mutex> lk(g_dnsMutex);
  g_dnsCache[host] = DnsEntry{pool, preferDoh ? "doh" : g_lastGood};
  ips = pool;
  return true;
}

// 某主机的全部候选 IP 都连不上：作废缓存并计一次失败——
// 下次解析会优先走 DoH（本地 DNS 被污染/返回过期记录时，轮换才有机会拿到不同答案）。
void dnsNoteFailure(const std::string& host) {
  std::lock_guard<std::mutex> lk(g_dnsMutex);
  auto it = g_dnsCache.find(host);
  if (it != g_dnsCache.end()) {
    if (!it->second.via.empty() && it->second.via == g_lastGood) g_lastGood.clear();
    g_dnsCache.erase(it);
  }
  ++g_dnsFail[host];
}

// 连上了某个候选 IP：把它挪到队首，下次优先用，并清零失败计数。
void dnsNoteSuccess(const std::string& host, const std::string& ip) {
  std::lock_guard<std::mutex> lk(g_dnsMutex);
  g_dnsFail[host] = 0;
  auto it = g_dnsCache.find(host);
  if (it == g_dnsCache.end() || it->second.ips.empty() || it->second.ips[0] == ip) return;
  for (size_t i = 1; i < it->second.ips.size(); ++i) {
    if (it->second.ips[i] == ip) {
      it->second.ips.erase(it->second.ips.begin() + static_cast<long>(i));
      it->second.ips.insert(it->second.ips.begin(), ip);
      break;
    }
  }
}

// 单个 IP 的非阻塞 connect + poll（阻塞 connect 不受 SO_SNDTIMEO 约束，必须自己超时）
int connectIp(const std::string& ip, const std::string& port, int timeoutSec) {
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  int flags = fcntl(fd, F_GETFL, 0);
  fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  struct sockaddr_in sa {};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(static_cast<uint16_t>(atoi(port.c_str())));
  if (inet_pton(AF_INET, ip.c_str(), &sa.sin_addr) != 1) {
    ::close(fd);
    return -1;
  }
  int rc = ::connect(fd, reinterpret_cast<struct sockaddr*>(&sa), sizeof sa);
  if (rc != 0 && errno == EINPROGRESS) {
    struct pollfd pfd {};
    pfd.fd = fd;
    pfd.events = POLLOUT;
    if (::poll(&pfd, 1, timeoutSec * 1000) > 0) {
      int soerr = 0;
      socklen_t sl = sizeof soerr;
      getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl);
      if (soerr == 0) rc = 0;
    }
  }
  if (rc != 0) {
    ::close(fd);
    return -1;
  }
  fcntl(fd, F_SETFL, flags);
  struct timeval tv {};
  tv.tv_sec = timeoutSec;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
  return fd;
}

// TLS 被掐的 IP 记下来，短时间内别再用（CDN 里个别节点会直接 reset 握手）
std::map<std::string, double> g_badIps;
std::mutex g_badIpsMu;

void markBadIp(const std::string& ip) {
  if (ip.empty()) return;
  std::lock_guard<std::mutex> lk(g_badIpsMu);
  g_badIps[ip] = nowSeconds() + 600;
}

bool isBadIp(const std::string& ip) {
  std::lock_guard<std::mutex> lk(g_badIpsMu);
  auto it = g_badIps.find(ip);
  if (it == g_badIps.end()) return false;
  if (it->second < nowSeconds()) {
    g_badIps.erase(it);
    return false;
  }
  return true;
}

int tcpConnect(const std::string& host, const std::string& port, int timeoutSec,
               std::string* err) {
  std::vector<std::string> ips;
  if (!resolveHost(host, timeoutSec > 5 ? 5 : timeoutSec, ips, err)) return -1;

  // 逐个试候选 IP：CDN 池里挂掉一两个节点是常态，别因为第一条记录死了就整个失败。
  // 最近 TLS 被打断过的 IP 排到最后，让新请求优先换节点。
  std::stable_sort(ips.begin(), ips.end(), [](const std::string& a, const std::string& b) {
    return static_cast<int>(isBadIp(a)) < static_cast<int>(isBadIp(b));  // 好的在前
  });
  int perTo = timeoutSec >= 6 ? 4 : timeoutSec;
  size_t tried = 0;
  std::string lastErr;
  for (int round = 0; round < 2; ++round) {
    for (const std::string& ip : ips) {
      if (tried >= 4) break;
      ++tried;
      int fd = connectIp(ip, port, perTo);
      if (fd >= 0) {
        // connectIp 为了快速换节点用的是短超时，连接成功后必须恢复成调用方的完整超时，
        // 否则搜索/下载这类慢接口会在 4 秒时被 SO_RCVTIMEO 打断。
        struct timeval tv {};
        tv.tv_sec = timeoutSec;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        dnsNoteSuccess(host, ip);
        g_lastConnectIp = ip + ":" + port;
        logInfo("http: tcp connected %s (as %s)", g_lastConnectIp.c_str(), host.c_str());
        return fd;
      }
      lastErr = std::string("connect failed to ") + ip;
      logWarn("http: %s", lastErr.c_str());
    }
    // 第一轮全部失败：多半是设备 DNS 被污染/缓存过期，当场作废并强制走 DoH 再试一次，
    // 否则用户第一次打开就要看到连接失败（下一次请求才自愈）。
    if (round == 1) break;
    dnsNoteFailure(host);
    {
      std::lock_guard<std::mutex> lk(g_dnsMutex);
      g_dnsFail[host] = g_dnsFail[host] < 1 ? 1 : g_dnsFail[host];
    }
    std::string rerr;
    std::vector<std::string> fresh;
    if (!resolveHost(host, timeoutSec > 6 ? 6 : timeoutSec, fresh, &rerr) || fresh.empty()) break;
    ips.swap(fresh);
    tried = 0;
  }
  dnsNoteFailure(host);  // 全挂：下次重新解析，并换一台 resolver
  if (err) {
    *err = lastErr;
    if (ips.size() > 1) *err += " (tried " + std::to_string(tried) + " ips)";
  }
  return -1;
}

bool g_insecureTls = false;   // 设备 CA 不全时降级，见 requestOnce 的重试
bool g_forceTls12 = false;    // 某些路由器/防火墙对 TLS1.3 握手包处理有问题，失败后再降一档

SSL_CTX* sslCtx() {
  static SSL_CTX* ctxSecure = nullptr;
  static SSL_CTX* ctxInsecure = nullptr;
  static SSL_CTX* ctxTls12 = nullptr;
  // 首帧可能被多个抓取线程同时撞上，必须串行化
  static std::mutex mu;
  std::lock_guard<std::mutex> lk(mu);
  SSL_CTX*& slot = g_forceTls12 ? ctxTls12 : (g_insecureTls ? ctxInsecure : ctxSecure);
  if (slot) return slot;
  SSL_library_init();
  SSL_load_error_strings();
  OpenSSL_add_all_algorithms();
  SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
  if (!ctx) return nullptr;
  SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
  if (g_forceTls12) SSL_CTX_set_max_proto_version(ctx, TLS1_2_VERSION);
  if (g_insecureTls || g_forceTls12) {
    SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, nullptr);
    slot = ctx;
    return ctx;
  }
  bool ok = false;
  if (!g_caFile.empty()) {
    ok = SSL_CTX_load_verify_locations(ctx, g_caFile.c_str(), nullptr) == 1;
    if (!ok) logWarn("http: load CA failed: %s", g_caFile.c_str());
  }
  if (!ok) ok = SSL_CTX_set_default_verify_paths(ctx) == 1;
  if (ok) {
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
  } else {
    // 设备上很可能没有 CA bundle；退化成不校验，否则整个联网功能不可用。
    logWarn("http: no CA bundle, TLS certificate verification disabled");
    SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, nullptr);
  }
  slot = ctx;
  return ctx;
}

bool readAll(int fd, SSL* ssl, std::string& out, size_t maxBytes) {
  char buf[16384];
  for (;;) {
    int n = ssl ? SSL_read(ssl, buf, sizeof buf) : static_cast<int>(::recv(fd, buf, sizeof buf, 0));
    if (n > 0) {
      out.append(buf, static_cast<size_t>(n));
      if (out.size() > maxBytes) return true;
      continue;
    }
    if (ssl) {
      int e = SSL_get_error(ssl, n);
      if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) continue;
      if (e == SSL_ERROR_ZERO_RETURN) return true;
      return !out.empty();
    }
    if (n == 0) return true;
    return !out.empty();
  }
}

bool sendAll(int fd, SSL* ssl, const std::string& data) {
  size_t off = 0;
  while (off < data.size()) {
    int n = ssl ? SSL_write(ssl, data.data() + off, static_cast<int>(data.size() - off))
                : static_cast<int>(::send(fd, data.data() + off, data.size() - off, 0));
    if (n <= 0) return false;
    off += static_cast<size_t>(n);
  }
  return true;
}

std::string lowerAscii(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

// 从 chunked 编码里取出实体
std::string decodeChunked(const std::string& in) {
  std::string out;
  size_t i = 0;
  while (i < in.size()) {
    size_t eol = in.find("\r\n", i);
    if (eol == std::string::npos) break;
    std::string lenLine = in.substr(i, eol - i);
    size_t sc = lenLine.find(';');
    if (sc != std::string::npos) lenLine = lenLine.substr(0, sc);
    long len = strtol(lenLine.c_str(), nullptr, 16);
    i = eol + 2;
    if (len <= 0) break;
    if (i + static_cast<size_t>(len) > in.size()) {
      out.append(in, i, in.size() - i);
      break;
    }
    out.append(in, i, static_cast<size_t>(len));
    i += static_cast<size_t>(len) + 2;
  }
  return out;
}

struct Parsed {
  int status = 0;
  std::string body;
  std::string location;
  std::vector<std::string> cookies;   // 每条 set-cookie 的 name=value 部分
};

bool parseResponse(const std::string& raw, Parsed& p, std::string* err) {
  size_t hdrEnd = raw.find("\r\n\r\n");
  if (hdrEnd == std::string::npos) {
    if (err) *err = "incomplete response header";
    return false;
  }
  std::string head = raw.substr(0, hdrEnd);
  std::string body = raw.substr(hdrEnd + 4);
  int status = 0;
  if (sscanf(head.c_str(), "HTTP/%*d.%*d %d", &status) != 1) {
    if (err) *err = "bad status line";
    return false;
  }
  p.status = status;
  std::string low = lowerAscii(head);
  if (low.find("transfer-encoding: chunked") != std::string::npos && status >= 200 &&
      status != 204 && status != 304) {
    body = decodeChunked(body);
  }
  // 收集所有 set-cookie 的 name=value（忽略属性）
  {
    size_t pos = 0;
    while ((pos = low.find("\r\nset-cookie:", pos)) != std::string::npos) {
      size_t vstart = pos + 13;
      size_t vend = raw.find("\r\n", vstart);
      if (vend == std::string::npos) break;
      std::string line = raw.substr(vstart, vend - vstart);
      size_t semi = line.find(';');
      if (semi != std::string::npos) line = line.substr(0, semi);
      line = trim(line);
      if (!line.empty()) p.cookies.push_back(line);
      pos = vend;
    }
  }
  size_t loc = low.find("\r\nlocation:");
  if (loc != std::string::npos) {
    size_t s = low.find(':', loc) + 1;
    size_t e = low.find("\r\n", s);
    std::string v = head.substr(s, e == std::string::npos ? std::string::npos : e - s);
    while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
    p.location = v;
  }
  p.body.swap(body);
  return true;
}

bool requestOnce(const Url& u, const std::string& hostHeader, const std::string& userAgent,
                 int timeoutSec, Parsed& out, std::string* err, const std::string& method = "GET",
                 const std::string& body = std::string(),
                 const std::string& contentType = std::string(),
                 const std::string& extraHeaders = std::string(), int ipTry = 0) {
  const ProxyCfg& pc = proxyCfg();
  int fd = -1;
  if (pc.on) {
    fd = tcpConnect(pc.host, pc.port, timeoutSec, err);
    if (fd < 0) {
      logWarn("http: proxy connect %s:%s failed (%s)", pc.host.c_str(), pc.port.c_str(),
              err ? err->c_str() : "?");
      return false;
    }
    if (u.https) {
      std::string creq = "CONNECT " + u.host + ":" + u.port + " HTTP/1.1\r\nHost: " + u.host +
                         ":" + u.port + "\r\n\r\n";
      if (!sendAll(fd, nullptr, creq)) {
        ::close(fd);
        if (err) *err = "proxy CONNECT send failed";
        return false;
      }
      // CONNECT 响应逐字节读到空行结束（之后就是隧道里的目标响应，不能整块读）
      std::string cresp;
      char ch = 0;
      while (cresp.size() < 4096) {
        ssize_t n = ::recv(fd, &ch, 1, 0);
        if (n <= 0) break;
        cresp += ch;
        if (cresp.size() >= 4 && cresp.compare(cresp.size() - 4, 4, "\r\n\r\n") == 0) break;
      }
      if (cresp.find(" 200 ") == std::string::npos) {
        if (err) *err = "proxy CONNECT refused: " + cresp.substr(0, 60);
        ::close(fd);
        return false;
      }
    }
  } else {
    fd = tcpConnect(u.host, u.port, timeoutSec, err);
  }
  if (fd < 0) {
    logWarn("http: tcp connect %s:%s failed (%s)", u.host.c_str(), u.port.c_str(),
            err ? err->c_str() : "?");
    return false;
  }

  SSL* ssl = nullptr;
  SSL_CTX* ctx = nullptr;
  if (u.https) {
    ctx = sslCtx();
    if (!ctx) {
      ::close(fd);
      if (err) *err = "no ssl context";
      return false;
    }
    ssl = SSL_new(ctx);
    if (!ssl) {
      ::close(fd);
      if (err) *err = "ssl alloc failed";
      return false;
    }
    SSL_set_fd(ssl, fd);
    SSL_set_tlsext_host_name(ssl, u.host.c_str());
    X509_VERIFY_PARAM* param = SSL_get0_param(ssl);
    X509_VERIFY_PARAM_set1_host(param, u.host.c_str(), 0);
    int hsRet = SSL_connect(ssl);
    if (hsRet != 1) {
      int sslErr = SSL_get_error(ssl, hsRet);
      unsigned long e = ERR_get_error();
      std::string detail = e ? ERR_error_string(e, nullptr) : "";
      long verify = SSL_get_verify_result(ssl);
      logWarn("http: tls handshake failed for %s ip=%s (ret=%d ssl_error=%d verify=%ld %s)",
              u.host.c_str(), g_lastConnectIp.c_str(), hsRet, sslErr, verify, detail.c_str());
      SSL_free(ssl);
      ::close(fd);
      // 掌机系统的 CA bundle 往往不全，证书校验失败时降级重连一次
      if (!g_insecureTls) {
        g_insecureTls = true;
        logWarn("http: retry %s without certificate verification", u.host.c_str());
        return requestOnce(u, hostHeader, userAgent, timeoutSec, out, err, method, body, contentType,
                           extraHeaders, ipTry);
      }
      if (!g_forceTls12) {
        g_forceTls12 = true;
        logWarn("http: retry %s with TLS 1.2 only", u.host.c_str());
        return requestOnce(u, hostHeader, userAgent, timeoutSec, out, err, method, body, contentType,
                           extraHeaders, ipTry);
      }
      // 同一域名还有别的 IP：把这个被打断的节点拉黑，换一个再试
      if (ipTry < 3) {
        size_t colon = g_lastConnectIp.rfind(':');
        std::string badIp = colon == std::string::npos ? g_lastConnectIp : g_lastConnectIp.substr(0, colon);
        markBadIp(badIp);
        logWarn("http: %s tls blocked on %s, retry with another ip (%d)", u.host.c_str(),
                badIp.c_str(), ipTry + 1);
        return requestOnce(u, hostHeader, userAgent, timeoutSec, out, err, method, body, contentType,
                           extraHeaders, ipTry + 1);
      }
      if (err) *err = std::string("tls: ") + detail;
      return false;
    }
  }

  // 走代理的 http 目标要用绝对形式请求行；https 目标是隧道，仍用 origin-form
  std::string target = u.path;
  if (proxyCfg().on && !u.https) target = "http://" + hostHeader + u.path;
  std::string req = method + " " + target + " HTTP/1.1\r\n";
  req += "Host: " + hostHeader + "\r\n";
  req += "User-Agent: " + userAgent + "\r\n";
  // 调用方 extraHeaders 里自带 Accept 时不再发内置的（重复头会被服务端取先出现的，
  // 内置里带 image/webp 会让 hamreus CDN 协商成 stb 解不了的 WebP）
  if (extraHeaders.find("Accept:") == std::string::npos)
    req += "Accept: text/html,application/json,image/jpeg,image/png,image/*,*/*\r\n";
  req += "Accept-Language: zh-CN,zh;q=0.9\r\n";
  req += "Accept-Encoding: identity\r\n";
  // Referer 由调用方通过 extraHeaders 传入（不同站点不同），这里不再硬编码。
  if (!extraHeaders.empty()) req += extraHeaders;   // 调用方给的头（Cookie / X-Tt-Token ...）
  if (!body.empty() || method == "POST") {
    req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    if (!contentType.empty()) req += "Content-Type: " + contentType + "\r\n";
  }
  req += "Connection: close\r\n\r\n";
  if (!body.empty()) req += body;

  bool ok = sendAll(fd, ssl, req);
  if (!ok) logWarn("http: send %s %s failed errno=%d reqLen=%zu", method.c_str(), u.host.c_str(), errno, req.size());
  std::string raw;
  if (ok) ok = readAll(fd, ssl, raw, 32u * 1024 * 1024);
  if (!ok) logWarn("http: recv %s %s failed errno=%d rawLen=%zu", method.c_str(), u.host.c_str(), errno, raw.size());
  if (ssl) SSL_free(ssl);
  ::close(fd);
  if (!ok && raw.empty()) {
    if (err && err->empty()) *err = "send/recv failed";
    return false;
  }
  return parseResponse(raw, out, err);
}

}  // namespace

// 用户配置的代理：改变后下次请求即生效（proxyCfg 会重新解析）
void httpSetProxy(const std::string& spec) {
  std::lock_guard<std::mutex> lk(g_proxyMu);
  g_proxySpec = spec;
  g_proxyReady = false;
}


void httpSetCaFile(const std::string& path) { g_caFile = path; }
void httpSetUserAgent(const std::string& ua) {
  if (!ua.empty()) g_userAgent = ua;
}

bool builtinFetch(const std::string& url, const std::string& extraHeaders, int timeoutSec,
                  HttpResult& out, std::string* err) {
  std::string cur = url;
  const std::string ua = g_userAgent;
  for (int hop = 0; hop < 6; ++hop) {
    Url u;
    if (!parseUrl(cur, u)) {
      if (err) *err = "bad url";
      return false;
    }
    std::string hostHeader = u.host;
    if ((u.https && u.port != "443") || (!u.https && u.port != "80")) hostHeader += ":" + u.port;
    Parsed p;
    std::string e2;
    if (!requestOnce(u, hostHeader, ua, timeoutSec, p, &e2, "GET", std::string(), std::string(),
                     extraHeaders)) {
      if (err) *err = e2;
      return false;
    }
    if ((p.status == 301 || p.status == 302 || p.status == 303 || p.status == 307 ||
         p.status == 308) &&
        !p.location.empty()) {
      if (p.location[0] == '/') {
        cur = std::string(u.https ? "https://" : "http://") + hostHeader + p.location;
      } else {
        cur = p.location;
      }
      continue;
    }
    out.status = p.status;
    out.body.swap(p.body);
    out.cookies = p.cookies;
    return true;
  }
  if (err) *err = "too many redirects";
  return false;
}

// POST application/x-www-form-urlencoded，并自动跟随重定向（番茄登录接口会 307）
static bool postWith(const std::string& url, const std::string& body,
                     const std::string& contentType, const std::string& extraHeaders,
                     int timeoutSec, HttpResult& out, std::string* err) {
  std::string cur = url;
  const std::string ua =
      "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) "
      "Chrome/120.0.0.0 Safari/537.36";
  for (int hop = 0; hop < 6; ++hop) {
    Url u;
    if (!parseUrl(cur, u)) {
      if (err) *err = "bad url";
      return false;
    }
    std::string hostHeader = u.host;
    if ((u.https && u.port != "443") || (!u.https && u.port != "80")) hostHeader += ":" + u.port;
    Parsed p;
    std::string e2;
    if (!requestOnce(u, hostHeader, ua, timeoutSec, p, &e2, "POST", body, contentType,
                     extraHeaders)) {
      if (err) *err = e2;
      return false;
    }
    if ((p.status == 301 || p.status == 302 || p.status == 303 || p.status == 307 ||
         p.status == 308) &&
        !p.location.empty()) {
      if (p.location[0] == '/') {
        cur = std::string(u.https ? "https://" : "http://") + hostHeader + p.location;
      } else {
        cur = p.location;
      }
      continue;
    }
    out.status = p.status;
    out.body.swap(p.body);
    out.cookies = p.cookies;
    return true;
  }
  if (err) *err = "too many redirects";
  return false;
}

bool builtinPostForm(const std::string& url, const std::string& formBody,
                     const std::string& extraHeaders, int timeoutSec, HttpResult& out,
                     std::string* err) {
  return postWith(url, formBody, "application/x-www-form-urlencoded", extraHeaders, timeoutSec,
                  out, err);
}

bool builtinPostJson(const std::string& url, const std::string& jsonBody,
                     const std::string& extraHeaders, int timeoutSec, HttpResult& out,
                     std::string* err) {
  return postWith(url, jsonBody, "application/json", extraHeaders, timeoutSec, out, err);
}

bool builtinDownload(const std::string& url, const std::string& savePath, int timeoutSec,
                     std::string* err) {
  return builtinDownloadH(url, savePath, std::string(), timeoutSec, err);
}

bool builtinDownloadH(const std::string& url, const std::string& savePath,
                      const std::string& extraHeaders, int timeoutSec, std::string* err) {
  HttpResult r;
  if (!builtinFetch(url, extraHeaders, timeoutSec, r, err)) return false;
  if (r.status < 200 || r.status >= 300 || r.body.empty()) {
    if (err) *err = "http " + std::to_string(r.status);
    return false;
  }
  FILE* f = fopen(savePath.c_str(), "wb");
  if (!f) {
    if (err) *err = "open failed";
    return false;
  }
  size_t w = fwrite(r.body.data(), 1, r.body.size(), f);
  fclose(f);
  if (w != r.body.size()) {
    ::remove(savePath.c_str());
    if (err) *err = "short write";
    return false;
  }
  return true;
}

}  // namespace fq
