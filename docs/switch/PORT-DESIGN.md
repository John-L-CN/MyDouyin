# MySwitch 移植设计（原生 NRO 主线）

目标平台：Nintendo Switch（CFW Homebrew，devkitA64 + libnx + SDL2 + ffmpeg + curl）。
核心后端：`cmd/switchcore`（同一个 Go 核心，独立进程，局域网可达）。
Android 路线与 NextPlayer 见 [NEXTPLAYER.md](NEXTPLAYER.md)；调研结论见
[PORTING-RESEARCH.md](PORTING-RESEARCH.md)。

---

## 1. 拓扑

```
┌──────────── Switch (NRO, C) ────────────┐        ┌──── NAS / PC / switchroot Linux ────┐
│ main.c      屏幕状态机 + 手柄输入模型    │        │ cmd/switchcore (Go)                 │
│ coreapi.c   /api/v1/* 的类型化客户端     │  HTTP  │  internal/core：七模式适配器         │
│ http.c      curl 工作线程 + 主线程回调   │ ─────► │  签名 a_bogus / X-Bogus（纯 Go）     │
│ player.c    ffmpeg 解码 + SDL 音频 + 同步│ ◄───── │  internal/media 代理（改写 m3u8）    │
│ render.c    GLES2 + 双字体图集 + YUV     │  媒体  │  /api/v1/image 封面（按 Accept 转 JPEG）│
│ input.c     libnx pad → 统一按键模型     │        └────────────────────────────────────┘
└─────────────────────────────────────────┘
```

两种部署：

- **远程核心（NRO 默认）**：Switch 只做界面与播放，核心跑在 NAS/PC。`switchcore -bind 0.0.0.0 -token <secret>`。
- **同机核心（switchroot Linux / 开发机）**：`switchcore -bind 127.0.0.1`，前端连本机，链路最短。

## 2. 为什么"前端重写、后端复用"

| 关注点 | 决定 | 依据 |
| --- | --- | --- |
| 协议/签名/登录 | 留在 Go 核心 | `internal/sign` 550 行纯 Go（a_bogus 的 50 个字段与掩码、SM3），在 C 里重写没有收益 |
| 七平台解析 | 留在 Go 核心 | `internal/dy|hg|bili|yt|rr|tvbox|tiktok` 共约 1.7 万行，且长期在变 |
| 界面 | 用 SDL2 + GLES2 重写 | MyGo 只有 Cocoa/Win32 后端 |
| 解码 | ffmpeg + SDL2 音频 | Switch 自制程序无 AVFoundation/MF/MediaCodec |
| 封面水印/HEIC | 交给核心 `/api/v1/image` | 客户端只要 `Accept: image/jpeg`，且能拿到带 token 的现成 URL |

## 2.1 本机模式：把"不用签名的那部分"搬进 NRO

Switch 上没有 Go 运行时，但**不是所有模式都需要 Go**：TVBox/MyTV 的 CMS 站是公开 HTTP JSON，
无签名、无账号。`switch/src/native.c` 就是这部分的原生实现，接口与 `coreapi.h` 一模一样，
所以界面层完全不知道数据来自订阅还是来自核心：

| 能力 | 本机模式 | 需要核心 |
| --- | --- | --- |
| 订阅解析（TVBox JSON / 站点数组，type 0/1） | ✅ | ✅ |
| 分类 → 列表 → 翻页 | ✅ | ✅ |
| 详情（简介/演员/年份/线路/剧集） | ✅ | ✅ |
| 播放（HLS/渐进式，带 Referer/UA） | ✅ 直连 | ✅ 经媒体代理（可改 m3u8、去广告、CENC 解密） |
| 搜索 | ✅ 单站 | ✅ 跨七平台 |
| 抖音/TikTok（a_bogus/X-Bogus）、B站（WBI）、YouTube（SABR）、红果（CENC） | ❌ | ✅ |

## 3. 模块图（`switch/src`，约 5.5k 行 C）

| 文件 | 职责 | 关键约束 |
| --- | --- | --- |
| `main.c` | 六个屏幕（连接/首页/信息流/详情/播放/搜索）、焦点、封面缓存（64 槽）、进度回写、**本机/核心两种来源的派发** | 所有 UI 只在主线程 |
| `native.c` | 本机模式：TVBox 订阅 → CMS JSON（class/list/vod_play_url）→ 与核心同形的 feed/detail/play | 只支持无签名站点；`$$$`/`#`/`$` 分隔用 `strstr` 手切（`strtok` 会把 `$` 也当分隔符） |
| `coreapi.c` | `models.go` 的 C 镜像：`ms_mode/ms_card/ms_shelf/ms_feed/ms_detail/ms_play`；回调在主线程拿到解析结果并接管所有权 | 错误字符串必须复制（job 结束后释放） |
| `http.c` | 单工作线程 + FIFO + 完成队列；`http_poll()` 在主线程跑回调；token 自动附加 | 30 s 超时、8 s 连接超时、`CURLOPT_NOSIGNAL` |
| `player.c` | `avformat` 打开 HLS/DASH(桥接为 HLS)/progressive → 视频帧队列（10 帧）+ 音频环形缓冲（3 s）→ SDL 音频设备；音频时钟做主时钟 | 解码线程只碰队列，主线程只上传纹理 |
| `render.c` | **SDL_Renderer**（Switch 上走 SDL 的 OpenGL ES 后端；devkitPro 的 portlibs 不导出全部 GL 入口，裸 GLES2 链接会缺 `glCreateShader`），`stb_truetype` 动态图集（2048²，按需烘焙 40 px）、像素坐标正交投影、`stb_truetype` 动态图集（2048²，按需烘焙 40 px）、`stb_image` 封面、I420 三纹理 YUV 着色、F12 截图 | 桌面端不写 `precision`，GLES 端写 |
| `input.c` | libnx `padGetButtons`（Switch）/ SDL GameController + 键盘（主机）；摇杆 0.35 死区并合成为方向键；方向键 380 ms 延迟 + 90 ms 重复 | 唯一输入源，屏幕只读 `ms_input` |
| `json.c` | 递归下降解析 + 可增长缓冲（`\uXXXX`→UTF-8，含代理对） | 深度上限 64，8 MB 上限读文件 |
| `store.c` | `config.json`（core/token/lastMode/volume/seekStep） | 数据目录：Switch `sdmc:/switch/myswitch`，主机 `$MYSWITCH_HOME` 或 `./.myswitch` |

第三方：`third_party/stb_{truetype,image,image_write}.h`（公有领域/ MIT），字体 `assets/ui_font.ttf`（DejaVu Sans，拉丁）
与 `assets/ui_font_cjk.ttf`（Droid Sans Fallback，中日韩）——Droid 那支**没有拉丁**，所以必须双字体。

## 4. 线程与同步

```
主线程：输入 → 状态机 → 绘制 → http_poll() 取结果 → 播放器 tick/render
HTTP 工作线程：curl_easy_perform → 入完成队列
解码线程：av_read_frame → 送解码 → 视频帧入队列 / 音频转 S16 立体声 48k 入环形 → 满了等待
SDL 音频回调：从环形取样本（持锁），音量按 0..100 缩放
```

A/V 同步：以"已消费音频字节数 / 176400 B/s + 基准 PTS"为音频时钟；取 `pts ≤ clock + 80 ms` 的最新帧，
丢弃更旧的帧；无音频流时退回单调时间。队列满即丢最旧帧，不阻塞解码。

## 5. 手柄映射（Switch 与主机一致）

| 逻辑键 | Switch | 主机调试 | 作用 |
| --- | --- | --- | --- |
| 上/下/左/右 | 方向键或左摇杆 | 方向键 / WASD | 移动焦点；播放中左右 = ±5 s |
| OK | A | Enter / Space | 打开条目；播放中暂停/继续 |
| BACK | B | Esc / Backspace | 返回；播放中退出播放 |
| X | X | Z | 信息流刷新；播放中音量 −；连接页改地址 |
| Y | Y | C | 搜索；播放中音量 +；连接页改令牌 |
| L / R | L / R | `[` / `]` | 信息流切频道；详情切线路；首页切模式 |
| ZL / ZR | ZL / ZR | `,` / `.` | 播放中 −/+`seekStep`（默认 10 s） |
| + | Plus | P / Tab | 首页进设置；播放中退出到首页 |
| 退出 | Home | Ctrl+Q | 结束进程 |

重复：方向键 380 ms 后 90 ms/次；摇杆直接合成方向，等同方向键。

## 6. 性能预算（未在真机实测，给出降级路径）

- 软解 720p30 H.264：4×A57@1.0 GHz 可行，建议核心侧优先选 540p/720p；1080p 需要更高档 CPU 预算。
- 帧队列 10 帧 ≈ 10×(1280×720×1.5) ≈ 13.8 MB；音频环形 3 s ≈ 528 KB；字体图集 4 MB（GL_ALPHA 2048²）；
  封面纹理 64 槽按需分配，超出后按 URL 复用不释放（MVP 取舍，后续可加 LRU 回收）。
- 每帧一次 `glBufferData` + 一次纹理上传（视频）；文字按需烘焙，命中缓存后不做 CPU 工作。

## 7. 网络与安全

- 核心只应在**局域网**：NRO 关闭了 TLS 证书校验（devkitPro curl 不一定带 CA）；`switchcore` 默认 `-bind 0.0.0.0`
  但要求 `-token`（留空则随机并在启动信息里打印）。
- 媒体代理：`SetLocalProxyListen(":0")` 后，`advertisedAddr` 会把 `[::]:port` 换成默认路由网卡 IP，
  m3u8 重写用请求 Host，双端都拨得通（集成测试断言 `streamUrl` 是 `http://192.168.x.x:…`）。
- token 走 `?token=`，与仓库原有约定一致；`Authorization: Bearer` 也支持。

## 8. 测试策略（本仓库内可重复）

1. **契约**：`go test -short ./internal/core`（含 `TestContractFixturesInSync`，已把新字段写进 fixtures）。
2. **端到端 API**：`switch/test/run.sh` 起真核心 + mock TVBox 站（`test/mock_cms.py`）+ HLS 样本，
   由 `switch/test/api_test.c` 用**客户端自己的 C 代码**走 health→modes→channels→feed→detail→play→
   取播放列表→取首个 TS 分片→进度→历史→封面，19 项断言。
3. **界面冒烟**：`switch/test/ui_smoke.sh` 在 Xvfb 里跑主机版，键盘驱动到播放页，逐屏 F12 截图
   （`switch/test/screenshots/*.png`）。
4. **交叉编译**：`make -C switch nro`（devkitPro 容器或 CI，见 `.github/workflows/switch-nro.yml`）。

## 9. 需要 Switch 真机确认的点

- devkitPro 的 `switch-ffmpeg` 是否带网络协议（`http`/`tcp`）与 H.264/AAC 解码器；
- `switch-curl` 的 TLS 能力（决定能否直连 HTTPS 核心，虽然本设计不需要）；
- 底座 1080p 输出下的 GLES 窗口尺寸（本版按 1280×720 逻辑坐标，超出部分由 SDL/libnx 缩放）；
- 手柄的 `HidNpadButton_Home` 是否可读（部分固件屏蔽）——退化为 `+` 长按退出候选。
