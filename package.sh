#!/bin/sh
# 打包成设备可用的部署目录：
#
#   dist/Roms/APPS/NovelReader.sh
#   dist/Roms/APPS/NovelReader/
#
# 用法：sh package.sh [输出根目录，默认 dist]
# 把 dist/Roms/APPS 整个拷到 TF 卡同路径即可。
set -eu

SELF_DIR="$(cd "$(dirname "$0")" && pwd)"
OUT_ROOT="${1:-$SELF_DIR/dist}"
APPS_DIR="$OUT_ROOT/Roms/APPS"
OUT_DIR="$APPS_DIR/NovelReader"
VERSION="$(cat "$SELF_DIR/version.txt" 2>/dev/null || echo 1.0.0)"

cd "$SELF_DIR"

# 1) C++ 前端：静态链接，免得设备 glibc 版本不匹配
if [ ! -f build/novel_reader-mixed ]; then
  echo "[package] 未找到 build/novel_reader-mixed，先编译混合链接版"
  make mixed -j"$(nproc 2>/dev/null || echo 2)"
fi
# 2) Go 后端：交叉编译出的 linux/arm64 静态可执行文件
if [ ! -f novel-dl ]; then
  echo "[package] 缺少 novel-dl 后端（应为 linux/arm64 静态 ELF）"
  exit 1
fi
if [ "$(head -c 4 novel-dl | od -An -tx1 | tr -d ' \n')" != "7f454c46" ]; then
  echo "[package] novel-dl 不是 ELF，拒绝打包"
  exit 1
fi

echo "[package] version=$VERSION"
rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR/cache/chapters" "$OUT_DIR/cache/covers" "$OUT_DIR/data/app" "$OUT_DIR/data/backend"

cp build/novel_reader-mixed "$OUT_DIR/novel_reader"
cp novel-dl "$OUT_DIR/novel-dl"

# 3) 资源（字体 / 拼音词库 / 证书 / xkb）
#    xkb/rules 里有两个软链接（xorg/xfree86 -> base），TF 卡是 vfat 不支持；
#    应用固定用 evdev 规则，这两个兼容入口用不到，直接剔除。
cp -aL assets "$OUT_DIR/"
cp README.md "$OUT_DIR/README.md"
# 第三方组件说明与 go-novel-dl（AGPL-3.0）许可证副本
cp THIRD_PARTY_NOTICES.md "$OUT_DIR/THIRD_PARTY_NOTICES.md"
mkdir -p "$OUT_DIR/LICENSES"
cp licenses/AGPL-3.0.txt "$OUT_DIR/LICENSES/AGPL-3.0.txt"
rm -f "$OUT_DIR/assets/xkb/rules/xorg" "$OUT_DIR/assets/xkb/rules/xfree86"

# 4) 用户数据目录留空：首次运行生成 settings.ini / library.tsv，后端生成 site_catalog.db。
#    升级时只需把旧包里的 data/ 拷回新包即可保留书架、进度与书源配置。

cp NovelReader.sh "$APPS_DIR/NovelReader.sh"
chmod +x "$OUT_DIR/novel_reader" "$OUT_DIR/novel-dl" "$APPS_DIR/NovelReader.sh"

echo "[package] 产物："
echo "  $APPS_DIR/NovelReader.sh"
find "$OUT_DIR" -maxdepth 2 -type f | sed 's/^/  /'
du -sh "$APPS_DIR" 2>/dev/null || true
