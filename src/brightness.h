// 屏幕亮度：系统级控制。优先 /dev/disp（与系统菜单同一通道），sysfs 兜底。
#pragma once

#include <string>

namespace fq {

// 是否有可用的亮度通道（/dev/disp 或 backlight sysfs）
bool hasBrightness();

// 原始亮度（0..255）与最大值（255）
int brightnessRawValue();
int brightnessRawMax();
bool applyBrightnessRaw(int raw, std::string* err);

// 恢复到本进程第一次改亮度之前的值（"跟随系统"）
bool restoreBrightness();

// 合盖息屏：背光写 0（记住当前值），开盖后 restoreScreen() 还原
bool screenOff(std::string* err);
bool restoreScreen();
int screenBacklightRaw(const std::string& dev);

// 合盖挂起：调系统脚本 /mnt/mod/ctrl/pwr_new.sh auto（按 system.cfg 的 power.lock）
bool suspendForLid(std::string* err, long* sleptMs = nullptr);

}  // namespace fq
