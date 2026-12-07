# 交接文档：MySwitch（MyDouyin → Nintendo Switch）

> 版本 **0.2.1** · 交接状态：**可交付、可复现构建、真机验收待做**
> 相关文档：[调研](PORTING-RESEARCH.md) · [设计](PORT-DESIGN.md) · [NextPlayer 集成](NEXTPLAYER.md) · [构建与使用](../../switch/README.md)

---

## 0. 一页速览

| 项 | 状态 |
| --- | --- |
| 目标 | 把 `margbug01/MyDouyin` 搬到 Switch，原生 NRO、手柄操作；并集成 NextPlayer（Android 路线） |
| 产物 | `deliver/myswitch.nro`（25.9 MB，0.2.1）、`deliver/myswitch-sdcard.zip`、`switchcore-linux-{amd64,arm64}`、Android APK（本地构建） |
| **默认运行方式** | **本机模式**：内置订阅 `http://www.饭太硬.cc/tv`，只读订阅，Switch 独立运行，**不需要任何服务器** |
| 可选运行方式 | 网络核心：NAS/PC 上跑 `cmd/switchcore`，解锁抖音/红果/B站/YouTube 等需要签名与登录的七模式 |
| 验证程度 | 主机端全链路 19/19、界面四屏、本机模式端到端、NRO 交叉编译成功（CI）；**Switch 真机未跑** |
| 未完成 | 真机性能/满意度、字幕与弹幕、B站等需签名的模式原生实现、Android 路线真机联调 |
| 交接第一件事 | 按 §9「真机验收清单」跑一遍，把结果填回 §9 的表 |

---

## 1. 目标与边界

**已经做到**：

1. Switch 上跑得起来的原生 NRO（libnx + SDL2 + ffmpeg + curl），手柄完整映射，无鼠标依赖。
2. **本机模式**：内置 TVBox 订阅，分类 → 列表 → 详情 → 剧集 → HLS 播放，全程不连任何外部服务（除订阅站与片源本身）。
3. **网络核心模式**：复用原项目 Go 内核，七模式全量能力（签名、登录、媒体代理）。
4. Android/Android TV 客户端新增 **NextPlayer 外部播放**（播放设置页 + 详情页两个入口，带请求头/字幕/续播/倍速，回执写进度）。
5. 可复现构建：主机版、NRO（容器/CI）、Android APK，均有脚本或 workflow。

**明确没做（不是遗漏，是取舍）**：

- 抖音 `a_bogus` / TikTok `X-Bogus`、B站 `WBI`、YouTube `SABR`、红果 `CENC` 的**原生 C 实现**——这些留在 Go 内核里，需要网络核心模式。
- 字幕、弹幕、评论、扫码登录在 NRO 上未接（接口在核心里，前端工作量）。
- Switch 硬件解码不可用（自制程序没有 NVDEC/MediaCodec），目前是 ffmpeg 软解。

---

## 2. 架构

```
本机模式（默认）
  NRO ──HTTP──► TVBox 订阅站 / CMS 站（公开 JSON，无签名）
       └─ native.c：订阅解析 → 分类/列表/详情/线路 → 直连 HLS → ffmpeg → SDL

网络核心模式（可选）
  NRO ──HTTP(token)──► switchcore（NAS/PC/switchroot Linux）
       │                   └─ internal/core：七模式适配器 + 签名 + 媒体代理
       └── 媒体代理（局域网地址、m3u8 重写）──► ffmpeg → SDL
```

两条路共用同一套界面与播放器：`native.c` 的六个函数与 `coreapi.c` 签名完全一致，`main.c` 只做派发。

**核心侧只改了三处**（最小侵入，默认行为不变：Android 仍 `127.0.0.1` + 随机 token）：

| 文件 | 改动 |
| --- | --- |
| `internal/core/core.go` | `Config` 增加 `bindAddr`/`token`；`listen()` 可变绑定，`0.0.0.0` 时对外宣告网卡地址 |
| `internal/core/switch_port.go`（新增） | `advertiseURL`、`firstNonEmpty` |
| `internal/media/proxy.go` | `SetLocalProxyListen`、`advertisedAddr`（`[::]:port` → 局域网 IP） |
| `internal/core/testdata/contract_fixtures.json` | 随线协议再生成（`TestContractFixturesInSync`） |

---

## 3. 代码地图（新增 / 修改）

### 3.1 Switch 前端（新增，`switch/`，约 5.2k 行 C）

| 文件 | 行数 | 职责 |
| --- | --- | --- |
| `src/main.c` | 1123 | 六屏状态机（连接/首页/信息流/详情/播放/搜索）、焦点、封面缓存、**本机/核心派发**、F12 截图 |
| `src/native.c` | 794 | 本机 provider：订阅 → 导航页解析 → CMS JSON（class/list/vod_play_url）→ 与核心同形的 feed/detail/play、搜索 |
| `src/coreapi.c` | 628 | 核心 API 客户端（`model.go` 的 C 镜像） |
| `src/player.c` | 537 | ffmpeg 解码、音频环形缓冲、音频主时钟 A/V 同步、seek |
| `src/render.c` | 429 | **SDL_Renderer** 绘制、双字体动态图集（stb_truetype）、封面（stb_image）、I420 视频 |
| `src/json.c` | 343 | JSON 解析（含 `\uXXXX`、代理对） |
| `src/util.c` | 334 | 日志、UTF-8、路径、**RFC 3492 punycode**（中文域名 → `xn--…`） |
| `src/input.c` | ~180 | libnx pad / SDL 手柄 → 统一按键模型（死区、重复） |
| `src/store.c` | ~90 | `config.json`（core/token/tvbox/native/volume/seekStep） |
| `src/http.c` | ~300 | curl 单工作线程 + 完成队列；IDN 转换；可设超时 |
| `third_party/` | — | `stb_truetype` / `stb_image` / `stb_image_write` |
| `assets/` | 4.8 MB | `ui_font.ttf`（DejaVu，拉丁）+ `ui_font_cjk.ttf`（Droid Sans Fallback，CJK） |
| `Makefile` / `Makefile.nro` / `build-nro.sh` | — | 主机构建 / devkitPro 构建 / 容器构建 |
| `test/` | — | `mock_cms.py`、`run.sh`、`api_test.c`、`ui_smoke.sh`、`native_smoke.sh`、`shim/switch.h` |

### 3.2 Go 侧（新增 / 修改）

| 文件 | 说明 |
| --- | --- |
| `cmd/switchcore/main.go`（新增） | 独立核心进程：`-data -cache -bind -port -token -info`，打印并落盘启动信息 |
| 三处补丁 | 见 §2 表格 |

### 3.3 Android 侧（NextPlayer 集成，新增 / 修改）

| 文件 | 说明 |
| --- | --- |
| `player/ExternalPlayer.kt`（新增） | MX 兼容 VIEW intent：MIME、标题、位置(ms)、`headers`、`subs*`、`decode_mode`、`playback_speed`、`keys.dpad_up_down`、`return_result`；未装时退化为系统选择器 |
| `player/PlayerScreens.kt` | 播放设置新增「外部播放」页签 |
| `ui/AppViewModel.kt` | `playInExternalPlayer()`（播放中交棒）、`playInExternalPlayer(request)`（详情页先解析后交棒）、`onExternalPlayerReturn()` |
| `player/PlaybackController.kt` | `adoptExternalPosition(ms)`：用外部播放器位置回写进度 |
| `ui/DetailScreen.kt` | 详情页「外部播放 ↗」 |
| `MainActivity.kt` | `registerForActivityResult` 接回执 |
| `AndroidManifest.xml` | `<queries>` 声明 NextPlayer 包与 VIEW intent |

---

## 4. 关键决策与理由（接手前必读）

| 决策 | 理由 |
| --- | --- |
| UI 重写而不是复用 | MyGo 只有 Cocoa/Win32 后端（`layer_linux.go` 直接返回"不可用"），Switch 上没有可复用界面代码 |
| 核心不强行塞进 NRO | Go 无 devkitA64 目标；`a_bogus`/X-Bogus/WBI/SABR 是 23.8 万行 Go 的一部分，重写成本远高于"另起一个进程" |
| **本机模式只做 TVBox** | CMS 站是公开 HTTP JSON，无签名无账号；这是"无需服务器"里性价比最高的一块 |
| 绘制用 SDL_Renderer，不用裸 GLES2 | devkitPro portlibs 不导出全部 GL 入口（链接时缺 `glCreateShader`），SDL 自己带 GL 绑定，跨主机/NS 一套代码 |
| 双字体（拉丁 + CJK） | Droid Sans Fallback **没有拉丁字形**，单字体时 `YouTube`/`B站` 会变成豆腐块 |
| 中文域名自带 punycode | devkitPro 的 libcurl 不带 IDN；`www.饭太硬.cc` 必须转 `www.xn--sss604efuw.cc` |
| 订阅地址支持"导航页" | 用户给的 `http://www.饭太硬.cc/tv` 实际返回 logo 图，页面在 `/tv.txt`；解析器会自动派生并抽取页面里的配置链接 |
| 播放地址分隔用 `strstr` 手切 | CMS 的 `vod_play_url` 用 `$$$`/`#`/`$` 分层，`strtok` 会把 `$` 也当分隔符，把 `第1集$url` 切碎 |

---

## 5. 构建

### 5.1 主机版（开发/联调用）

```sh
make -C switch sim            # 依赖 SDL2/ffmpeg/libcurl/GL 头 + 中文字体
# 数据目录 .myswitch；配置见 §6
```

本机当时是"Debian 缺 libgbm-dev 冲突"，用 `apt-get download` 解包到 `~/hostdeps` 后以 `HOSTDEPS=` 前缀链接的；正常 Debian 直接 `apt install libsdl2-dev libavformat-dev ...` 即可。

### 5.2 NRO（devkitPro）

```sh
# 本机有 devkitPro：
dkp-pacman -S switch-dev switch-sdl2 switch-curl switch-ffmpeg switch-sdl2_image
export DEVKITPRO=/opt/devkitpro
make -C switch nro

# 没有 devkitPro：容器
./switch/build-nro.sh
```

**构建环境的坑（都已踩过并修好）**：

| 现象 | 原因 / 处理 |
| --- | --- |
| `pkg.devkitpro.org` 返回 403 | Cloudflare 对本机出口的拦截；换网络/走 CI。CI 里对 `dkp-pacman` 做了 10 次重试，仍 403 就重跑整个 job（每次 runner 出口 IP 不同） |
| `docker pull devkitpro/devkita64` 卡层 / 限流 | 国内镜像多数不含该镜像或限流；最终用 **GitHub Actions 容器**构建 |
| `make[3]: .../build/switch/Makefile.nro: No such file` | devkitPro 规则用 `notdir $(CURDIR)` 判断内外层，`BUILD` 必须是单层目录名 → `BUILD := build` |
| `SDL2/SDL.h: No such file` | `LIBDIRS` 要写前缀根（`$(PORTLIBS) $(LIBNX)`），规则自己拼 `/include` |
| `'HidNpadButton_Home' undeclared` | HOME 不是 pad 按键，用 `appletMainLoop()` 判断退出 |
| `ld: unrecognised emulation mode: tp=soft` | `LD` 必须是 gcc driver（`LD := $(CC)`），不能用裸 `aarch64-none-elf-ld` |
| `ld: cannot find *.o` | 要按模板导出 `OFILES_SRC`/`OFILES_BIN`，并把对象挂成 `.elf` 的依赖 |
| `undefined reference to glCreateShader` | portlibs 不导出 GL 入口 → 改用 SDL_Renderer（已改） |
| `undefined reference to dav1d_*` | 用 portlibs 的 `pkg-config` 取 libav 依赖链（`-ldav1d` 等），不要手写 LIBS |

### 5.3 CI（当前产出 NRO 的方式）

- 仓库：**`John-L-CN/myswitch-build`（私有，临时）**，只含 `switch/` + workflow。
- 触发：`gh workflow run nro.yml --ref main`；成功样例 run **47758718794**（0.2.1）。
- 产物：artifact `myswitch-nro`（`myswitch.nro`）。
- 上游仓库里的等价 workflow：`.github/workflows/switch-nro.yml`（推 tag 或手动触发）。
- 交接后可选：把 `myswitch-build` 删掉，或改成正式仓库；NRO 也能在任意 devkitPro 环境本地编。

### 5.4 Android APK（NextPlayer 集成验证）

```sh
cd tv/android
ANDROID_HOME=... JAVA_HOME=... ./gradlew :app:assembleDebug
# 产物 app/build/outputs/apk/debug/app-{arm64-v8a,armeabi-v7a,universal}-debug.apk
# 内核 .so：../../scripts/build-android-tv-core.sh --abi arm64-v8a
```

已校验：`aapt2 dump badging` 包名/版本正常、清单含 `<queries>` NextPlayer、DEX 含 `dev.anilbeesetti.nextplayer`、`lib/arm64-v8a/libmydouyin_core.so` 已打包。

---

## 6. 运行配置

`/switch/myswitch/config.json`（默认已给本机模式 + 内置订阅）：

```json
{"native": true, "tvbox": "http://www.饭太硬.cc/tv", "core": "", "token": "", "volume": 80, "seekStep": 10}
```

网络核心模式只需把 `native` 改 `false`，填 `core`/`token`：

```json
{"native": false, "core": "http://192.168.1.21:8090", "token": "SECRET"}
```

核心启动：

```sh
./switchcore-linux-arm64 -data ./core-data -bind 0.0.0.0 -port 8090 -token SECRET
```

手柄：D-pad/左摇杆 焦点；A 打开/暂停；B 返回/退出播放；X 刷新/音量−/连接页改地址或订阅；
Y 搜索/音量+/改令牌；L R 切频道/线路/模式（连接页切本机/核心）；ZL ZR ±10 s；`+` 设置；HOME 退出。

---

## 7. 测试与验收（现在就能跑）

| 命令 | 覆盖 | 期望 |
| --- | --- | --- |
| `go test -short ./internal/core` | 契约 + 新字段 | `ok` |
| `go test -short . ./internal/...` | 全量 | 除 `internal/app`、`internal/media` 的既有环境相关失败（原始 HEAD 同样失败）外全部 `ok` |
| `switch/test/run.sh` | 真核心 + mock 站 + HLS | `19 passed, 0 failed` |
| `switch/test/ui_smoke.sh` | 核心模式界面 | 四张截图 + `player: open http://192.168.x.x:port/...` |
| `switch/test/native_smoke.sh` | **本机模式**（无核心） | 日志含 `candidate config link(s)` → `usable site(s)` → `categories` → `player: open …m3u8` |
| `make -C switch check-switch` | Switch 专属分支类型检查 | `console branches type-check (libnx shim)` |
| NRO 自检 | 二进制结构 | `NRO0@0x10`、`MOD0@0xF0`、含 `0.2.1` 与 `data-clipboard-text=` |

---

## 8. 交付物与校验

| 文件 | 大小 | sha256 |
| --- | --- | --- |
| `deliver/myswitch.nro` | 25.9 MB | `250469450d23e8fc7942a78c79c38ac0b5f89ce08cbcb9d9a5d20f86abd90760` |
| `deliver/myswitch-sdcard.zip` | 13 MB | `637899a6ba1628a710abe686cca0d3d1e090f58c4b98941a0803a7b7e28d43cb` |
| `deliver/switchcore-linux-amd64` | 16 MB | 见 `sha256sum` 现场 |
| `deliver/switchcore-linux-arm64` | 14 MB | 同上 |

SD 卡布局：`/switch/myswitch.nro`、`/switch/myswitch/config.json`（字体已内嵌 romfs，可选覆盖）。

---

## 9. 真机验收清单（**接手第一件事**）

| # | 项 | 怎么验 | 结果 |
| --- | --- | --- | --- |
| 1 | 启动与菜单 | Homebrew Menu 进 MySwitch，无崩溃、无黑屏 | ☐ |
| 2 | 本机模式加载 | 连接页按 A：日志出现 `candidate config link(s)`；成功进信息流 | ☐ |
| 3 | 中文与字体 | 标题/剧名/界面无豆腐块 | ☐ |
| 4 | 封面与图片 | 卡片封面能出图（core 模式经 `/api/v1/image`；本机模式直连） | ☐ |
| 5 | 播放与音画同步 | 720p HLS 能播，音画不漂移 | ☐ |
| 6 | 软解性能 | 记录 720p/1080p 帧率与掉帧；1080p 是否需在核心侧降档 | ☐ |
| 7 | 手柄全键 | D-pad/摇杆/A/B/X/Y/L/R/ZL/ZR/+ /HOME 逐项走一遍 | ☐ |
| 8 | 快进与续播 | ZL/ZR ±10 s；退出再进是否能续播（核心模式看 `resumePositionSec`） | ☐ |
| 9 | 待机/唤醒 | 睡眠后回来画面与音频正常 | ☐ |
| 10 | 底座 1080p | 底座模式下画面是否缩放正确、不裁切 | ☐ |
| 11 | 网络切换 | WiFi 断开/重连后能恢复（提示与重试） | ☐ |
| 12 | 核心模式 | 配 `switchcore` 后七模式可进、媒体代理地址为局域网 IP | ☐ |
| 13 | 日志位置 | 出问题时能从 `sdcard:/switch/myswitch/myswitch.log` 取日志 | ☐ |

已知需要在真机上重点观察的两点：**软解帧率**（`player.c` 的帧队列只有 10 帧，慢了会丢帧）与 **`switch-curl` 的 TLS 能力**（当前设计假定核心走局域网 HTTP，NRO 关闭了证书校验）。

---

## 10. 已知限制与风险

1. **无硬解**：720p30 可期，1080p 建议在核心侧选低清晰度（`/api/v1/play` 的 `quality`）。
2. **本机模式的能力边界**：只覆盖无签名 CMS 站；抖音/红果/B站/YouTube 必须走核心。
3. **订阅站可用性**：内置 `http://www.饭太硬.cc/tv` 是导航页，配置链接由第三方维护；从某些出口 IP 会被 Cloudflare 限流（503/429）。解析器会依次尝试并给出明确错误，不会白屏。
4. **未接字幕/弹幕/评论/扫码登录**（NRO）。
5. **封面缓存不回收**（64 槽按 URL 去重），长时间浏览占内存/显存。
6. **TLS**：NRO 关闭证书校验，核心只应放局域网；不要暴露到公网。
7. **NextPlayer 是 GPL-3.0**：只发 VIEW intent，不链接、不打包；分发 APK 时按其许可证提供源码。
8. **Go 侧既有测试噪音**：`internal/app`、`internal/media` 的部分失败在原始 HEAD 上也失败（GUI/ffmpeg 环境相关），不是本次改动引入。

---

## 11. 故障排查

| 症状 | 先查 | 处理 |
| --- | --- | --- |
| 启动后无字 | 日志 `render: no ui_font…` | 字体应在 romfs；确认 NRO 是 0.2.0+。要覆盖就放 `sdcard:/switch/myswitch/ui_font*.ttf` |
| 连接页按 A 报"不像订阅" | 日志里的候选链接与 fetch 状态 | 换一个订阅地址；或确认页面里有 `data-clipboard-text` 配置链接 |
| 能进列表但点开为空 | `native: … categories` 是否为 0 | 该站 `class` 为空或需要 JAR/引擎（type 3/4，客户端会跳过） |
| 有详情但播放失败 | 日志 `player: 打开失败：…` | 片源需要 Referer/UA（已带）、或已失效；换线路/换集 |
| 播放卡顿 | 分辨率与码率 | 在核心侧降清晰度；本机模式换更小的源 |
| 核心模式连不上 | `core`/`token` 是否与服务端一致 | `switchcore` 启动打印的 `apiBaseUrl`/`token`；注意 `-bind 0.0.0.0` |
| 播放地址是 `[::]` 或 `127.0.0.1` | `internal/media` 的 `advertisedAddr` | 确认 `switchcore` 是用本仓库打过补丁的版本启动的 |
| CI 卡在 pacman 403 | — | 重跑 workflow；或本地 devkitPro 构建 |

---

## 12. 后续路线（按性价比）

1. **真机验收 → 性能调优**（帧队列/解码线程数/是否 720p 锁档）。
2. **字幕与弹幕**：核心有 `/api/v1/subtitle`、`/api/v1/danmaku` 与 WS，前端接即可。
3. **B站原生**：`WBI` 签名只有约百行，接口是公开 JSON，是"再搬一个模式进本机"里最划算的。
4. **本机模式的直链/本地文件**：设置页输入 URL 或浏览 `sdcard:` 目录，测试与自用都方便。
5. **封面 LRU**：现在的 64 槽只增不减。
6. **Android 路线真机联调**：switchroot Android + NextPlayer，验证 intent 回执与解码器回报。
7. **switchroot Linux 路线**：同一份 C 前端交叉编译 aarch64 + 本机 `switchcore`，彻底零外部机器（但需要刷 Linux）。

---

## 13. 变更与提交

- 当前工作区**未提交**（按项目约定：未经明确要求不 commit）。改动清单见 `git status`；新增目录 `switch/`、`cmd/switchcore/`、`docs/switch/`、`.github/workflows/switch-nro.yml`。
- 建议提交拆分（GitHub Flow，一分支一主题）：
  1. `feat(core): LAN bind, fixed token, standalone switchcore`
  2. `feat(switch): native NRO client with controller input`
  3. `feat(switch): built-in TVBox provider (runs without the core)`
  4. `feat(tv): hand playback to NextPlayer (VIEW intent)`
  5. `docs(switch): research, design, handover`
- 契约 fixtures 已随线协议再生成（`internal/core/testdata/contract_fixtures.json`），提交时一并带上。

---

## 附录 A：文件索引

```
switch/
  README.md                 使用与构建
  Makefile  Makefile.nro  build-nro.sh
  src/*.c|h                 见 §3.1
  third_party/              stb 头
  assets/                   两支字体
  test/
    mock_cms.py             模拟 TVBox 站 + 导航页 (/tv)
    sub.json                指向模拟站的订阅
    make-media.sh           生成 HLS 样本与封面
    api_test.c run.sh       核心模式端到端（19 项）
    ui_smoke.sh             核心模式界面截图
    native_smoke.sh         本机模式（无核心）端到端
    shim/switch.h           libnx 替身（类型检查用）
    screenshots/            home/feed/detail/play + native-*
docs/switch/
  PORTING-RESEARCH.md       调研报告
  PORT-DESIGN.md            移植设计
  NEXTPLAYER.md             NextPlayer 集成
  HANDOVER.md               本文
deliver/                    交付二进制（不含源码，已被 .gitignore 忽略）
```

## 附录 B：外部依赖版本（构建时）

| 组件 | 版本 |
| --- | --- |
| Go | 1.27.4（仓库要求 1.27.3+） |
| devkitPro 容器 | `devkitpro/devkita64:latest`（gcc 15.2.0 aarch64-none-elf） |
| switch portlibs | `switch-sdl2`、`switch-curl`、`switch-ffmpeg`、`switch-sdl2_image`（pkg-config 决定 libav 依赖链） |
| Android | Gradle 9.9.2 / AGP 9.5.3 / Kotlin 2.4.21 / compileSdk 37.2 / JDK 21 |
| 主机依赖 | SDL2 2.26.5、ffmpeg 5.1.9、libcurl 7.88.1 |
