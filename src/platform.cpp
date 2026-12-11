#include "platform.h"

#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>

namespace fq {

const char* btnName(Btn b) {
  switch (b) {
    case Btn::Up: return "Up";
    case Btn::Down: return "Down";
    case Btn::Left: return "Left";
    case Btn::Right: return "Right";
    case Btn::A: return "A";
    case Btn::B: return "B";
    case Btn::X: return "X";
    case Btn::Y: return "Y";
    case Btn::L1: return "L1";
    case Btn::L2: return "L2";
    case Btn::R1: return "R1";
    case Btn::R2: return "R2";
    case Btn::Start: return "Start";
    case Btn::Select: return "Select";
    case Btn::Menu: return "Menu";
    case Btn::VolUp: return "VolUp";
    case Btn::VolDown: return "VolDown";
    case Btn::Power: return "Power";
    case Btn::Quit: return "Quit";
    default: return "?";
  }
}

namespace {

std::string readFileTrim(const std::string& path) {
  std::ifstream f(path);
  if (!f) return "";
  std::string s;
  std::getline(f, s);
  return trim(s);
}

// 归一化：小写 + 只留字母数字
std::string normalizeModel(const std::string& s) {
  std::string o;
  for (char c : s) {
    if (c >= 'A' && c <= 'Z') {
      o.push_back(static_cast<char>(c - 'A' + 'a'));
    } else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
      o.push_back(c);
    }
  }
  return o;
}

std::string readBoardIniModel() {
  const char* paths[] = {"/oem/board.ini", "/mnt/vendor/oem/board.ini"};
  for (const char* p : paths) {
    std::ifstream f(p);
    if (!f) continue;
    std::string line;
    while (std::getline(f, line)) {
      line = trim(line);
      if (line.empty() || line[0] == '#') continue;
      size_t eq = line.find('=');
      if (eq == std::string::npos) continue;
      std::string k = lowerAscii(trim(line.substr(0, eq)));
      std::string v = trim(line.substr(eq + 1));
      if (!v.empty() && (v.front() == '"' || v.front() == '\'')) v = v.substr(1);
      if (!v.empty() && (v.back() == '"' || v.back() == '\'')) v.pop_back();
      if (k == "model" || k == "board" || k == "device_model" || k == "machine") {
        if (!v.empty()) return v;
      }
    }
  }
  return "";
}

std::string executableStem() {
  char buf[4096];
  ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  if (n <= 0) return "";
  std::string exe(buf, static_cast<size_t>(n));
  size_t slash = exe.find_last_of('/');
  std::string base = (slash == std::string::npos) ? exe : exe.substr(slash + 1);
  size_t dot = base.find_last_of('.');
  if (dot != std::string::npos && dot > 0) base = base.substr(0, dot);
  return base;
}

struct ModelRule {
  const char* needle;   // 归一化后的机型关键字（长别名优先）
  int panelW;
  int panelH;
  const char* name;
};

const ModelRule kRules[] = {
    {"rgdsplus", 1024, 768, "RG DS Plus"},
    {"rgds", 1024, 768, "RG DS"},
    {"rg34xxsp", 720, 480, "RG34XX SP"},
    {"rg34xx", 720, 480, "RG34XX"},
    {"rg35xx", 640, 480, "RG35XX"},
    {"rg40xx", 640, 480, "RG40XX"},
    {"rg28xx", 640, 480, "RG28XX"},
    {"rgcubexx", 720, 480, "RG CubeXX"},
};

}  // namespace

ScreenInfo detectScreen() {
  ScreenInfo s;
  std::string model;
  if (const char* env = getenv("APP_DEVICE_MODEL")) model = env;
  if (model.empty()) model = readBoardIniModel();
  if (model.empty()) model = readFileTrim("/proc/device-tree/model");
  if (model.empty()) model = executableStem();

  std::string norm = normalizeModel(model);
  s.model = model.empty() ? "unknown" : model;
  s.profileName = "default";
  s.panelW = 1024;
  s.panelH = 768;
  for (const auto& r : kRules) {
    if (norm.find(r.needle) != std::string::npos) {
      s.panelW = r.panelW;
      s.panelH = r.panelH;
      s.profileName = r.name;
      break;
    }
  }
  // 允许显式覆盖（调试 / 出图）
  if (const char* w = getenv("NOVELDL_PANEL_W")) s.panelW = atoi(w);
  if (const char* h = getenv("NOVELDL_PANEL_H")) s.panelH = atoi(h);

  // 默认竖版单窗口：1024×1536，画布原样贴上，上屏=上半、下屏=下半。
  // （横版 2048×768 用 NOVELDL_WINDOW_HORIZONTAL=1 切回去）
  const char* horiz = getenv("NOVELDL_WINDOW_HORIZONTAL");
  const bool horizontal = horiz && horiz[0] == '1';
  if (horizontal) {
    s.windowW = s.panelW * 2;
    s.windowH = s.panelH;
  } else {
    s.windowW = s.panelW;
    s.windowH = s.panelH * 2;
  }
  if (const char* ow = getenv("NOVELDL_WINDOW_W")) s.windowW = atoi(ow);
  if (const char* oh = getenv("NOVELDL_WINDOW_H")) s.windowH = atoi(oh);
  s.portrait = !horizontal;
  s.canvasW = s.panelW;
  s.canvasH = s.panelH * 2;
  return s;
}

// ================================================================ Platform
Platform::Platform() = default;
Platform::~Platform() { shutdown(); }

bool Platform::init(const std::string& appName, const ScreenInfo& screen) {
  screen_ = screen;
  const char* vd = SDL_getenv("SDL_VIDEODRIVER");
  headless_ = (vd && std::string(vd) == "dummy");

  // 有合成器但没显式指定驱动时，走“SDL 离屏渲染 + 自己用 wl_shm 贴屏”。
  // 这样不依赖 EGL/GLES，也就绕开了 SDL wayland 后端 software renderer 的崩溃路径。
  const bool vdOffscreen = vd && std::string(vd) == "offscreen";
  if ((!vd || vdOffscreen) && wlEnvAvailable()) {
    if (!vd) setenv("SDL_VIDEODRIVER", "offscreen", 1);
    wlActive_ = true;
    logInfo("display: offscreen render + wl_shm present");
  }

  // 先连合成器，用 xdg_toplevel configure 给出的真实尺寸建窗口。
  // 之前在图上猜 2048×768 / 1024×1536 都会错位，因为 Weston 会把窗口缩放或居中。
  if (wlActive_) {
    // 掌机的 Weston 把两块屏当两个独立 output，一个窗口只能占一块。
    // 所以开两个顶层窗口，各自全屏到 output #0 / #1，分别显示画布上/下半。
    if (!wlTop_.init(screen_.panelW, screen_.panelH, appName.c_str(), 0)) {
      logWarn("wlTop init failed (%s), headless fallback", wlTop_.error().c_str());
      wlActive_ = false;
    } else {
      const int outs = wlTop_.outputCount();
      logInfo("display: two-surface mode, outputs=%d", outs);
      if (outs >= 2 && !wlBot_.init(screen_.panelW, screen_.panelH, appName.c_str(), 1)) {
        logWarn("wlBot init failed (%s) — only top screen will show", wlBot_.error().c_str());
      }
      // SDL 侧始终按画布尺寸渲染（1024x1536），贴屏时再拆成两半
      screen_.windowW = screen_.canvasW;
      screen_.windowH = screen_.canvasH;
    }
  }

  // 与 fqreader（真机触摸已验证可用）一致：SDL_Init 之后再打开 evdev，不做 EVIOCGRAB。
  // 之前"先 grab 防 SDL 抢设备"的假设被真机日志证伪（grab 成功却零事件），已回退。
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | SDL_INIT_EVENTS) != 0) {
    logError("SDL_Init failed: %s", SDL_GetError());
    return false;
  }
  logInfo("video driver=%s model=%s panel=%dx%d canvas=%dx%d%s",
          SDL_GetCurrentVideoDriver(), screen_.profileName.c_str(), screen_.panelW,
          screen_.panelH, screen_.canvasW, screen_.canvasH, headless_ ? " (headless)" : "");

  // 掌机上是 kiosk 全屏；用 BORDERLESS 让 compositor 自己贴满，避免
  // xdg_toplevel_set_fullscreen 在不同 Weston 版本上的差异。
  Uint32 flags = SDL_WINDOW_SHOWN | SDL_WINDOW_BORDERLESS;
  if (headless_) flags = SDL_WINDOW_HIDDEN;
  SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
  logInfo("creating window %dx%d", screen_.windowW, screen_.windowH);
  window_ = SDL_CreateWindow(appName.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                             screen_.windowW, screen_.windowH, flags);
  if (!window_) {
    logError("CreateWindow failed: %s", SDL_GetError());
    return false;
  }
  logInfo("window created ok");

  logInfo("creating renderer");
  renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_SOFTWARE);
  if (!renderer_) {
    logWarn("software renderer unavailable (%s), trying default", SDL_GetError());
    renderer_ = SDL_CreateRenderer(window_, -1, 0);
  }
  if (!renderer_) {
    logError("CreateRenderer failed: %s", SDL_GetError());
    return false;
  }
  SDL_RendererInfo ri{};
  SDL_GetRendererInfo(renderer_, &ri);
  logInfo("renderer=%s flags=0x%x", ri.name ? ri.name : "?", ri.flags);

  SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
  SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);

  canvas_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET,
                              screen_.canvasW, screen_.canvasH);
  if (!canvas_) {
    logError("canvas texture failed: %s", SDL_GetError());
    return false;
  }

  if (wlActive_) {
    wlPixels_.assign((size_t)screen_.windowW * (size_t)screen_.windowH * 4u, 0);
  }

  initEvdev();
  inited_ = true;
  return true;
}

void Platform::shutdown() {
  for (auto& e : evdev_) {
    if (e.fd >= 0) close(e.fd);
  }
  evdev_.clear();
  if (canvas_) SDL_DestroyTexture(canvas_);
  canvas_ = nullptr;
  if (renderer_) SDL_DestroyRenderer(renderer_);
  renderer_ = nullptr;
  if (window_) SDL_DestroyWindow(window_);
  window_ = nullptr;
  if (inited_) SDL_Quit();
  inited_ = false;
}

void Platform::begin() {
  SDL_SetRenderTarget(renderer_, canvas_);
  SDL_RenderSetViewport(renderer_, nullptr);
  SDL_RenderSetClipRect(renderer_, nullptr);
  SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
  SDL_RenderClear(renderer_);
}

void Platform::end() {
  // 回主 target：横屏口径 —— 左=上屏，右=下屏
  SDL_SetRenderTarget(renderer_, nullptr);
  SDL_RenderSetViewport(renderer_, nullptr);
  SDL_RenderSetClipRect(renderer_, nullptr);
  SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
  SDL_RenderClear(renderer_);

  if (screen_.windowW == screen_.canvasW && screen_.windowH == screen_.canvasH) {
    // 竖版窗口：画布与窗口同尺寸，整幅贴上（上屏=上半，下屏=下半）
    SDL_RenderCopy(renderer_, canvas_, nullptr, nullptr);
  } else if (screen_.windowW == screen_.panelW * 2 && screen_.windowH == screen_.panelH) {
    // 横版窗口：左=上屏，右=下屏
    SDL_Rect topSrc{0, 0, screen_.panelW, screen_.panelH};
    SDL_Rect topDst{0, 0, screen_.panelW, screen_.panelH};
    SDL_Rect botSrc{0, screen_.panelH, screen_.panelW, screen_.panelH};
    SDL_Rect botDst{screen_.panelW, 0, screen_.panelW, screen_.panelH};
    SDL_RenderCopy(renderer_, canvas_, &topSrc, &topDst);
    SDL_RenderCopy(renderer_, canvas_, &botSrc, &botDst);
  } else {
    // 其他尺寸（例如单个 1024×768 面板）：等比缩放整幅并居中，
    // 至少保证内容完整可见，而不是被裁成一半。
    SDL_RenderCopy(renderer_, canvas_, nullptr, nullptr);
  }

  if (wlActive_) {
    // 离屏渲染的结果分两半贴到两个 surface；读之前不能 Present（software 下会翻转缓冲）
    const int pitch = screen_.windowW * 4;
    if (SDL_RenderReadPixels(renderer_, nullptr, SDL_PIXELFORMAT_ARGB8888, wlPixels_.data(),
                             pitch) == 0) {
      const size_t half = (size_t)screen_.panelW * (size_t)screen_.panelH * 4u;
      wlTop_.present(wlPixels_.data(), screen_.panelW, screen_.panelH);
      if (wlBot_.ok()) {
        wlBot_.present(wlPixels_.data() + half, screen_.panelW, screen_.panelH);
      }
    } else {
      logWarn("RenderReadPixels failed: %s", SDL_GetError());
    }
    wlTop_.pump();
    if (wlBot_.ok()) wlBot_.pump();
    return;
  }

  if (!headless_) SDL_RenderPresent(renderer_);
}

void Platform::pushCanvas() {
  SDL_SetRenderTarget(renderer_, canvas_);
  SDL_RenderSetViewport(renderer_, nullptr);
  SDL_RenderSetClipRect(renderer_, nullptr);
}

void Platform::popTarget() {
  SDL_SetRenderTarget(renderer_, canvas_);
}

bool Platform::saveFrame(const std::string& path) {
  SDL_Surface* out = SDL_CreateRGBSurfaceWithFormat(0, screen_.windowW, screen_.windowH, 32,
                                                    SDL_PIXELFORMAT_ARGB8888);
  if (!out) return false;
  if (SDL_RenderReadPixels(renderer_, nullptr, SDL_PIXELFORMAT_ARGB8888, out->pixels, out->pitch) !=
      0) {
    SDL_FreeSurface(out);
    logError("RenderReadPixels failed: %s", SDL_GetError());
    return false;
  }
  bool ok = SDL_SaveBMP(out, path.c_str()) == 0;
  SDL_FreeSurface(out);
  logInfo("saveFrame %s -> %s", path.c_str(), ok ? "ok" : SDL_GetError());
  return ok;
}

// ---------------------------------------------------------------- 输入
void Platform::dumpInputs() {
  logInfo("--- /dev/input scan ---");
  for (int i = 0; i < 32; ++i) {
    std::string path = "/dev/input/event" + std::to_string(i);
    int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK);
    if (fd < 0) continue;
    char name[256] = {0};
    ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
    unsigned long keybits[(KEY_MAX + 1 + 63) / 64] = {0};
    ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits);
    unsigned long absbits[(ABS_MAX + 1 + 63) / 64] = {0};
    ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absbits)), absbits);
    auto hk = [&](int c) { return (keybits[c / 64] >> (c % 64)) & 1UL; };
    auto ha = [&](int c) { return (absbits[c / 64] >> (c % 64)) & 1UL; };
    int xc = ha(ABS_MT_POSITION_X) ? ABS_MT_POSITION_X : ABS_X;
    int yc = ha(ABS_MT_POSITION_Y) ? ABS_MT_POSITION_Y : ABS_Y;
    struct input_absinfo xi {}, yi {};
    int xr = ioctl(fd, EVIOCGABS(xc), &xi) == 0 ? 1 : 0;
    int yr = ioctl(fd, EVIOCGABS(yc), &yi) == 0 ? 1 : 0;
    logInfo("scan %s name=\"%s\" mt=%d absXY=%d touch=%d south=%d range=%d..%d / %d..%d",
            path.c_str(), name, ha(ABS_MT_POSITION_X) && ha(ABS_MT_POSITION_Y),
            ha(ABS_X) && ha(ABS_Y), hk(BTN_TOUCH), hk(BTN_SOUTH), xr ? xi.minimum : 0,
            xr ? xi.maximum : 0, yr ? yi.minimum : 0, yr ? yi.maximum : 0);
    close(fd);
  }
  logInfo("--- end scan ---");
}

void Platform::dumpTouchEvents(int seconds) {
  int fd = -1;
  char name[256] = {0};
  for (int i = 0; i < 32 && fd < 0; ++i) {
    std::string path = "/dev/input/event" + std::to_string(i);
    int f = open(path.c_str(), O_RDONLY | O_NONBLOCK);
    if (f < 0) continue;
    unsigned long absbits[(ABS_MAX + 1 + 63) / 64] = {0};
    ioctl(f, EVIOCGBIT(EV_ABS, sizeof(absbits)), absbits);
    auto ha = [&](int c) { return (absbits[c / 64] >> (c % 64)) & 1UL; };
    if (ha(ABS_MT_POSITION_X) || ha(ABS_X)) {
      fd = f;
      ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
      logInfo("touch-test: watching %s (%s) for %d s, 现在请点屏幕", path.c_str(), name, seconds);
    } else {
      close(f);
    }
  }
  if (fd < 0) {
    logWarn("touch-test: no touch device found");
    return;
  }
  struct input_event ev {};
  int printed = 0;
  Uint32 t0 = SDL_GetTicks();
  while (SDL_GetTicks() - t0 < static_cast<Uint32>(seconds) * 1000) {
    ssize_t n = read(fd, &ev, sizeof(ev));
    if (n != static_cast<ssize_t>(sizeof(ev))) {
      usleep(2000);
      continue;
    }
    if (ev.type == EV_SYN) continue;
    if (printed < 60) {
      ++printed;
      const char* kind = ev.type == EV_KEY ? "KEY" : (ev.type == EV_ABS ? "ABS" : "OTH");
      logInfo("touch-test: %s code=%d value=%d", kind, ev.code, ev.value);
    }
  }
  close(fd);
  logInfo("touch-test: done, %d raw events", printed);
}

namespace {
const char* kTpctrlPath = "/sys/class/anbernic_misc/tpctrl";
std::string g_tpctrlOriginal;  // 非空 = 我们改过，需要还原
bool g_tpctrlWrote = false;

std::string readSmallFile(const char* path) {
  int fd = open(path, O_RDONLY);
  if (fd < 0) return "";
  char buf[64] = {0};
  ssize_t n = read(fd, buf, sizeof(buf) - 1);
  close(fd);
  if (n <= 0) return "";
  std::string s(buf, static_cast<size_t>(n));
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t'))
    s.pop_back();
  size_t i = 0;
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
  return s.substr(i);
}

bool writeSmallFile(const char* path, const std::string& val) {
  int fd = open(path, O_WRONLY);
  if (fd < 0) return false;
  ssize_t n = write(fd, val.data(), val.size());
  close(fd);
  return n == static_cast<ssize_t>(val.size());
}
}  // namespace

bool touchRawEnable(std::string* err) {
  std::string cur = readSmallFile(kTpctrlPath);
  if (cur.empty()) {
    if (err) *err = std::string("tpctrl unreadable (") + std::strerror(errno) + ")";
    logWarn("touch: %s not readable", kTpctrlPath);
    return false;
  }
  if (!writeSmallFile(kTpctrlPath, "0")) {
    if (err) *err = std::string("tpctrl write failed (") + std::strerror(errno) + ")";
    logWarn("touch: write %s=0 failed", kTpctrlPath);
    return false;
  }
  // cur=="0" 说明上次应用异常退出没还原；系统菜单需要 tpctrl=1 才有触摸，
  // 所以这种情况也记成 1，退出时强制还原，避免系统菜单永久失去触摸。
  g_tpctrlOriginal = (cur == "0") ? "1" : cur;
  g_tpctrlWrote = true;
  logInfo("touch: tpctrl %s -> 0 (raw touch mode)", cur.c_str());
  // 给前端菜单一点时间松开 evdev grab，否则应用打开触摸会 EBUSY 且收不到事件
  usleep(400 * 1000);
  return true;
}

void touchRawRestore() {
  if (!g_tpctrlWrote) return;
  std::string cur = readSmallFile(kTpctrlPath);
  if (cur == "0") {
    if (writeSmallFile(kTpctrlPath, g_tpctrlOriginal))
      logInfo("touch: tpctrl restored to %s", g_tpctrlOriginal.c_str());
    else
      logWarn("touch: tpctrl restore to %s failed", g_tpctrlOriginal.c_str());
  }
  g_tpctrlWrote = false;
}

bool Platform::scanTouchLive(int seconds, std::string& report) {
  struct RawDev {
    int fd = -1;
    std::string path, name;
    int events = 0;
    struct { int type, code, value; } samples[4];
    int nsamples = 0;
  };
  std::vector<RawDev> devs;
  for (int i = 0; i < 32; ++i) {
    RawDev d;
    d.path = "/dev/input/event" + std::to_string(i);
    d.fd = open(d.path.c_str(), O_RDONLY | O_NONBLOCK);
    if (d.fd < 0) continue;
    char name[128] = {0};
    if (ioctl(d.fd, EVIOCGNAME(sizeof(name) - 1), name) > 0) d.name = name;
    devs.push_back(d);
  }
  if (devs.empty()) { report = "no /dev/input devices"; return false; }
  struct input_event ev {};
  const Uint32 t0 = SDL_GetTicks();
  while (SDL_GetTicks() - t0 < static_cast<Uint32>(seconds) * 1000u) {
    bool any = false;
    for (auto& d : devs) {
      while (read(d.fd, &ev, sizeof(ev)) == static_cast<ssize_t>(sizeof(ev))) {
        if (ev.type == EV_SYN) continue;
        any = true;
        ++d.events;
        if (d.nsamples < 4) {
          d.samples[d.nsamples].type = ev.type;
          d.samples[d.nsamples].code = ev.code;
          d.samples[d.nsamples].value = ev.value;
          ++d.nsamples;
        }
      }
    }
    if (!any) usleep(3000);
  }
  std::string silent;
  int active = 0;
  report.clear();
  for (auto& d : devs) {
    close(d.fd);
    logInfo("scanlive %s (%s) events=%d", d.path.c_str(), d.name.c_str(), d.events);
    if (d.events == 0) {
      silent += (silent.empty() ? "" : ",") + d.path.substr(11);
      continue;
    }
    ++active;
    report += d.path.substr(11) + " " + d.name + ": " + std::to_string(d.events) + " ev\n";
    for (int k = 0; k < d.nsamples; ++k) {
      const char* kind = d.samples[k].type == EV_KEY ? "KEY"
                       : (d.samples[k].type == EV_ABS ? "ABS"
                       : (d.samples[k].type == EV_MSC ? "MSC" : "OTH"));
      report += std::string("  ") + kind + " " + std::to_string(d.samples[k].code) + "=" +
                std::to_string(d.samples[k].value) + "\n";
    }
  }
  if (!silent.empty()) report += "silent: " + silent + "\n";
  return active > 0;
}

void Platform::initEvdev() {
  for (int i = 0; i < 32; ++i) {
    std::string path = "/dev/input/event" + std::to_string(i);
    int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK);
    if (fd < 0) continue;

    char name[256] = {0};
    if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) < 0) {
      close(fd);
      continue;
    }
    unsigned long keybits[(KEY_MAX + 1 + 63) / 64] = {0};
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits) < 0) {
      close(fd);
      continue;
    }
    auto hasKey = [&](int code) {
      return (keybits[code / 64] >> (code % 64)) & 1UL;
    };
    // 触摸屏：有 ABS_MT_POSITION_X/Y 或多点/单点触摸轴
    unsigned long absbits[(ABS_MAX + 1 + 63) / 64] = {0};
    bool hasAbs = ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absbits)), absbits) >= 0;
    auto hasAbsAxis = [&](int code) {
      return hasAbs && ((absbits[code / 64] >> (code % 64)) & 1UL);
    };
    // EV_SW：合盖传感器（SW_LID）。有的固件把它挂在按键设备上一起上报。
    unsigned long swbits[(SW_MAX + 1 + 63) / 64] = {0};
    bool hasSw = ioctl(fd, EVIOCGBIT(EV_SW, sizeof(swbits)), swbits) >= 0;
    auto hasSwitch = [&](int code) {
      return hasSw && ((swbits[code / 64] >> (code % 64)) & 1UL);
    };
    std::string lname = lowerAscii(name);
    bool isTouch = hasAbsAxis(ABS_MT_POSITION_X) && hasAbsAxis(ABS_MT_POSITION_Y);
    if (!isTouch && (hasAbsAxis(ABS_X) && hasAbsAxis(ABS_Y) && hasKey(BTN_TOUCH))) isTouch = true;
    // 老电阻屏/部分 HID 触摸：只有 ABS_X/ABS_Y + ABS_PRESSURE，没有 BTN_TOUCH
    if (!isTouch && hasAbsAxis(ABS_X) && hasAbsAxis(ABS_Y) &&
        (hasAbsAxis(ABS_PRESSURE) || lname.find("touch") != std::string::npos ||
         lname.find("tp") != std::string::npos)) {
      isTouch = true;
    }

    bool hasLidSw = hasSwitch(SW_LID);
    bool hasAnySw = false;
    if (hasSw) {
      for (int c = 0; c <= SW_MAX; ++c) {
        if (hasSwitch(c)) {
          hasAnySw = true;
          logInfo("evdev: %s (%s) has EV_SW code=%d", path.c_str(), name, c);
        }
      }
    }
    // 只收带手柄按键的设备或触摸屏，跳过纯键盘
    bool isPad = hasKey(BTN_SOUTH) || hasKey(BTN_DPAD_UP) || hasKey(BTN_TL) || hasKey(BTN_MODE);
    // RGDS 的方向键挂在 dierct-keys-polled 上，只有 KEY_UP/DOWN/LEFT/RIGHT，
    // 没有 BTN_*，不认它整个设备会被 skip，方向键就永远收不到。
    if (!isPad && (hasKey(KEY_UP) || hasKey(KEY_DOWN) || hasKey(KEY_LEFT) || hasKey(KEY_RIGHT))) {
      isPad = true;
    }
    if (hasLidSw || hasAnySw) isPad = true;  // 合盖传感器常和按键共用一个节点
    if (lname.find("keyboard") != std::string::npos && !isPad) isPad = false;
    if (!isPad && !isTouch) {
      // 不采用也记一笔：真机查"触屏到底有没有"全靠这行
      logInfo("evdev skip: %s (%s)", path.c_str(), name);
      close(fd);
      continue;
    }
    FdSource src;
    src.fd = fd;
    src.name = name;
    src.isTouch = isTouch;
    src.isSwitch = hasLidSw;
    if (hasLidSw) {
      lidSupported_ = true;
      logInfo("lid: switch device %s (%s) has SW_LID", path.c_str(), name);
      // 读一次当前状态
      struct input_event st {};
      while (read(fd, &st, sizeof(st)) == static_cast<ssize_t>(sizeof(st))) {
        if (st.type == EV_SW && st.code == SW_LID) lidClosed_ = (st.value != 0);
      }
    }
    if (isTouch) {
      struct input_absinfo xi {}, yi {};
      int xc = hasAbsAxis(ABS_MT_POSITION_X) ? ABS_MT_POSITION_X : ABS_X;
      int yc = hasAbsAxis(ABS_MT_POSITION_Y) ? ABS_MT_POSITION_Y : ABS_Y;
      if (ioctl(fd, EVIOCGABS(xc), &xi) == 0) { src.minX = xi.minimum; src.maxX = xi.maximum; }
      if (ioctl(fd, EVIOCGABS(yc), &yi) == 0) { src.minY = yi.minimum; src.maxY = yi.maximum; }
      logInfo("evdev touch: %s (%s) x=%d..%d y=%d..%d", path.c_str(), name, src.minX, src.maxX,
              src.minY, src.maxY);
      // 独占触摸：避免合成器把同一份触摸再当鼠标指针处理（重复消费）。
      // tpctrl 刚切到 0 时前端菜单可能还没松开 grab，这里重试 2 秒。
      bool grabbed = false;
      for (int attempt = 0; attempt < 20; ++attempt) {
        if (ioctl(fd, EVIOCGRAB, 1) == 0) {
          grabbed = true;
          break;
        }
        if (attempt == 0)
          logWarn("evdev touch: grab busy %s (%s), retrying", path.c_str(), std::strerror(errno));
        usleep(100 * 1000);
      }
      if (grabbed)
        logInfo("evdev touch: grabbed %s", path.c_str());
      else
        logWarn("evdev touch: grab failed %s (%s)", path.c_str(), std::strerror(errno));
    }
    evdev_.push_back(src);
    if (!isTouch && !hasLidSw) logInfo("evdev: %s (%s)", path.c_str(), name);
  }
  if (evdev_.empty()) logWarn("no gamepad evdev device found (keyboard fallback active)");
  if (!lidSupported_) {
    // 厂商私有节点目录：把名字打出来，下一次日志就能看出合盖传感器叫什么
    const char* dirs[] = {"/sys/class/anbernic_misc", "/sys/class/switch", "/sys/class/leds"};
    for (const char* d : dirs) {
      std::string names;
      DIR* dp = opendir(d);
      if (!dp) continue;
      while (struct dirent* e = readdir(dp)) {
        if (e->d_name[0] == '.') continue;
        if (!names.empty()) names += " ";
        names += e->d_name;
      }
      closedir(dp);
      if (!names.empty()) logInfo("lid: %s = [%s]", d, names.c_str());
    }
    logInfo("lid: no switch/sysfs found (lid standby disabled)");
  }
}

namespace {
int mapEvdevKey(int code) {
  // RGDS 系列固件按键值（与标准 Linux BTN_* 宏不一致，这里以实测固件码为准）
  switch (code) {
    case KEY_UP: return static_cast<int>(Btn::Up);
    case KEY_DOWN: return static_cast<int>(Btn::Down);
    case KEY_LEFT: return static_cast<int>(Btn::Left);
    case KEY_RIGHT: return static_cast<int>(Btn::Right);
    case BTN_DPAD_UP: return static_cast<int>(Btn::Up);
    case BTN_DPAD_DOWN: return static_cast<int>(Btn::Down);
    case BTN_DPAD_LEFT: return static_cast<int>(Btn::Left);
    case BTN_DPAD_RIGHT: return static_cast<int>(Btn::Right);
    case 304: return static_cast<int>(Btn::A);      // BTN_SOUTH
    case 305: return static_cast<int>(Btn::B);      // BTN_EAST
    case 306: return static_cast<int>(Btn::Y);      // BTN_NORTH（RGDS 把 Y 放这里）
    case 307: return static_cast<int>(Btn::X);      // BTN_WEST（RGDS 把 X 放这里）
    case 308: return static_cast<int>(Btn::L1);
    case 309: return static_cast<int>(Btn::R1);
    case 310: return static_cast<int>(Btn::Select);
    case 311: return static_cast<int>(Btn::Start);
    case 312: return static_cast<int>(Btn::Quit);   // 老固件的返回键
    case 314: return static_cast<int>(Btn::L2);
    case 315: return static_cast<int>(Btn::R2);
    case KEY_BACK: return static_cast<int>(Btn::Menu);
    case KEY_POWER: return static_cast<int>(Btn::Power);
    case KEY_VOLUMEUP: return static_cast<int>(Btn::VolUp);
    case KEY_VOLUMEDOWN: return static_cast<int>(Btn::VolDown);
    default: return -1;
  }
}
}  // namespace

void Platform::pollEvdev(InputState& in) {
  struct input_event ev {};
  for (auto& src : evdev_) {
    for (;;) {
      ssize_t n = read(src.fd, &ev, sizeof(ev));
      if (n != static_cast<ssize_t>(sizeof(ev))) break;
      if (ev.type == EV_KEY) {
        if (ev.value == 2) continue;  // 只处理 0/1，value==2 是自动重复
        if (src.isTouch) {
          if (ev.code == BTN_TOUCH || ev.code == BTN_TOOL_FINGER) {
            bool now = (ev.value == 1);
            if (now && !src.touching) {
              src.touching = true;
              in.touchPressed = true;
              if (!src.logged) {
                src.logged = true;
                logInfo("touch: first contact via BTN_TOUCH (%s)", ev.code == BTN_TOUCH ? "BTN_TOUCH" : "BTN_TOOL_FINGER");
              }
            } else if (!now && src.touching) {
              src.touching = false;
              in.touchReleased = true;
            }
            in.touchAvailable = true;
          }
          continue;
        }
        {
          static std::set<std::pair<int,int>> loggedEv;
          if (loggedEv.insert({ev.code, ev.value}).second) {
            logInfo("evkey: code=%d value=%d src=%s", ev.code, ev.value, src.name.c_str());
          }
        }
        int b = mapEvdevKey(ev.code);
        if (b < 0) {
          // 没映射的按键只记一次：合盖传感器若走按键上报，这里就能看到它的 code
          static std::set<int> logged;
          if (logged.insert(ev.code).second) {
            logInfo("evdev: unmapped key code=%d value=%d on %s", ev.code, ev.value,
                    src.name.c_str());
          }
          continue;
        }
        // ev.value==2 是内核自动重复，它既不是按下也不是抬起：
        // 早期把它当"松开"处理，按住方向键会被每 33ms 打断一次，
        // 表现就是"长按只滚一下"。这里直接忽略，保持 down 状态不动。
        if (ev.value == 2) {
          lastDownMs_[b] = SDL_GetTicks();
          static std::set<int> loggedRepeat;
          if (loggedRepeat.insert(ev.code).second) {
            logInfo("evdev: autorepeat key code=%d (kept as held)", ev.code);
          }
          continue;
        }
        rawDown_[b] = (ev.value == 1);
        if (ev.value == 1) {
          lastDownMs_[b] = SDL_GetTicks();
          in.down[b] = true;
          if (!in.pressed[b]) in.pressed[b] = true;
          downSince_[b] = nowSeconds();
          repeatDone_[b] = false;
        } else {
          in.down[b] = false;
          in.released[b] = true;
        }
      } else if (ev.type == EV_SW) {
        if (ev.code == SW_LID) {
          bool now = (ev.value != 0);
          if (now != lidClosed_) {
            lidClosed_ = now;
            logInfo("lid: %s", now ? "closed" : "opened");
          }
        }
      } else if (ev.type == EV_ABS) {
        if (src.isTouch) {
          if (ev.code == ABS_MT_POSITION_X || ev.code == ABS_X) {
            src.rawX = ev.value;
            src.seen = true;
          } else if (ev.code == ABS_MT_POSITION_Y || ev.code == ABS_Y) {
            src.rawY = ev.value;
            src.seen = true;
          } else if (ev.code == ABS_MT_TRACKING_ID) {
            // 不少电容屏（含 goodix/gt9xx）不靠 BTN_TOUCH 表示接触，
            // 而是用 tracking id：>=0 表示按下，-1 表示抬起
            bool now = (ev.value >= 0);
            if (now && !src.touching) {
              src.touching = true;
              in.touchPressed = true;
              in.touchAvailable = true;
              if (!src.logged) {
                src.logged = true;
                logInfo("touch: first contact via ABS_MT_TRACKING_ID");
              }
            } else if (!now && src.touching) {
              src.touching = false;
              in.touchReleased = true;
            }
          } else if (ev.code == ABS_PRESSURE) {
            // 只用压力表示接触的老触摸屏：>0 按下，0 抬起
            bool now = (ev.value > 0);
            if (now && !src.touching) {
              src.touching = true;
              in.touchPressed = true;
              in.touchAvailable = true;
              if (!src.logged) {
                src.logged = true;
                logInfo("touch: first contact via ABS_PRESSURE");
              }
            } else if (!now && src.touching) {
              src.touching = false;
              in.touchReleased = true;
            }
          }
          continue;
        }
        if (ev.code == ABS_HAT0X || ev.code == ABS_HAT0Y) {
          const bool isY = (ev.code == ABS_HAT0Y);
          const int neg = static_cast<int>(isY ? Btn::Up : Btn::Left);
          const int pos = static_cast<int>(isY ? Btn::Down : Btn::Right);
          const int b = (ev.value < 0) ? neg : ((ev.value > 0) ? pos : -1);
          // 回中（value==0）必须松开，否则按一次方向就永久按住，
          // 表现为"一直在滚"或者"根本不响应"。
          if (b >= 0) {
            // rawDown_ 必须同步：pollKeyboard 每帧会拿它判断"这个键是否还按着"，
            // 只写 in.down 的话下一帧就被键盘同步逻辑清掉了。
            rawDown_[b] = true;
            in.down[b] = true;
            in.pressed[b] = true;
            lastDownMs_[b] = SDL_GetTicks();
            downSince_[b] = nowSeconds();
            repeatDone_[b] = false;
          } else {
            for (int i : {neg, pos}) {
              rawDown_[i] = false;
              if (in.down[i]) {
                in.down[i] = false;
                in.released[i] = true;
              }
            }
          }
        }
      }
    }
  }
  // 没有触摸设备时不要把上一帧的按下状态一直挂着
  in.touchAvailable = false;
  in.touchDown = false;
  // 触摸坐标换算：原始轴值 → 单屏像素 → 画布（下屏，y 偏移一个面板高度）
  for (auto& src : evdev_) {
    if (!src.isTouch || !src.seen) continue;
    in.touchAvailable = true;
    int pw = screen_.panelW > 0 ? screen_.panelW : 1024;
    int ph = screen_.panelH > 0 ? screen_.panelH : 768;
    int spanX = (src.maxX > src.minX) ? (src.maxX - src.minX) : 1;
    int spanY = (src.maxY > src.minY) ? (src.maxY - src.minY) : 1;
    int px = (src.rawX - src.minX) * pw / spanX;
    int py = (src.rawY - src.minY) * ph / spanY;
    if (px < 0) px = 0;
    if (px > pw - 1) px = pw - 1;
    if (py < 0) py = 0;
    if (py > ph - 1) py = ph - 1;
    // 触摸屏物理上就是下面那块屏；画布是上下拼接，所以 y 加一个面板高度
    {
      const int nx = px, ny = py + ph;
      if (in.touchDown && (nx != in.touchX || ny != in.touchY)) in.touchMoved = true;
      in.touchX = nx;
      in.touchY = ny;
    }
    in.touchDown = src.touching;
    break;
  }

  // 触摸诊断：每次按下打一条坐标日志（掌机没终端，日志是唯一现场）
  if (in.touchPressed) logInfo("touch pressed at (%d,%d)", in.touchX, in.touchY);

  // 长按 → 重复
  double t = nowSeconds();
  static const int kRepeatable[] = {static_cast<int>(Btn::Up), static_cast<int>(Btn::Down),
                                    static_cast<int>(Btn::Left), static_cast<int>(Btn::Right)};
  for (int b : kRepeatable) {
    if (in.down[b] && !repeatDone_[b] && downSince_[b] > 0 && t - downSince_[b] >= 0.42) {
      repeatDone_[b] = true;
      in.repeat[b] = true;
    }
  }
}

void Platform::pollKeyboard(InputState& in) {
  auto press = [&](Btn b) {
    int i = static_cast<int>(b);
    in.down[i] = true;
    in.pressed[i] = true;
    downSince_[i] = nowSeconds();
  };
  auto release = [&](Btn b) {
    int i = static_cast<int>(b);
    in.down[i] = false;
    in.released[i] = true;
  };
  const Uint8* ks = SDL_GetKeyboardState(nullptr);
  struct KMap {
    SDL_Scancode sc;
    Btn b;
  };
  static const KMap kMap[] = {
      {SDL_SCANCODE_UP, Btn::Up},       {SDL_SCANCODE_DOWN, Btn::Down},
      {SDL_SCANCODE_LEFT, Btn::Left},   {SDL_SCANCODE_RIGHT, Btn::Right},
      {SDL_SCANCODE_W, Btn::Up},        {SDL_SCANCODE_S, Btn::Down},
      {SDL_SCANCODE_A, Btn::Left},      {SDL_SCANCODE_D, Btn::Right},
      {SDL_SCANCODE_RETURN, Btn::A},    {SDL_SCANCODE_SPACE, Btn::A},
      {SDL_SCANCODE_J, Btn::A},         {SDL_SCANCODE_ESCAPE, Btn::B},
      {SDL_SCANCODE_K, Btn::B},         {SDL_SCANCODE_U, Btn::X},
      {SDL_SCANCODE_I, Btn::Y},         {SDL_SCANCODE_Q, Btn::L1},
      {SDL_SCANCODE_E, Btn::R1},        {SDL_SCANCODE_TAB, Btn::Start},
      {SDL_SCANCODE_F1, Btn::Menu},     {SDL_SCANCODE_RSHIFT, Btn::Select},
  };
  for (const auto& m : kMap) {
    if (SDL_GetKeyboardState(nullptr)[m.sc]) {
      int i = static_cast<int>(m.b);
      if (!in.down[i]) press(m.b);
    } else {
      int i = static_cast<int>(m.b);
      if (in.down[i] && !rawDown_[i]) release(m.b);
    }
  }
  (void)ks;
}

// 没有 SW_LID 设备时，退而求其次读常见的 sysfs 节点（不同固件位置不一样）
void Platform::pollLidSysfs() {
  if (lidSupported_ && lidSysPath_.empty()) return;  // 已有 SW_LID 设备，不必读 sysfs
  uint32_t now = SDL_GetTicks();
  if (now - lidPollAt_ < 500) return;
  lidPollAt_ = now;
  if (lidSysPath_.empty()) {
    const char* env = getenv("FM_LID_PATH");
    // RG SD Plus 的霍尔开关在 anbernic_misc/hallkey：3=开盖，2=合盖
    const char* cands[] = {"/sys/class/anbernic_misc/hallkey",
                           "/sys/class/switch/lid/state", "/sys/class/switch/hall/state",
                           "/sys/class/anbernic_misc/lid", "/sys/class/anbernic_misc/cover",
                           "/sys/class/input/lid_state"};
    if (env && *env) {
      if (access(env, R_OK) == 0) lidSysPath_ = env;
    } else {
      for (const char* c : cands) {
        if (access(c, R_OK) == 0) {
          lidSysPath_ = c;
          break;
        }
      }
    }
    if (!lidSysPath_.empty()) {
      lidSupported_ = true;
      logInfo("lid: sysfs %s", lidSysPath_.c_str());
    }
  }
  if (lidSysPath_.empty()) return;
  FILE* f = fopen(lidSysPath_.c_str(), "rb");
  if (!f) return;
  char buf[32] = {0};
  size_t n = fread(buf, 1, sizeof(buf) - 1, f);
  fclose(f);
  if (n == 0) return;
  std::string v = lowerAscii(buf);
  bool closed;
  if (lidSysPath_.find("hallkey") != std::string::npos) {
    // 霍尔开关：3=开盖，2=合盖（0/1 是驱动内部状态，不能当开关量用）
    closed = (atoi(buf) == 2);
  } else {
    closed = (v.find("closed") != std::string::npos) || (v.find("close") != std::string::npos) ||
             (v.find("off") != std::string::npos) || (v.find("1") == 0);
  }
  // 霍尔的电平在合盖那一刻会抖（实测 2/3 交替几次），连续 3 次（约 1.5s）
  // 读数一致才认定为状态变化，否则会反复熄屏/恢复，屏幕闪
  if (closed != lidClosed_) {
    if (++lidDebounce_ < 3) return;
    lidDebounce_ = 0;
    lidClosed_ = closed;
    logInfo("lid: %s (sysfs)", closed ? "closed" : "opened");
  } else {
    lidDebounce_ = 0;
  }
}

bool Platform::pumpEvents(InputState& in) {
  pollLidSysfs();
  bool alive = true;
  SDL_Event e;
  while (SDL_PollEvent(&e)) {
    if (e.type == SDL_QUIT) {
      in.pressed[static_cast<int>(Btn::Quit)] = true;
      alive = false;
    }
  }
  pollKeyboard(in);
  pollEvdev(in);
  // 长按去抖：polled 按键和 autorepeat 会让 down 在帧与帧之间瞬间变假，
  // 表现就是"按住方向键只滚一下"。最近 80ms 内收到过按下/重复就仍算按住。
  {
    Uint32 nowMs = SDL_GetTicks();
    for (int i = 0; i < kBtnCount; ++i) {
      if (!in.down[i] && lastDownMs_[i] != 0 && nowMs - lastDownMs_[i] < 80) {
        in.down[i] = true;
      }
    }
  }
  return alive;
}

}  // namespace fq
