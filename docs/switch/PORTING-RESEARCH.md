# 把 MyDouyin 移植到 Nintendo Switch —— 调研报告

对象：`margbug01/MyDouyin` v0.2.90（Apache-2.0，Go 1.27.3），以及 Switch 端的两种落地形态。
本文只讲探明的事实与取舍，设计细节见 [PORT-DESIGN.md](PORT-DESIGN.md)，构建与按键见
[`switch/README.md`](../../switch/README.md)，NextPlayer 集成见 [NEXTPLAYER.md](NEXTPLAYER.md)。

---

## 1. 项目实际是什么

| 维度 | 事实 |
| --- | --- |
| 形态 | 七合一视频客户端：抖音 / 红果短剧 / TikTok / B 站 / YouTube / 人人视频 / TVBox（MyTV） |
| 桌面端 | macOS 13+（arm64/x86_64）、Windows 10/11 x64；Go + **MyGo**（`egoist/mygo`）直接绘制的原生窗口，不用 Electron |
| 移动/TV 端 | Android / Android TV，Kotlin + Compose + Media3（ExoPlayer） |
| 规模 | Go 518 个文件约 **23.8 万行**；Kotlin 39 个文件约 **9.1 千行** |
| 许可 | Apache-2.0（自带 GPLv3 之外的第三方声明由下游自行核对） |

包体量与职责（Go 侧）：

| 包 | 文件/行数 | 职责 | 能否跨到 Switch |
| --- | --- | --- | --- |
| `internal/app` | 179 / 113k | 桌面 UI、页面栈、各模式界面 | ✗ 绑定 MyGo 的 macOS/Windows 原生后端（160 处引用） |
| `internal/media` | 97 / 39.7k | 解码/托管：AVFoundation（darwin）、Media Foundation（Windows）、GStreamer（Linux 仅占位）、纯 Go FLV/HLS/CENC、DASH→HLS 桥、媒体代理 | 部分：**代理与协议解析是纯 Go**，可继续在核心侧用；解码后端不可移植 |
| `internal/core` | 35 / 13k | **无头核心**：127.0.0.1 上的 HTTP/JSON + WS API、七模式适配器、媒介代理、伴侣配对、手机遥控页 | ✓ 纯 Go，任何 Go 目标平台都能跑 |
| `internal/dy`/`hg`/`bili`/`yt`/`rr`/`tvbox`/`tiktok` | 约 1.7 万行 | 各平台抓取与解析 | ✓（同上） |
| `internal/sign` | 5 / 550 | 抖音 `a_bogus`、TikTok `X-Bogus`、SM3 | ✓ 纯 Go；**这是"必须留在 Go 侧"的关键资产** |
| `tv/android` | 39 / 9.1k | Compose TV 界面 + `cmd/tvcore` 编译成的 `libmydouyin_core.so`（JNI） | 仅 Android |

关键结论：**核心与界面是分层的**。`internal/core` 的注释写得很清楚——它是"Android TV 应用的无头核心：
七种模式的纯 Go 客户端，藏在 127.0.0.1 上的认证 HTTP/WebSocket API 之后"。这层 HTTP 接口就是移植的接缝。

核心暴露的线协议（节选，`internal/core/server.go`）：

```
GET  /api/v1/health
GET  /api/v1/modes
GET  /api/v1/modes/{mode}/channels
GET  /api/v1/modes/{mode}/feed?channel=&cursor=&filter=
GET  /api/v1/modes/{mode}/detail?id=&extra=
GET  /api/v1/modes/{mode}/comments?id=
GET  /api/v1/search?q=&mode=
POST /api/v1/play            {source,id,routeId,episodeIndex,quality}
POST /api/v1/play/progress   {source,id,episodeIndex,positionSec,durationSec,card}
POST /api/v1/play/interact
GET  /api/v1/hub/history
GET  /api/v1/image?url=      （封面，按 Accept 协商，可要求 JPEG）
GET  /api/v1/events          （WS）
```

认证：`?token=` 或 `Authorization: Bearer`（`core.authorized`），token 32 字节十六进制。

## 2. 为什么不能"直接编译一个 .nro"

- Go **没有 devkitA64 / libnx 目标**：`GOOS` 里没有 switch，官方支持矩阵止步于 linux/arm64（`switchroot`
  Ubuntu 用得上）与 wasm。裸机 newlib 上没有 Go runtime、没有 goroutine 调度、没有 netpoller。
- 桌面 UI 的 MyGo 后端**只实现了 Cocoa 与 Win32**（`layer_darwin.go` / `layer_windows.go`，
  `layer_linux.go` 直接返回"Linux 上不可用"），所以连 Linux 桌面都拼不出完整界面。
- 解码同样绑平台：`internal/media` 的硬解入口是 AVFoundation / Media Foundation；Switch 自制程序里
  没有这两者，也没有可用 MediaCodec。

因此任何"原生 Switch 程序"都必须自带一套 C/C++ 前端与解码管线（我们做的就是这个），
而 a_bogus / X-Bogus 签名、七平台的抓取解析继续留在 Go 核心侧跑。

## 3. 三条可行路线

| | A. 原生 NRO + 局域网核心（本项目主线） | B. switchroot Android + 现有 TV APK | C. switchroot Linux + 核心 + 同一套 C 前端 |
| --- | --- | --- | --- |
| 启动方式 | 破解系统 Homebrew 菜单直接进 | 进 Android 系统（LineageOS for Switch） | 进 Linux 系统（Ubuntu L4T 等） |
| 前端 | **新写的 C（SDL2 + GLES2）**，本仓库 `switch/` | 现成 Kotlin/Compose TV 版 | 同一套 C，交叉编译到 aarch64 |
| 核心 | 跑在 NAS/PC 上的 `cmd/switchcore`（局域网） | 同 APK 内 `libmydouyin_core.so` | 同机 `switchcore`（127.0.0.1） |
| 解码 | ffmpeg 软解（SIMD/NEON），H.264 720p 可行，1080p 需降档 | Media3/ExoPlayer → MediaCodec（switchroot 的硬解可用性取决于镜像） | 同 A |
| 手柄 | libnx `padGetButtons`，原生 | Android 输入栈（Joy-Con/Pro 作为 HID） | SDL GameController（evdev） |
| 签名/登录 | 都由核心做，NRO 不碰 | 同 | 同 |
| 工作量 | 大（本次已落地 MVP） | **极小**（装 APK + 联调） | 中（核心与前端都要 arm64 构建） |
| 风险 | Switch 硬件解码不可用、软解性能 | 需刷 Android，耗电与体验偏离主机形态 | 需刷 Linux，无硬解 |

本项目选择了 **A 为主线、B 为"最快能用"的并行路线、C 为副产品**（同一份 C 源码即可构建），
并把 NextPlayer 作为 Android 路线上的播放器后端（[NEXTPLAYER.md](NEXTPLAYER.md)）。

## 4. 核心侧改了什么（尽量小）

为了让"核心跑在另一台机器、Switch 只做播放器"成立，`internal/core` 与 `internal/media` 共加了三处：

| 位置 | 改动 | 理由 |
| --- | --- | --- |
| `core.Config` | 新增 `bindAddr`、`token` | 默认仍是 `127.0.0.1` + 每次随机 token（Android 应用内），局域网部署才填 |
| `core.listen` | 监听地址可变；`0.0.0.0` 时对外宣告默认路由网卡的地址 | `http://0.0.0.0:port` 客户端拨不通 |
| `internal/media` | `SetLocalProxyListen`；`advertisedAddr` 把 `[::]:port` 换成局域网 IP | 播放地址与 m3u8 里的分片地址必须能被另一台机器拨到 |
| `cmd/switchcore`（新增） | 独立核心进程：`-bind/-port/-token/-data/-info`，打印并落盘 `core.json` | NRO 没有 Go runtime，核心必须单独跑 |

`go test -short ./internal/core` 仍通过（`testdata/contract_fixtures.json` 已随线协议再生成）；
`TestContractFixturesInSync` 因此多出 `bindAddr`/`token` 两个字段，Kotlin 侧 `Models.kt` 未消费它们，不影响。

## 5. 不可回避的限制

1. **Switch 自制程序没有硬件解码器**：H.264/H.265 只能软解。720p/30 在 4×A57@1.0 GHz 上属于"能看"，
   1080p 建议在核心侧选低档清晰度（`/play` 的 `quality`）。
2. **TLS**：devkitPro 的 curl 是否带 CA 与 TLS 取决于发行包；本移植按"核心是局域网 HTTP"设计，
   NRO 内关闭了证书校验，因此不要把核心暴露到公网。
3. **NRO 不能登录扫码**：登录留在核心侧（`/api/v1/auth/*`，二维码/导入），NRO 只消费已登录状态。
4. **直播弹幕/评论**：核心有 `/api/v1/danmaku`、WS，本次 MVP 未接入（播放与进度优先）。
5. **Go 侧的平台测试**：`internal/media` 有若干依赖本机 ffmpeg/声卡/套接字的测试，在无显示的 NAS 上本就
   会失败（`TestExposeProxyDASHPlaysWithBothTracksInFFmpeg` 等），与本次移植改动无关。

## 6. 结论

- 这个项目的移植成本**不在协议**，在"界面 + 解码"两件事上；协议与签名已经在无头核心里做完了，
  而且核心的 HTTP 边界是干净的、被契约测试与 Kotlin 契约测试双向锁定的。
- 原生 NRO 路线成立，且已经在主机侧验证到端到端：核心 → feed/detail/play → 媒体代理 → ffmpeg 解码 → GLES 上屏、
  手柄输入模型 → 进度回写。
- Android 路线是"一周内能用"的兜底，且 NextPlayer 的 MX 兼容 intent 契约让它天然可以当外部播放器。
