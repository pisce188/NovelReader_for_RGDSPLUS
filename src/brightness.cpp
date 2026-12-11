// 屏幕亮度：优先走 /dev/disp（RK3568 显示控制器，ioctl 0x102/0x103，
// 与系统菜单同一通道），失败时回退到 /sys/class/backlight（两块屏可能各一个）。
//
// ROCreader 的实测口径：
//   disp 原始值 0..255，可用区间 20..226；UI 等级 0..8。
//   ioctl(0x103) 的返回值就是当前原始亮度。
#include "brightness.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

#include "core.h"

namespace fq {
namespace {

constexpr int kDispRawMax = 255;
constexpr unsigned long kDispSetBrightness = 0x102;
constexpr unsigned long kDispGetBrightness = 0x103;

// 记住每个 sysfs 设备在"我们第一次动它之前"的原始值，用来实现"跟随系统"
std::map<std::string, int> g_original;
std::map<std::string, int> g_offSaved;
bool g_savedOriginal = false;
int g_dispOriginal = -1;

int readInt(const std::string& path, int def) {
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return def;
  char buf[64] = {0};
  size_t n = fread(buf, 1, sizeof(buf) - 1, f);
  fclose(f);
  if (n == 0) return def;
  return std::atoi(buf);
}

bool writeInt(const std::string& path, int v, std::string* err) {
  FILE* f = fopen(path.c_str(), "wb");
  if (!f) {
    if (err) *err = path + ": " + std::strerror(errno);
    return false;
  }
  int n = std::fprintf(f, "%d\n", v);
  int saved = ferror(f);
  fclose(f);
  if (n <= 0 || saved) {
    if (err) *err = path + ": 写入失败";
    return false;
  }
  return true;
}

std::vector<std::string> scanClass(const char* dirPath, const char* suffix) {
  std::vector<std::string> out;
  DIR* d = opendir(dirPath);
  if (!d) return out;
  while (struct dirent* e = readdir(d)) {
    if (e->d_name[0] == '.') continue;
    std::string name = e->d_name;
    if (suffix && name.find(suffix) == std::string::npos) continue;
    std::string base = std::string(dirPath) + "/" + name;
    struct stat st;
    if (stat((base + "/brightness").c_str(), &st) != 0) continue;
    if (stat((base + "/max_brightness").c_str(), &st) != 0) continue;
    out.push_back(base);
  }
  closedir(d);
  std::sort(out.begin(), out.end());
  return out;
}

// /dev/disp 一次性探测：打开成功即认为这条通道可用。
int dispFd() {
  static int fd = -2;
  if (fd != -2) return fd;
  const char* env = getenv("NOVELDL_DISP_DEVICE");
  const char* path = (env && *env) ? env : "/dev/disp";
  fd = open(path, O_RDWR);
  if (fd < 0) {
    logInfo("brightness: disp unavailable (%s: %s), sysfs fallback", path, std::strerror(errno));
  } else {
    logInfo("brightness: disp channel %s", path);
  }
  return fd;
}

int dispReadRaw() {
  const int fd = dispFd();
  if (fd < 0) return -1;
  unsigned long args[4] = {0, 0, 0, 0};
  const int rc = ioctl(fd, kDispGetBrightness, args);
  if (rc < 0) {
    logWarn("brightness: disp read failed: %s", std::strerror(errno));
    return -1;
  }
  int raw = rc;
  if (raw > kDispRawMax) raw = kDispRawMax;
  return raw;
}

bool dispWriteRaw(int raw, std::string* err) {
  const int fd = dispFd();
  if (fd < 0) {
    if (err) *err = "没有 /dev/disp";
    return false;
  }
  if (raw < 0) raw = 0;
  if (raw > kDispRawMax) raw = kDispRawMax;
  unsigned long args[4] = {0, static_cast<unsigned long>(raw), 0, 0};
  const int rc = ioctl(fd, kDispSetBrightness, args);
  if (rc < 0) {
    if (err) *err = std::string("disp 写入失败: ") + std::strerror(errno);
    return false;
  }
  logInfo("brightness: disp -> %d/%d", raw, kDispRawMax);
  return true;
}

}  // namespace

// 允许用 NOVELDL_BACKLIGHT_DIR 指向别的目录（容器/测试用）
static const char* backlightBase() {
  const char* env = getenv("NOVELDL_BACKLIGHT_DIR");
  return (env && *env) ? env : "/sys/class/backlight";
}

std::vector<std::string> backlightDevices() {
  std::vector<std::string> devs = scanClass(backlightBase(), nullptr);
  if (!devs.empty()) return devs;
  devs = scanClass("/sys/class/leds", "backlight");
  return devs;
}

int brightnessMax(const std::string& dev) {
  int max = readInt(dev + "/max_brightness", 0);
  return max > 0 ? max : 255;
}

bool hasBrightness() { return dispFd() >= 0 || !backlightDevices().empty(); }

bool applyBrightnessRaw(int raw, std::string* err) {
  raw = std::max(0, std::min(kDispRawMax, raw));
  bool any = false;
  bool ok = false;
  if (dispFd() >= 0) {
    if (g_dispOriginal < 0) g_dispOriginal = dispReadRaw();
    any = true;
    std::string e2;
    ok = dispWriteRaw(raw, &e2);
    if (!ok && err) *err = e2;
  }
  std::vector<std::string> devs = backlightDevices();
  for (const std::string& dev : devs) {
    any = true;
    int max = brightnessMax(dev);
    int v = raw;
    if (v > max) v = max;
    if (!g_savedOriginal) g_original[dev] = readInt(dev + "/brightness", -1);
    std::string e2;
    if (!writeInt(dev + "/brightness", v, &e2)) {
      if (!ok && err) *err = e2;
      continue;
    }
    ok = true;
    logInfo("brightness: %s -> %d/%d (raw)", dev.c_str(), v, max);
  }
  if (!any) {
    if (err) *err = "没有找到亮度通道";
    return false;
  }
  if (ok) g_savedOriginal = true;
  return ok;
}

bool screenOff(std::string* err) {
  bool any = false;
  bool ok = false;
  if (dispFd() >= 0) {
    any = true;
    std::string e2;
    ok = dispWriteRaw(0, &e2);
    if (!ok && err) *err = e2;
  }
  std::vector<std::string> devs = backlightDevices();
  for (const std::string& dev : devs) {
    any = true;
    if (g_offSaved.find(dev) == g_offSaved.end()) g_offSaved[dev] = readInt(dev + "/brightness", -1);
    std::string e2;
    if (!writeInt(dev + "/brightness", 0, &e2)) {
      if (!ok && err) *err = e2;
      continue;
    }
    ok = true;
  }
  if (!any) {
    if (err) *err = "没有亮度通道";
    return false;
  }
  if (ok) logInfo("brightness: screen off (lid closed)");
  return ok;
}

bool restoreScreen() {
  bool any = false;
  for (auto& kv : g_offSaved) {
    if (kv.second < 0) continue;
    std::string e2;
    if (writeInt(kv.first + "/brightness", kv.second, &e2)) any = true;
  }
  g_offSaved.clear();
  if (g_dispOriginal >= 0) {
    std::string e2;
    if (dispWriteRaw(g_dispOriginal, &e2)) any = true;
  }
  if (any) logInfo("brightness: screen restored (lid opened)");
  return any;
}

int screenBacklightRaw(const std::string& dev) { return readInt(dev + "/brightness", -1); }

bool restoreBrightness() {
  bool ok = false;
  if (g_dispOriginal >= 0) {
    std::string e2;
    if (dispWriteRaw(g_dispOriginal, &e2)) ok = true;
    g_dispOriginal = -1;
  }
  for (auto& kv : g_original) {
    if (kv.second < 0) continue;
    std::string e2;
    if (!writeInt(kv.first + "/brightness", kv.second, &e2)) continue;
    ok = true;
    logInfo("brightness: %s restored to %d", kv.first.c_str(), kv.second);
  }
  g_original.clear();
  g_savedOriginal = false;
  return ok;
}

bool suspendForLid(std::string* err, long* sleptMs) {
  const char* script = "/mnt/mod/ctrl/pwr_new.sh";
  if (access(script, X_OK) != 0) {
    if (err) *err = std::string("找不到 ") + script;
    return false;
  }
  sync();
  logInfo("power: lid closed -> suspend");
  auto t0 = std::chrono::steady_clock::now();
  int rc = system("/mnt/mod/ctrl/pwr_new.sh auto >/dev/null 2>&1");
  long dt = static_cast<long>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
          .count());
  logInfo("power: resumed after %ld ms (rc=%d)", dt, rc);
  if (sleptMs) *sleptMs = dt;
  if (rc != 0) {
    if (err) *err = "pwr_new.sh 返回非 0";
    return false;
  }
  return true;
}

}  // namespace fq
