#include "sysinfo.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "core.h"

namespace fq {
namespace {

int readIntFile(const std::string& path, int def) {
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return def;
  char buf[64] = {0};
  size_t n = fread(buf, 1, sizeof(buf) - 1, f);
  fclose(f);
  if (n == 0) return def;
  return atoi(buf);
}

std::string readStrFile(const std::string& path) {
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return std::string();
  char buf[128] = {0};
  size_t n = fread(buf, 1, sizeof(buf) - 1, f);
  fclose(f);
  std::string s(buf, n);
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
  return s;
}

bool writeIntFile(const std::string& path, int v, std::string* err) {
  FILE* f = fopen(path.c_str(), "wb");
  if (!f) {
    if (err) *err = path;
    return false;
  }
  fprintf(f, "%d", v);
  fclose(f);
  return true;
}

}  // namespace

std::string clockText() {
  time_t now = time(nullptr);
  struct tm tmv;
  if (!localtime_r(&now, &tmv)) return std::string("--:--");
  char buf[16];
  snprintf(buf, sizeof(buf), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
  return std::string(buf);
}

BatteryInfo readBattery() {
  BatteryInfo bi;
  bi.acOnline = readIntFile("/sys/class/power_supply/ac/online", -1) == 1;
  std::string st = readStrFile("/sys/class/power_supply/battery/status");
  bi.charging = (st == "Charging");
  bi.full = (st == "Full");

  // cw2015 是真正的库仑计（charge_now/charge_full 算百分比，跟着放电走）；
  // rk817 的 battery/capacity 只是按电压瞎猜，差十几点是常事，只做兜底。
  int pct = readIntFile("/sys/class/power_supply/cw2015-battery/capacity", -1);
  if (pct < 0) pct = readIntFile("/sys/class/power_supply/battery/capacity", -1);
  if (pct >= 0 && pct <= 100) bi.percent = pct;
  return bi;
}

void setIndicatorLeds(bool on) {
  // 充电灯：loadapp.sh 启动时把 chrg_dev 写成 1，0 = 灭
  // 工作灯：work_led 0 = 灭，非 0 = 亮
  std::string e;
  writeIntFile("/sys/class/anbernic_misc/chrg_dev", on ? 1 : 0, &e);
  writeIntFile("/sys/class/anbernic_misc/work_led", on ? 10 : 0, &e);
  logInfo("leds: chrg_dev=%d work_led=%d", on ? 1 : 0, on ? 10 : 0);
}

}  // namespace fq
