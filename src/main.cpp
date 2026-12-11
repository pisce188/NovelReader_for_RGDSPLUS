// main.cpp —— novel_reader 入口：双屏离屏画布 + 内置 go-novel-dl 后端
#include <SDL.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <csignal>
#include <string>
#include <vector>

#include "backend.h"
#include "brightness.h"
#include "core.h"
#include "http.h"
#include "platform.h"
#include "scenes.h"
#include "storage.h"
#include "sysinfo.h"
#include "ui.h"

namespace {

struct Options {
  std::string shot;
  std::string scene;
  std::string query;
  std::string site, book;
  std::string press;
  int chapter = -1;
  int waitMs = 0;
  int scriptDelayMs = 5000;
  int stepGapMs = 150;
  bool listDrivers = false;
  bool inputScan = false;
  int touchTest = 0;
  std::vector<std::pair<int, int>> taps;
};

void usage() {
  std::printf(
      "novel_reader —— 多源小说阅览器（go-novel-dl / RG SD Plus 双屏）\n"
      "用法: novel_reader [选项]\n"
      "  --scene home|search|settings  启动场景（默认 home）\n"
      "  --query <关键词>              进入搜索并预填关键词\n"
      "  --site <站点> --book <id>     直接打开书籍详情（可与 --chapter 搭配）\n"
      "  --press A,Down,Start          启动后依次模拟按键\n"
      "  --tap <x,y>                   模拟下屏触摸（可多次；y 为画布坐标）\n"
      "  --chapter <n>                 阅读场景从第 n 章开始（保留）\n"
      "  --script-delay <ms>           注入前等待（默认 5000）\n"
      "  --step-gap <ms>              注入步骤间隔（默认 150）\n"
      "  --shot <out.bmp>              无头渲染一帧并退出\n"
      "  --wait <ms>                   截图前最短等待\n"
      "  --list-drivers                打印 SDL 视频驱动\n"
      "  --input-scan                  打印输入设备能力\n"
      "  --touch-test <sec>            监听触摸事件\n");
}

Options parseArgs(int argc, char** argv) {
  Options o;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&]() -> std::string { return (i + 1 < argc) ? argv[++i] : std::string(); };
    if (a == "--shot") o.shot = next();
    else if (a == "--scene") o.scene = next();
    else if (a == "--query") o.query = next();
    else if (a == "--site") o.site = next();
    else if (a == "--book") o.book = next();
    else if (a == "--press") o.press = next();
    else if (a == "--chapter") o.chapter = std::atoi(next().c_str());
    else if (a == "--wait") o.waitMs = std::atoi(next().c_str());
    else if (a == "--script-delay") o.scriptDelayMs = std::atoi(next().c_str());
    else if (a == "--step-gap") o.stepGapMs = std::atoi(next().c_str());
    else if (a == "--tap") {
      std::string spec = next();
      int x = 0, y = 0;
      if (std::sscanf(spec.c_str(), "%d,%d", &x, &y) == 2) o.taps.push_back({x, y});
    } else if (a == "--list-drivers") {
      o.listDrivers = true;
    } else if (a == "--input-scan") {
      o.inputScan = true;
    } else if (a == "--touch-test") {
      o.touchTest = std::atoi(next().c_str());
    } else if (a == "-h" || a == "--help") {
      usage();
      std::exit(0);
    } else {
      std::fprintf(stderr, "未知参数: %s\n", a.c_str());
      usage();
      std::exit(2);
    }
  }
  return o;
}

fq::Btn btnFromName(const std::string& raw) {
  std::string s = fq::lowerAscii(raw);
  if (s == "up" || s == "上") return fq::Btn::Up;
  if (s == "down" || s == "下") return fq::Btn::Down;
  if (s == "left" || s == "左") return fq::Btn::Left;
  if (s == "right" || s == "右") return fq::Btn::Right;
  if (s == "a") return fq::Btn::A;
  if (s == "b") return fq::Btn::B;
  if (s == "x") return fq::Btn::X;
  if (s == "y") return fq::Btn::Y;
  if (s == "l1") return fq::Btn::L1;
  if (s == "l2") return fq::Btn::L2;
  if (s == "r1") return fq::Btn::R1;
  if (s == "r2") return fq::Btn::R2;
  if (s == "start") return fq::Btn::Start;
  if (s == "select") return fq::Btn::Select;
  return fq::Btn::Quit;
}

std::vector<fq::Btn> parsePress(const std::string& s) {
  std::vector<fq::Btn> out;
  std::string cur;
  for (char c : s) {
    if (c == ',' || c == ' ') {
      if (!cur.empty()) {
        out.push_back(btnFromName(cur));
        cur.clear();
      }
    } else {
      cur += c;
    }
  }
  if (!cur.empty()) out.push_back(btnFromName(cur));
  return out;
}

}  // namespace

static volatile sig_atomic_t g_shotReq = 0;
static void onShotSignal(int) { g_shotReq = 1; }

int main(int argc, char** argv) {
#ifdef SIGPIPE
  std::signal(SIGPIPE, SIG_IGN);
#endif
  Options opt = parseArgs(argc, argv);

  if (opt.listDrivers) {
    for (int i = 0; i < SDL_GetNumVideoDrivers(); ++i) {
      std::printf("  [%d] %s\n", i, SDL_GetVideoDriver(i));
    }
    return 0;
  }
  if (opt.inputScan) {
    fq::Platform::dumpInputs();
    return 0;
  }
  if (opt.touchTest > 0) {
    fq::Platform::dumpTouchEvents(opt.touchTest);
    return 0;
  }

  fq::Paths paths = fq::Paths::detect();
  paths.ensure();
  fq::logInit(paths.cache);
  fq::httpSetCaFile(paths.assets + "/ca.pem");

  // RGSD Plus 的触摸屏默认被系统菜单占用，应用要写 tpctrl=0
  {
    std::string terr;
    if (!fq::touchRawEnable(&terr)) fq::logWarn("touch: raw mode unavailable (%s)", terr.c_str());
  }
  std::signal(SIGTERM, [](int) {
    fq::touchRawRestore();
    fq::setIndicatorLeds(true);
    std::_Exit(0);
  });
  std::signal(SIGINT, [](int) {
    fq::touchRawRestore();
    fq::setIndicatorLeds(true);
    std::_Exit(0);
  });

  fq::ScreenInfo si = fq::detectScreen();
  std::signal(SIGUSR1, onShotSignal);
  fq::logInfo("novel_reader start model=%s profile=%s canvas=%dx%d window=%dx%d", si.model.c_str(),
              si.profileName.c_str(), si.canvasW, si.canvasH, si.windowW, si.windowH);

  fq::Platform plat;
  if (!plat.init("novel-reader", si)) {
    fq::logError("platform init failed");
    std::fprintf(stderr, "platform init failed\n");
    return 1;
  }

  fq::Canvas canvas(plat.renderer(), paths);
  if (!canvas.loadFont(paths.assets + "/fonts/wqy-microhei.ttc", 30)) {
    fq::logError("font load failed: %s/fonts/wqy-microhei.ttc", paths.assets.c_str());
  }

  fq::TaskRunner tasks;
  fq::SettingsStore settings;
  fq::Library library;
  fq::Backend backend;
  settings.load(paths);

  fq::AppUI ui(plat, canvas, paths, tasks, settings, library, backend);
  if (!opt.query.empty()) ui.setDebugQuery(opt.query);
  if (!opt.book.empty()) ui.setDebugBook(opt.site, opt.book, opt.chapter);
  ui.start();

  struct Step {
    int kind;  // 0=key 1=touch down 2=touch up
    fq::Btn btn;
    int x, y;
  };
  std::vector<Step> scripted;
  // 触摸先于按键：调试时常用“点列表项打开 → 再按键”的组合
  for (const auto& t : opt.taps) {
    scripted.push_back({1, fq::Btn::A, t.first, t.second});
    scripted.push_back({2, fq::Btn::A, t.first, t.second});
  }
  for (fq::Btn b : parsePress(opt.press)) scripted.push_back({0, b, 0, 0});
  size_t scriptPos = 0;
  uint64_t lastScriptAt = 0;

  fq::InputState in;
  bool running = true;
  uint64_t startAt = SDL_GetTicks64();
  uint64_t lastDraw = 0;
  int frames = 0;
  bool lidWasClosed = false;
  bool lidBlanked = false;

  while (running) {
    in.beginFrame();
    if (!plat.pumpEvents(in)) break;

    const bool lidNow = plat.lidClosed();
    if (lidNow != lidWasClosed) {
      lidWasClosed = lidNow;
      if (lidNow) {
        std::string berr;
        lidBlanked = fq::screenOff(&berr);
        if (!lidBlanked) fq::logWarn("lid: screen off failed: %s", berr.c_str());
        plat.begin();
        plat.end();
        fq::logInfo("lid: closed -> standby");
        std::string serr;
        long slept = 0;
        if (!fq::suspendForLid(&serr, &slept)) fq::logWarn("lid: suspend failed: %s", serr.c_str());
        lastDraw = 0;
      } else {
        if (lidBlanked) fq::restoreScreen();
        lidBlanked = false;
        lastDraw = 0;
        fq::logInfo("lid: opened -> resume");
      }
    }
    if (lidNow) {
      SDL_Delay(120);
      continue;
    }

    // 退出：Quit 键直接退；Select+Start 组合；首页连按两次 B 由 AppUI 判定
    if (in.pressed[static_cast<int>(fq::Btn::Quit)]) break;
    if (in.down[static_cast<int>(fq::Btn::Select)] && in.pressed[static_cast<int>(fq::Btn::Start)]) break;

    // 调试脚本注入（按键 / 触摸）
    if (scriptPos < scripted.size() && SDL_GetTicks64() - startAt > static_cast<uint64_t>(opt.scriptDelayMs) &&
        (lastScriptAt == 0 || SDL_GetTicks64() - lastScriptAt > static_cast<uint64_t>(opt.stepGapMs))) {
      lastScriptAt = SDL_GetTicks64();
      const Step& st = scripted[scriptPos++];
      if (st.kind == 0) {
        int bi = static_cast<int>(st.btn);
        in.pressed[bi] = true;
        in.released[bi] = true;
        fq::logInfo("scripted press: %d", bi);
      } else {
        in.touchAvailable = true;
        in.touchX = st.x;
        in.touchY = st.y;
        if (st.kind == 1) {
          in.touchDown = true;
          in.touchPressed = true;
          fq::logInfo("scripted tap down: (%d,%d)", st.x, st.y);
        } else {
          in.touchDown = false;
          in.touchReleased = true;
          fq::logInfo("scripted tap up: (%d,%d)", st.x, st.y);
        }
      }
    }

    tasks.poll();
    ui.update(in);
    tasks.poll();
    if (ui.quitRequested()) break;

    uint64_t now = SDL_GetTicks64();
    bool need = in.anyAction() || ui.animating() || tasks.pendingMain() > 0;
    if (!need && lastDraw && now - lastDraw < 1500) {
      SDL_Delay(6);
      continue;
    }
    lastDraw = now;

    plat.begin();
    ui.render();
    plat.end();
    if (g_shotReq) {
      g_shotReq = 0;
      plat.saveFrame("/tmp/novel_live.bmp");
      fq::logInfo("live frame saved to /tmp/novel_live.bmp");
    }
    ++frames;

    if (!opt.shot.empty() && frames >= 3 &&
        now - startAt >= static_cast<uint64_t>(opt.waitMs) && tasks.pendingMain() == 0) {
      plat.saveFrame(opt.shot);
      fq::logInfo("shot saved: %s", opt.shot.c_str());
      break;
    }
    SDL_Delay(1);
  }

  ui.shutdown();
  tasks.join(1500);
  settings.save();
  library.save();
  fq::logInfo("exit");
  plat.shutdown();
  fq::touchRawRestore();
  fq::setIndicatorLeds(true);
  return 0;
}
