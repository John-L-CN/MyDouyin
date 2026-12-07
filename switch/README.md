# MySwitch —— MyDouyin 的 Nintendo Switch 客户端

**0.2.0 起支持「本机模式」：只填一个 TVBox 订阅地址，Switch 独立运行，不需要任何服务器。**

把 MyDouyin 的**无头核心**（`internal/core`，七种模式的纯 Go 客户端 + 签名 + 媒体代理）留在 Go 侧运行，
Switch 上跑一个 **SDL2 + GLES2 + ffmpeg** 的原生前端，用手柄操作。设计与调研见
[../../docs/switch/PORTING-RESEARCH.md](../../docs/switch/PORTING-RESEARCH.md)、
[../../docs/switch/PORT-DESIGN.md](../../docs/switch/PORT-DESIGN.md)，
Android 路线（含 NextPlayer 播放器集成）见 [../../docs/switch/NEXTPLAYER.md](../../docs/switch/NEXTPLAYER.md)，
接手/运维看 [../../docs/switch/HANDOVER.md](../../docs/switch/HANDOVER.md)（交接文档）。

```
Switch (myswitch.nro) ──HTTP──► switchcore（NAS / PC / switchroot Linux）
        ffmpeg ◄── 媒体代理（m3u8/分片，局域网地址）── internal/media
```

## 两种运行方式

| 方式 | 需要什么 | 能力 |
| --- | --- | --- |
| **本机模式（默认）** | 一个 TVBox 订阅地址（TVBox JSON / 站点数组，type 0/1 的 CMS 站） | 影视/MyTV 的完整浏览与播放：分类 → 列表 → 详情 → 线路/剧集 → HLS 直连播放；搜索。不需要核心、账号或签名 |
| **网络核心** | NAS/PC/同机 Linux 上跑 `switchcore` | 原项目的全部七个模式（含抖音/红果/B站/YouTube 等签名与登录） |

**内置默认订阅：`http://www.饭太硬.cc/tv`（可改）**。这个地址其实是饭太硬的导航页（`/tv` 返回的是一张 logo 图，
页面在 `/tv.txt`），所以客户端会：取到图 → 自动试 `/tv.txt` 与站点根 → 从页面里的复制按钮
（`data-clipboard-text`）和裸链接中挑出配置 JSON → 依次尝试，第一个解析成功的站点生效。
中文域名在没有 IDN 的 libcurl 上也能用：`www.饭太硬.cc` 会被转成 `www.xn--sss604efuw.cc` 再发请求。

在「连接」页按 **L / R** 随时切换；本机模式按 **X** 改订阅（可以填 TVBox JSON、站点数组，或导航页），
网络核心按 **X/Y** 填地址与令牌。

本机模式是有意的子集：TVBox 的 CMS 站是公开 HTTP JSON，不需要 `a_bogus`/WBI 之类签名；
抖音/TikTok/YouTube 的签名与 SABR 协议仍在 Go 核心里（见 [PORT-DESIGN](../../docs/switch/PORT-DESIGN.md) §2）。

## 已验证 / 未验证

| 项 | 状态 |
| --- | --- |
| 核心侧新增 `cmd/switchcore`、局域网绑定、媒体代理局域网地址 | ✅ `go test -short ./internal/core` 通过 |
| 客户端 API 层对真核心的端到端 | ✅ `./test/run.sh`：19 项断言（feed→detail→play→取 m3u8→取 TS 分片→进度→历史→封面） |
| **本机模式（无核心）** | ✅ `./test/native_smoke.sh`：只起 mock 导航页+订阅站，导航页→挑链接→分类→列表→详情→播放全通；截图 `test/screenshots/native-*.png` |
| 内置默认订阅的解析链 | ✅ 实测：`/tv` 是图片 → 自动 `/tv.txt`（13 KB 页面）→ 提取 6 个配置链接 → 逐个尝试（本机 IP 对其中几个被 Cloudflare 限流，属网络侧） |
| 界面与播放（主机版，Xvfb） | ✅ `./test/ui_smoke.sh`，截图在 `test/screenshots/` |
| Switch NRO 交叉编译 | ✅ 已由 CI（devkitPro 容器，run 47752367780）产出 `myswitch.nro`，25.9 MB，`NRO0` + `MOD0` 头、romfs 内嵌字体；`make nro` / `./build-nro.sh` 可复现 |
| Switch 真机 | ⚠️ 未在硬件上跑过：软解性能、`switch-curl` TLS、底座 1080p、Home 键可读性需实机确认 |

## 快速开始（主机版，用来调界面和联调）

```sh
# 依赖：SDL2、libavformat/libavcodec/libswscale/libswresample、libcurl、GL 头文件、中文字体
make sim                      # 产出 build/host/myswitch

# 起核心（默认绑定 0.0.0.0，强烈建议给 token）
go build -o switchcore ./cmd/switchcore
./switchcore -data ./switch-core-data -bind 0.0.0.0 -port 8090 -token SECRET -info ./core.json

# 指向它（数据目录：$MYSWITCH_HOME 或 ./.myswitch）
mkdir -p .myswitch && cp assets/ui_font*.ttf .myswitch/
echo '{"core":"http://127.0.0.1:8090","token":"SECRET","lastMode":"tvbox"}' > .myswitch/config.json
./build/host/myswitch
```

主机版按键：方向键/WASD 移动，Enter 确认，Esc 返回，`Z`/`C` 是 X/Y，`[`/`]` 是 L/R，
`,`/`.` 是 ZL/ZR，`P` 是 +，`Ctrl+Q` 退出，`F12` 截图到数据目录 `screens/`。
接上手柄（Xbox/PS/Switch Pro）后与 Switch 上一致。

## 类型检查 Switch 专用分支（无 devkitPro 时）

```sh
make check-switch     # 用 test/shim/switch.h 顶 libnx，-D__SWITCH__ 编译 src/*.c 的语法
```

它不是 `make nro` 的替代：只保证「Switch 才走的分支」在语法/类型上与 libnx 调用对得上。

## 构建 Nintendo Switch 版（NRO）

需要 devkitPro：

```sh
dkp-pacman -S switch-dev switch-sdl2 switch-curl switch-ffmpeg
export DEVKITPRO=/opt/devkitpro
make -C switch nro            # 产出 switch/myswitch.nro
```

没有本机 devkitPro 时用容器：

```sh
docker run --rm -v "$PWD:/work" -w /work/switch devkitpro/devkita64 \
  bash -lc 'dkp-pacman -S --noconfirm switch-sdl2 switch-curl switch-ffmpeg && make nro'
```

或让 CI 构建：`.github/workflows/switch-nro.yml`（推 tag 或手动触发，产物 `myswitch.nro`）。

交付物（本机已构建）：`deliver/myswitch.nro`、`deliver/myswitch-sdcard.zip`（SD 卡布局 + 配置模板 + 说明）、
`deliver/switchcore-linux-{amd64,arm64}`（核心二进制）。

## 装到 Switch（CFW Homebrew）

SD 卡布局：

```
/switch/myswitch.nro                 ← 构建产物
/switch/myswitch/ui_font.ttf          ← 可选：覆盖 romfs 里的拉丁字体
/switch/myswitch/ui_font_cjk.ttf      ← 可选：覆盖 romfs 里的中日韩字体
/switch/myswitch/config.json          ← 见下方两种模式
/switch/myswitch/myswitch.log         ← 出问题时看这里
/switch/myswitch/screens/*.png        ← 按 F12/截图键的抓图
```

`config.json`：

本机模式（默认，无需服务器；订阅内置，可改）：

```json
{"native":true,"tvbox":"http://www.饭太硬.cc/tv","core":"","token":"","volume":80,"seekStep":10}
```

网络核心模式：

```json
{"native":false,"core":"http://192.168.1.21:8090","token":"SECRET","volume":80,"seekStep":10}
```

核心那台机器上：

```sh
./switchcore -data ./switch-core-data -bind 0.0.0.0 -port 8090 -token SECRET
```

首次启动若连不上，会在「连接」页显示错误：`+` 重试，`X` 改地址，`Y` 改令牌（Switch 用系统软键盘）。

**只放在局域网**：NRO 版关闭了 TLS 证书校验，核心也没有为公网设计。

## 走 Android 路线（可把播放交给 NextPlayer）

刷 switchroot Android 的话，不需要这份 C 前端：直接装仓库里的 TV APK（`tv/android`），
播放设置里有「外部播放」，详情页有「外部播放 ↗」，会把地址/请求头/字幕/进度/倍速交给
[NextPlayer](https://github.com/anilbeesetti/nextplayer)（MX 兼容的 VIEW intent），
回来再按它回报的位置记进度。细节见 [../docs/switch/NEXTPLAYER.md](../docs/switch/NEXTPLAYER.md)。

```sh
cd tv/android && ./gradlew :app:assembleDebug     # 产出 app/build/outputs/apk/debug/app-debug.apk
adb install -r app/build/outputs/apk/debug/app-debug.apk
adb install -r NextPlayer.apk                      # F-Droid / GitHub Releases
```

## 手柄映射

| 逻辑键 | Switch | 主机调试 | 作用 |
| --- | --- | --- | --- |
| 方向 / 左摇杆 | D-pad / 摇杆 | 方向键 / WASD | 焦点；播放中左右 ±5 s |
| A | A | Enter/Space | 打开；播放中暂停 |
| B | B | Esc | 返回；播放中退出 |
| X | X | Z | 刷新；播放中音量 −；连接页改地址 |
| Y | Y | C | 搜索；播放中音量 +；连接页改令牌 |
| L / R | L / R | `[` `]` | 切频道 / 切线路 / 切模式 |
| ZL / ZR | ZL / ZR | `,` `.` | −/+ `seekStep` 秒 |
| + | Plus | P | 设置；播放中回首页 |
| 退出 | Home | Ctrl+Q | 结束 |

## 屏幕

1. **连接**：核心地址/令牌、连接状态、错误。
2. **首页**：左侧模式轨（影视/B站/红果/人人/YouTube/抖音/TikTok）+「继续观看」。
3. **信息流**：频道页签（L/R 切换）+ 横向卡片架；到底自动翻页（复用最后一架的 cursor）。
4. **详情**：封面、元数据、简介、线路页签、剧集网格；续播点来自核心的 `resumePositionSec`。
5. **播放**：全屏视频 + 进度条/暂停提示；每 10 s 回写进度。
6. **搜索**：软键盘输入，结果按架展示（单模式搜索，模式来自当前页）。

## 目录

```
switch/
  Makefile          # sim / test / nro / clean
  Makefile.nro      # devkitPro（libnx switch_rules）
  src/*.c|h         # 客户端（约 4.7k 行）
  third_party/      # stb_truetype / stb_image / stb_image_write
  assets/           # 两支字体
  test/
    mock_cms.py     # TVBox type-1 CMS 的本地模拟站
    sub.json        # 指向模拟站的订阅
    make-media.sh   # 用 ffmpeg 生成 HLS 样本与封面
    api_test.c      # 客户端 API 层的端到端断言
    run.sh          # 起核心 + 模拟站，跑 api_test
    ui_smoke.sh     # Xvfb 里跑界面并逐屏截图
    screenshots/    # home / feed / detail / play
```

## 核心侧的改动

| 文件 | 改动 |
| --- | --- |
| `internal/core/core.go` | `Config` 增加 `bindAddr`、`token`；`listen()` 可变绑定并在 `0.0.0.0` 时对外宣告网卡地址 |
| `internal/core/switch_port.go`（新增） | `advertiseURL`、`firstNonEmpty` |
| `internal/media/proxy.go` | `SetLocalProxyListen`、`advertisedAddr`（`[::]` → 局域网 IP） |
| `cmd/switchcore`（新增） | 独立核心进程，打印/落盘启动信息 |
| `internal/core/testdata/contract_fixtures.json` | 随线协议再生成 |

## 已知限制

- 软解：720p30 可期，1080p 需在核心侧选低档清晰度；无硬件解码器。
- 未接字幕、弹幕、评论、登录扫码（都在核心的 API 里，后续可加：`/api/v1/subtitle`、`/api/v1/danmaku`、`/api/v1/auth/*`）。
- 封面缓存不回收（64 槽按 URL 去重），长时间浏览会占几百 MB 显存/内存。
- 搜索只搜当前模式；跨源搜索可传 `mode=all`，界面尚未暴露。
