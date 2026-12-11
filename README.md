# NovelReader —— RG DS Plus 双屏多源小说阅读器

基于 [go-novel-dl](https://github.com/guohuiyuan/go-novel-dl)（作者 [guohuiyuan](https://github.com/guohuiyuan)，AGPL-3.0）的掌机前端：搜索、书架、双屏阅读、整本下载，全部在一台 RG DS Plus 上离线可用。

![书架](docs/screenshots/01-home.png)

## 功能

- **多源聚合搜索**：接入 go-novel-dl 的 20+ 书源，同一本书自动合并多源结果；列表直接标出命中的源。
- **一键换源（可读章数）**：详情页「换源 N」列出每个源的**可读章节数**（未锁定）/ 总章数，全可读标绿；起点这类“总章最多但大量付费锁”的源一眼可辨，切到笔趣阁 / 书海阁等完整源后自动重载目录。
- **双屏连续阅读**：1024×1536 逻辑画布按上下两块 1024×768 屏切开，正文从上屏流到下屏，翻页、字号、行距、段距实时重排。
- **离线与下载**：章节读取顺序为 内存 → 磁盘缓存 → 后端本地库（`local=1`）→ 源站；详情页可一键整本下载，退出应用后下载在后台继续。
- **目录缓存**：打开详情/继续阅读时先读 `cache/catalog`，有缓存立即显示目录，同时在后台只拉第 1 页校验章数与首章 id；一致就不重拉，变了才整本刷新，源站不可达时保留本地目录。
- **书架与进度**：搜索/阅读不会自动把书塞进书架——在详情页点「加入书架」或按 Y 才加入；阅读进度按章节与页内码点偏移记录，换字号后仍能回到原来的段落。
- **系统亮度**：优先 `/dev/disp` ioctl，缺失时回退 `/sys/class/backlight`，两块面板同时写入；设置页和阅读页工具栏都可调。
- **下屏触摸**：完整手势（点击翻页、上下滑翻页、长按呼出工具栏、键盘输入、列表拖动），并接管 `tpctrl` 避免与系统菜单抢触摸；退出时恢复原值（启动时若读到残留 0 也按 1 还原）。
- **5 套阅读主题**：纸白、米黄、灰绿、深灰、纯黑；支持翻页方向、点击翻页、段落间距、屏幕常亮等设置。

| 搜索 | 详情 |
| --- | --- |
| ![搜索](docs/screenshots/02-search.png) | ![详情](docs/screenshots/03-detail.png) |

| 阅读 | 工具栏 |
| --- | --- |
| ![阅读](docs/screenshots/04-reader.png) | ![工具栏](docs/screenshots/05-toolbar.png) |

## 架构

```
NovelReader.sh
  └─ novel_reader（C++17 / SDL2）
       ├─ 1024×1536 离屏画布，SDL offscreen 视频驱动
       ├─ wl_shm 两个 xdg_toplevel 分别贴到 output#0 / #1
       ├─ 触摸：/dev/input/event*（gt9xx，EVIOCGRAB 独占）
       └─ 后端：fork novel-dl web --port 18080 --no-browser
                    cwd=<app>/data/backend，SQLite 存书源与缓存
```

- 前端只认一块画布，业务代码不感知双屏；`Platform::end()` 负责读回像素并拆成上下两半 present。
- 后端所有相对路径以 `data/backend` 为根，下载、缓存、站点库与应用自身数据隔离。
- 章节正文在 `backend.cpp::normalizeChapter` 里统一清洗 HTML、实体与空行，排版层只处理纯文本。

## 后端与致谢

本项目的书源能力来自 [go-novel-dl](https://github.com/guohuiyuan/go-novel-dl)：

- 上游作者：[guohuiyuan](https://github.com/guohuiyuan)（小锅饭）及项目贡献者
- 使用版本：v1.0.22（commit `efa80e1`）
- 许可证：GNU Affero General Public License v3.0（AGPL-3.0）
- 集成方式：前端不链接其代码，而是在应用目录内以独立进程启动
  `novel-dl web --port 18080 --no-browser`，通过本地 HTTP 接口调用；
  后端数据（SQLite、下载、书源配置）隔离在 `data/backend/`
- 二进制来源：release 包中的 `novel-dl` 由上游原始源码以
  `CGO_ENABLED=0 GOOS=linux GOARCH=arm64` 静态编译，**未修改源码**

因此分发包中的 `novel-dl` 遵循 AGPL-3.0，随包附带 `LICENSES/AGPL-3.0.txt`；
对应源码可从上游仓库按上述 commit 获取，Release 页面同时提供该版本的源码包。
完整第三方组件清单见 [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)。

感谢 go-novel-dl 作者对书源解析与下载链路的长期维护——没有这个项目，
本前端无法在掌机上离线使用。

## 构建

依赖 `third_party/prefix` 中的 aarch64 静态库（SDL2、SDL2_ttf、freetype、OpenSSL、wayland、xkbcommon）。宿主机不需要 aarch64 工具链，统一用 Docker 交叉构建：

```bash
# 前端（动态 libc + 静态 SDL，与设备上 FreeManga 的链接方式一致）
docker run --rm -v "$PWD/..":/w -w /w/novel_reader fm-build:latest make mixed -j4

# 后端（Go，纯静态）
cd ../go-novel-dl
CGO_ENABLED=0 GOOS=linux GOARCH=arm64 \
  go build -trimpath -ldflags "-s -w" \
  -o ../novel_reader/novel-dl ./cmd/novel-dl
```

> 不要用 `make static` 出真机包：全静态 glibc 下 `SDL_CreateRenderer` 在 offscreen 驱动会 SIGSEGV。`make mixed` 只静态链接 SDL/OpenSSL，libc 走设备动态库。

容器内无头出图（验证 UI，不依赖真机）：

```bash
SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software NOVELDL_ROOT=$PWD \
  ./build/novel_reader --shot build/shot.bmp --wait 2000
```

## 打包与部署

```bash
./package.sh          # 产出 dist/Roms/APPS/{NovelReader.sh,NovelReader/}
```

TF 卡是 vfat，不支持软链接，脚本会在打包时剔除 `assets/xkb/rules/{xorg,xfree86}` 两个兼容入口（应用固定用 evdev 规则）。

部署到 RG DS Plus：

```bash
ssh -i ~/.ssh/id_mac_anbernic root@192.168.8.115 'mount -o remount,rw /mnt/mmc'
tar -C dist/Roms/APPS -cf - NovelReader NovelReader.sh \
  | ssh -i ~/.ssh/id_mac_anbernic root@192.168.8.115 'tar -xf - -C /mnt/mmc/ROMS/APPS'
```

从系统菜单启动 `APPS/NovelReader.sh`，或 SSH 直接运行。应用退出时会恢复 `tpctrl`。

## 操作

### 按键

| 场景 | 按键 |
| --- | --- |
| 书架 | 上下选书、A 继续阅读、X 详情、Y 搜索、Start 设置、B 两次退出 |
| 搜索 | 方向键选键盘、A 输入、Start 搜索、Select 切换键盘/结果、Y 中英、X 清空、B 返回 |
| 详情 | 上下选章、A 阅读、X 下载全本、Y 加入/移出书架、Select 换源、L1/R1 跳 10 章、B 返回 |
| 阅读 | 左右/上下翻页、L1/R1 上/下一章、A 下一页、B 详情、X 目录、Y 亮度、Start 工具栏、Select 设置 |
| 设置 | 上下选项、左右调整、A 执行 |

### 触摸（仅下屏）

- 书架/详情/设置：直接点按钮、点列表项、拖动目录滚动；详情页按钮行第 4 个「换源 N」可切换书源。
- 阅读：单击左 1/3 上一页、右 1/3 下一页、中间呼出工具栏；上滑下一页、下滑上一页；长按 0.6 秒呼出工具栏。
- 搜索：QWERTY 键盘 + 候选栏，点候选上屏，空格选第一个候选。
- 工具栏：顶部「返回/目录/亮度/字号/设置」，底部「上一章/上一页/目录/下一页/下一章」。

> 触摸屏物理上就是下面那块屏，所以画布坐标 y 统一加 768；上屏内容是只读展示。

## 亮度

`src/brightness.cpp` 双通道：

1. `/dev/disp`：`ioctl(0x102)` 写、`ioctl(0x103)` 读，raw 0..255，可用区间 20..226，UI 等级 0..8。
2. sysfs 兜底：`/sys/class/backlight/*`（本机是 `backlight`、`backlight1`，max 255），两块面板一起写。

本机固件没有 `/dev/disp`，启动日志会打印 `disp unavailable ... sysfs fallback`。

亮度直接按 **raw 1..255** 设置，不再分 8 档、也不做百分比换算：

- 设置页亮度行显示 `当前值 / 255`，左右键一次 ±1，按住连发；触摸行右侧 +10、左侧 -10。
- 阅读页 `Y` 或工具栏「亮度」跳到设置页亮度行。
- 1 是夜里最低可见亮度（0 会黑屏，代码下限为 1），255 为最亮。
- 旧版本 settings 里的 0..8 档位会在加载时自动迁移（0→1、5→160、8→255）。
- 应用退出不恢复原亮度（用户设定即系统亮度）。

## 数据与配置

```
<app>/data/settings.ini     # key=value，缺键用默认
<app>/data/books.tsv        # 书架与进度，11 列 TSV（首行表头）
<app>/data/backend/         # novel-dl 的 SQLite、下载、源站缓存
<app>/cache/chapters/       # 前端章节纯文本缓存，可整体删除
<app>/cache/catalog/        # 目录缓存（site__bookid.json），离线也能进详情
<app>/cache/backend.log     # 内嵌后端 stdout/stderr
```

日志 `cache/novel_dl.log` 超过 512KB 自动截断；`SIGUSR1` 会把当前帧写到 `/tmp/novel_live.bmp`，方便真机截图。

启动脚本会先把 `tpctrl` 切成 0 并等 2 秒，再启动应用：固件的前端菜单释放触摸的 evdev 独占需要一点时间，提前切换能让应用稳定拿到触摸；应用退出时仍会把 `tpctrl` 还原成 1。

## 已知限制

- 不显示网络封面（裁剪掉 stb_image/webp 解码，用占位图代替），减少依赖与内存。
- 搜索结果列表在上屏，只能用手柄选择；下屏负责键盘与操作。
- 换源面板的章节数需要逐源拉一次目录，前几秒显示「统计中…」，完成后自动刷新。
- 起点源只提供免费章节，付费章节会显示「限」；遇到章节不全优先换到笔趣阁 / QQ 阅读。
- 下载任务进度只在内存轮询，应用重启后不会恢复进行中的任务。
- 设备无 `/dev/disp`，亮度只走 sysfs。
