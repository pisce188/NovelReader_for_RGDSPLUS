// 系统信息：时钟、电量、指示灯
//
// 电量取 cw2015（真正的库仑计，charge_now/charge_full 跟着放电走）。
// rk817 的 battery/capacity 只是按电压估，差十几点很常见，仅作兜底。
#pragma once

#include <string>

namespace fq {

struct BatteryInfo {
  int percent = -1;      // 0..100；-1 = 读不到
  bool charging = false; // 正在充电
  bool full = false;     // 已充满
  bool acOnline = false; // 接着电源
  bool valid() const { return percent >= 0; }
};

// "HH:MM"，24 小时制
std::string clockText();

// 读一次电量（建议 ≥2s 一次）
BatteryInfo readBattery();

// 关/开电源+充电指示灯。on=false 时尽量都关掉；失败的节点静默跳过。
void setIndicatorLeds(bool on);

}  // namespace fq
