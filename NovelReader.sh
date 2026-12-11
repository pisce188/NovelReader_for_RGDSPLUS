#!/bin/sh
# 小说阅览器（NovelReader）启动脚本 —— RG SD Plus 双屏
#
# 部署布局（和 FreeManga / ROCreader 一致）：
#   /Roms/APPS/NovelReader.sh      <- 本脚本（前端菜单入口）
#   /Roms/APPS/NovelReader/        <- 应用目录
#       novel_reader                 C++ 前端（静态链接）
#       novel-dl                     go-novel-dl 后端（静态链接）
#       assets/ data/ cache/
#
# 也兼容「脚本就在应用目录里」的开发布局。
set -u

script_dir() {
  case "$0" in
    */*) dir=${0%/*} ;;
    *) dir=. ;;
  esac
  cd "$dir" 2>/dev/null && pwd -P || pwd
}

SELF_DIR=$(script_dir)
APP_DIR="$SELF_DIR/NovelReader"
if [ ! -d "$APP_DIR" ]; then
  APP_DIR="$SELF_DIR"
fi
BIN="$APP_DIR/novel_reader"
if [ ! -f "$BIN" ]; then
  for c in "$APP_DIR/build/novel_reader-static" "$APP_DIR/build/novel_reader" "$APP_DIR/bin/novel_reader"; do
    [ -f "$c" ] && { BIN="$c"; break; }
  done
fi
LOG_FILE="${NOVELDL_LAUNCHER_LOG:-$APP_DIR/cache/launcher.log}"
TRACE_LOG="${NOVELDL_TRACE_LOG:-$APP_DIR/cache/wayland.log}"
mkdir -p "$APP_DIR/cache" "$APP_DIR/data" 2>/dev/null || true
if [ "${NOVELDL_TRACE_WAYLAND:-0}" = "1" ]; then
  export WAYLAND_DEBUG="${WAYLAND_DEBUG:-1}"
fi

log() {
  printf '%s\n' "$*"
  [ -n "${LOG_FILE:-}" ] && printf '%s\n' "$*" >>"$LOG_FILE" 2>/dev/null
  return 0
}

# ---- 运行环境 ----------------------------------------------------------
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/var/run}"
export WAYLAND_DISPLAY="${WAYLAND_DISPLAY:-wayland-0}"
# SDL 只做离屏渲染，画面由程序自己经 wl_shm 贴到合成器（不依赖 EGL/GLES）
export SDL_VIDEODRIVER="${SDL_VIDEODRIVER:-offscreen}"
export SDL_NOMOUSE=1
if [ -d "$APP_DIR/assets/xkb" ]; then
  export XKB_CONFIG_ROOT="${XKB_CONFIG_ROOT:-$APP_DIR/assets/xkb}"
  export XKB_DEFAULT_RULES="${XKB_DEFAULT_RULES:-evdev}"
  export XKB_DEFAULT_MODEL="${XKB_DEFAULT_MODEL:-pc105}"
  export XKB_DEFAULT_LAYOUT="${XKB_DEFAULT_LAYOUT:-us}"
fi

export NOVELDL_ROOT="$APP_DIR"
export NOVELDL_DATA="${NOVELDL_DATA:-$APP_DIR/data}"
export NOVELDL_CACHE="${NOVELDL_CACHE:-$APP_DIR/cache}"
# RG SD Plus 两块 1024×768 面板；显式给一份，省掉 board.ini 缺失时的探测分支
export NOVELDL_PANEL_W="${NOVELDL_PANEL_W:-1024}"
export NOVELDL_PANEL_H="${NOVELDL_PANEL_H:-768}"

mkdir -p "$XDG_RUNTIME_DIR" 2>/dev/null || true
chmod 700 "$XDG_RUNTIME_DIR" 2>/dev/null || true

trim_log() {
  [ -f "$LOG_FILE" ] || return 0
  size=$(wc -c <"$LOG_FILE" 2>/dev/null || printf '0')
  [ "$size" -le 524288 ] 2>/dev/null || : >"$LOG_FILE"
  return 0
}

# ---- 启动 --------------------------------------------------------------
if [ ! -f "$BIN" ]; then
  log "[launcher] binary missing: $BIN"
  exit 127
fi
[ -x "$BIN" ] || chmod +x "$BIN" 2>/dev/null || true
[ -x "$APP_DIR/novel-dl" ] || chmod +x "$APP_DIR/novel-dl" 2>/dev/null || true

trim_log
log "===== $(date '+%F %T' 2>/dev/null || echo unknown) ====="
log "[launcher] app=$APP_DIR bin=$BIN"

# 提前把触摸交还给应用：前端菜单放开 evdev grab 需要一点时间，
# 应用自己再写一次也无害（读到 0 会按 1 还原）。
if [ -w /sys/class/anbernic_misc/tpctrl ]; then
  echo 0 > /sys/class/anbernic_misc/tpctrl 2>/dev/null || true
  sleep 2
fi
log "[launcher] driver=$SDL_VIDEODRIVER wayland_display=$WAYLAND_DISPLAY xdg=$XDG_RUNTIME_DIR"
log "[launcher] weston_pids=$(pidof weston 2>/dev/null || echo none)"

cd "$APP_DIR" || exit 126

SDL_VIDEODRIVER="$SDL_VIDEODRIVER" "$BIN" "$@" >>"$LOG_FILE" 2>>"$TRACE_LOG"
rc=$?
log "[launcher] exit rc=$rc"
exit "$rc"
