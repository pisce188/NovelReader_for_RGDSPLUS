// novel_reader —— 平台层：机型探测 / 双屏渲染 / 手柄与键盘输入
#pragma once

#include <SDL.h>

#include "wlview.h"

#include <string>
#include <vector>

#include "core.h"

namespace fq {

// ---------------------------------------------------------------- 屏幕
struct ScreenInfo {
  int windowW = 2048;   // 物理窗口（两块屏拼成一个）
  int windowH = 768;
  int panelW = 1024;    // 单块屏
  int panelH = 768;
  int canvasW = 1024;   // 逻辑画布（竖版 = 上下两屏叠起来）
  int canvasH = 1536;
  bool portrait = true;
  std::string model;
  std::string profileName;
};

// 探测机型：环境变量 → /oem/board.ini → device-tree → 可执行文件名 → 默认
ScreenInfo detectScreen();

// ---------------------------------------------------------------- 按键
enum class Btn {
  Up = 0,
  Down,
  Left,
  Right,
  A,
  B,
  X,
  Y,
  L1,
  L2,
  R1,
  R2,
  Start,
  Select,
  Menu,
  VolUp,
  VolDown,
  Power,
  Quit,
  Count
};
constexpr int kBtnCount = static_cast<int>(Btn::Count);
const char* btnName(Btn b);

struct InputState {
  bool down[kBtnCount] = {};
  bool pressed[kBtnCount] = {};
  bool released[kBtnCount] = {};
  bool repeat[kBtnCount] = {};
  // 摇杆（未使用时为 0）；x/y ∈ [-1,1]
  float axisX = 0;
  float axisY = 0;

  // 触摸（下屏电阻/电容屏）。坐标已换算到画布像素空间：
  // 单屏触摸设备给出 0..panelW / panelH，这里再平移到画布下半（y += panelH）。
  // 没有任何触摸设备时 touchAvailable 为 false，界面不会画触摸提示。
  bool touchAvailable = false;
  bool touchDown = false;      // 手指当前是否在屏上
  bool touchMoved = false;     // 本帧触摸坐标发生变化（拖动）
  bool touchPressed = false;   // 本帧按下
  bool touchReleased = false;  // 本帧抬起（坐标仍是抬起点）
  int touchX = 0;
  int touchY = 0;

  // 本帧有任何输入动作（用于脏标记重绘）
  bool anyAction() const {
    if (touchPressed || touchReleased || touchMoved) return true;
    for (int i = 0; i < kBtnCount; ++i) {
      if (pressed[i] || released[i] || repeat[i]) return true;
    }
    return false;
  }

  void beginFrame() {
    for (int i = 0; i < kBtnCount; ++i) {
      pressed[i] = false;
      released[i] = false;
      repeat[i] = false;
    }
    // 触摸的按下/抬起是单帧事件；touchDown/touchX/touchY 由 pumpEvents 维护
    touchPressed = false;
    touchReleased = false;
    touchMoved = false;
  }
};

// ---------------------------------------------------------------- 平台
// RGDS Plus 固件把触摸屏默认交给系统菜单（/sys/class/anbernic_misc/tpctrl = 1），
// 应用要写 0 才能从 evdev 收到触摸事件；退出时必须还原原值。
bool touchRawEnable(std::string* err);
void touchRawRestore();

class Platform {
 public:
  Platform();
  ~Platform();

  bool init(const std::string& appName, const ScreenInfo& screen);
  // 打印 /dev/input 下所有 event 设备的名称与能力（诊断触摸屏用）
  static void dumpInputs();
  // 监听触摸屏 N 秒，把原始事件打出来（诊断"点下去发了什么"）
  static void dumpTouchEvents(int seconds);
  // 真机诊断：同时监听所有 /dev/input/event*，seconds 秒后把「哪个节点来了事件、
  // 事件样本(type/code/value)」写进 report。触摸测试页后台调用。
  static bool scanTouchLive(int seconds, std::string& report);
  void shutdown();

  // 合盖（hall 传感器 / SW_LID）：真机上有盖子传感器时可用
  bool lidClosed() const { return lidClosed_; }
  bool lidSupported() const { return lidSupported_; }

  // 事件泵：填好 InputState
  bool pumpEvents(InputState& in);  // 返回 false 表示收到退出事件

  // 渲染：begin() 把 target 切到离屏画布并清屏；end() 贴两屏并 present
  void begin();
  void end();

  SDL_Renderer* renderer() const { return renderer_; }
  SDL_Texture* canvas() const { return canvas_; }
  const ScreenInfo& screen() const { return screen_; }

  // 渲染到离屏画布时用的 viewport 恢复点
  void pushCanvas();
  void popTarget();

  // 无头模式（容器内出图）
  bool headless() const { return headless_; }
  // 保存当前画面（headless 调试用），返回文件路径
  bool saveFrame(const std::string& path);

 private:
  void initEvdev();
  void pollEvdev(InputState& in);
  void pollKeyboard(InputState& in);

  ScreenInfo screen_;
  SDL_Window* window_ = nullptr;
  SDL_Renderer* renderer_ = nullptr;
  SDL_Texture* canvas_ = nullptr;
  bool headless_ = false;
  bool inited_ = false;
  bool wlActive_ = false;
  WlView wlTop_;
  WlView wlBot_;
  std::vector<uint8_t> wlPixels_;

  struct FdSource {
    int fd = -1;
    std::string name;
    bool isTouch = false;
    bool isSwitch = false;  // EV_SW 设备（合盖传感器）
    int minX = 0, maxX = 0, minY = 0, maxY = 0;
    int rawX = 0, rawY = 0;
    bool touching = false;
    bool seen = false;
    bool logged = false;
  };
  std::vector<FdSource> evdev_;
  int lastEmitMs_[kBtnCount] = {};
  bool lidClosed_ = false;
  bool lidSupported_ = false;
  std::string lidSysPath_;
  uint32_t lidPollAt_ = 0;
  int lidDebounce_ = 0;
  void pollLidSysfs();
  bool rawDown_[kBtnCount] = {};
  double downSince_[kBtnCount] = {};
  bool repeatDone_[kBtnCount] = {};
  Uint32 lastDownMs_[kBtnCount] = {};  // 最近一次"按下/重复"的时刻，用于长按去抖
};

}  // namespace fq
