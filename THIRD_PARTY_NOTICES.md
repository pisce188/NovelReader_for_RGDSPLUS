# 第三方组件与致谢

## go-novel-dl（后端 `novel-dl`）

- 项目主页：https://github.com/guohuiyuan/go-novel-dl
- 作者：guohuiyuan（小锅饭）及项目贡献者
- 使用版本：v1.0.22（commit `efa80e1`）
- 许可证：GNU Affero General Public License v3.0，全文见 [`licenses/AGPL-3.0.txt`](licenses/AGPL-3.0.txt)

go-novel-dl 是多源小说搜索 / 目录 / 正文下载的后端。本项目的 C++ 前端以独立进程方式启动它：

```
novel-dl web --port 18080 --no-browser
```

前端通过该本地 HTTP 服务完成聚合搜索、换源、目录与章节正文读取，后端数据（SQLite、下载文件、书源配置）放在应用的 `data/backend/` 目录下。

**修改说明**：本仓库不包含也不修改 go-novel-dl 的源码；release 包中的 `novel-dl` 由其原始源码以
`CGO_ENABLED=0 GOOS=linux GOARCH=arm64` 静态编译得到。若需要对应源码，可从上游仓库检出上述 commit，
或使用 Release 页面附带的源码包。

**AGPL 合规**：本项目分发的 `novel-dl` 二进制遵循 AGPL-3.0。随包提供该许可证全文；对应源码的获取方式与上游链接一并给出。

## 运行库与素材

| 组件 | 许可证 |
| --- | --- |
| SDL2 / SDL2_ttf | zlib License |
| FreeType | FreeType License / GPLv2 |
| Wayland client 库 | MIT |
| xkbcommon | MIT |
| OpenSSL | Apache-2.0 |
| stb_image / stb_image_resize2 | public domain / MIT |
| 文泉驿微米黑 `wqy-microhei.ttc` | Apache-2.0 |
| 拼音词库（Rime `luna.dict.yaml`、`essay.txt` 等） | 见 `tools/gen_pinyin.py` 头部说明 |

感谢上述项目与作者的开源工作。
