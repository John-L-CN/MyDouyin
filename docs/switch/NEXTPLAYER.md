# 把 NextPlayer 接进 MyDouyin 的 Switch 方案

上游：[anilbeesetti/NextPlayer](https://github.com/anilbeesetti/nextplayer) —— Kotlin 写的 Android 原生播放器，
播放内核是 **AndroidX Media3 / ExoPlayer**，界面 Compose，**手机与 Android TV 都支持**，仓库里带
`PLAYER_API.md` 描述完整的 intent 契约。

## 1. 能接、不能接

| 路线 | 能否用 NextPlayer | 原因 |
| --- | --- | --- |
| **B. switchroot Android + MyDouyin TV APK** | ✅ 作为外部播放器 | 同在一个 Android 里，走 `ACTION_VIEW` intent；这正是本次落地的集成 |
| A. 原生 NRO（CFW Homebrew） | ❌ | NextPlayer 是 JVM/ART + Media3 应用，NRO 里没有 JVM、没有 MediaCodec，也无法链接一个 APK；NRO 用自带 ffmpeg 管线（功能对照见 §5） |
| C. switchroot Linux + C 前端 | ❌ | 同上；Linux 侧只能另起一个播放器进程（mpv 等） |

结论：**NextPlayer 是 Android 路线的播放引擎；NRO 路线保持自研播放器。** 两条路线共用同一个 Go 核心
（`cmd/switchcore`）与同一套 `/api/v1/play` 会话，所以"换播放器"不影响账号、进度、片源。

## 2. NextPlayer 的 intent 契约（`PLAYER_API.md` 摘要）

| 字段 | 值 |
| --- | --- |
| Action | `android.intent.action.VIEW` |
| 组件 | `dev.anilbeesetti.nextplayer` / `dev.anilbeesetti.nextplayer.feature.player.PlayerActivity` |
| Data | 媒体 `Uri` + 具体 MIME（`application/vnd.apple.mpegurl`、`application/dash+xml`、`video/mp4`…） |
| `title` | String，首条标题 |
| `position` | **Int，毫秒**；`0` 表示从头，负数忽略 |
| `headers` | `String[]`，名字/值**交替** |
| `subs` / `subs.name` / `subs.enable` | `Uri[]` 字幕与初始选中项 |
| `decode_mode` | Byte：`1` 硬解、`2` FFmpeg 软解（`4` 视为硬解别名） |
| `keys.dpad_up_down` | Int：`1` = 控件隐藏时上/下切条目 |
| `playback_speed` / `background` | NextPlayer 扩展：倍速 / 直接后台播放 |
| `return_result` | Boolean，配合 `startActivityForResult` 拿回执 |
| 回执 | `position`/`duration`（Int ms）、`decode_mode`（Byte）、`end_by`（String） |

## 3. 本仓库已实现的集成（Android TV 客户端）

| 文件 | 改动 |
| --- | --- |
| `tv/android/.../player/ExternalPlayer.kt`（新增） | intent 构造：MIME 推断、标题、续播位置、`headers`（来自 `PlaySession.headers`）、字幕三连、`decode_mode` 默认硬解（可切软解）、倍速（`playback_speed`，来自当前播放速度）、`video_zoom`、`keys.dpad_up_down=1`、`return_result`；未装 NextPlayer 时退化为隐式 VIEW 交给系统选择器；回执解析 `Result(positionMs, durationMs, decoder, endBy)` |
| `tv/android/.../player/PlayerScreens.kt` | 播放设置抽屉新增 **「外部播放」** 页：按钮文案随是否检测到 NextPlayer 变化，并说明会交接什么 |
| `tv/android/.../ui/DetailScreen.kt` | 详情页动作行新增 **「外部播放 ↗」**：与「播放」同一条 `PlayRequest`（含续播点），只是跳过本端播放器 |
| `tv/android/.../ui/AppViewModel.kt` | `playInExternalPlayer()`：暂停本端播放器 → 构造 intent → 交给 Activity 启动；`playInExternalPlayer(request)`：**不进本端播放器**，先 `POST /api/v1/play` 解出会话再交棒（详情页用）；`onExternalPlayerReturn()`：把回执位置记进进度；`externalPlayerLauncher` 由 Activity 注入 |
| `tv/android/.../player/PlaybackController.kt` | `adoptExternalPosition(ms)`：用外部播放器的位置回写 `/api/v1/play/progress`，并把下次续播对齐到它 |
| `tv/android/.../MainActivity.kt` | `registerForActivityResult(StartActivityForResult)` 接住回执，注入 launcher |
| `tv/android/app/src/main/AndroidManifest.xml` | `<queries>` 声明 `dev.anilbeesetti.nextplayer` 与两个 VIEW intent（包可见性，用于"装没装"判断） |

行为串联：

- **播放中交棒**：播放页 → 菜单/长按 OK 打开「播放设置」→「外部播放」→「用 Next Player 播放」→
  本端暂停 → 交地址、请求头、字幕、当前毫秒、倍速 → NextPlayer 播完/退出 → 回到 MyDouyin，
  按 `position` 回执写进度、提示实际解码器（硬解/软解）。
- **不进入本端播放器**：详情页动作行「外部播放 ↗」→ 先解析 `POST /api/v1/play`（沿用续播点）→
  直接把会话交给 NextPlayer；本端页面栈不动，回来仍停在详情。

## 4. Switch（switchroot Android）上的落地步骤

1. Switch 侧：CFW 环境装 **switchroot Android**（LineageOS for Switch），确认 Joy-Con/Pro 手柄配对。
2. 装两个 APK（可 `adb install -r`，或从 F-Droid/GitHub Releases 拿 NextPlayer）：
   - MyDouyin TV：`tv/android` 构建产物（`dev.margbug.mydouyin.tv`）；
   - NextPlayer：`dev.anilbeesetti.nextplayer`。
3. 核心：本机装 `switchcore`（或局域网的 NAS），Android 里把 MyDouyin 的核心地址指向它（同进程/局域网均可）。
4. 手柄：NextPlayer 的 TV 版按 D-pad 操作；本项目把 `keys.dpad_up_down=1` 传过去，控件隐藏时上/下直接切集
   （是否切集取决于会话里是否带队列，本版只交单条）。
5. 硬解可用性取决于 switchroot 镜像的 MediaCodec 实现；若 H.264 硬解缺席，可在播放设置里再点一次带
   `decode_mode=2` 的软解入口（当前实现默认硬解，软解入口是 `ExternalPlayer.intent(..., softwareDecode=true)`，
   需要时可在按钮上加长按切换）。

## 5. 与 NRO 播放器的能力对照

| 能力 | NRO（`switch/src/player.c`） | NextPlayer（Android 路线） |
| --- | --- | --- |
| HLS / DASH / 渐进式 | ffmpeg 全协议；DASH 由核心桥接为 HLS | Media3，协议覆盖更广（含 DRM 除外） |
| 硬解 | 无（软解，720p） | MediaCodec（是否可用看镜像） |
| 字幕 | 未接（会话已带字幕元数据） | WebVTT/SRT/ASS/TTML 全支持 |
| 弹幕/评论 | 未接 | 不提供（属于 MyDouyin 本体） |
| 请求头 | 通过 `avformat` 的 `AVDictionary` 传 | `headers` extra |
| 进度回写 | 每 10 s + 退出时 POST | 退出回执 → 由 MyDouyin 回写 |
| 手柄 | libnx 原生，逐屏映射 | Android TV D-pad |

## 6. 许可与分发

- NextPlayer 是 **GPL-3.0**。本集成**不链接、不修改、不打包**它的代码：只是发一个公开的 VIEW intent，
  和系统里任何播放器一样。分发 NextPlayer 的 APK 时按其许可证提供对应源码（其仓库即为源码）。
- MyDouyin（Apache-2.0）与 `switch/` 的 C 代码不受影响；两边通过 `/api/v1/play` 的 JSON 交互，没有衍生关系。

## 7. 验证状态

- `:app:compileDebugKotlin` 通过（Gradle 9.9.2 / AGP 9.5.3 / Kotlin 2.4.21，`compileSdk 37.2`，
  JDK 21 + Android SDK 37.2 由 Gradle 自动装齐）。首次编译暴露过一个真实错误：
  `AppViewModel` 的构造参数 `app` 在方法里不可见，已改成 `getApplication<Application>()`。
- intent 字段逐条对照上游 `PLAYER_API.md`；`PlaySession.headers`/`subtitles` 的结构见
  `tv/android/.../core/Models.kt`。
- 未在真机/模拟器上点过「用 Next Player 播放」，也没有装 NextPlayer 的 APK 做端到端联调：
  这一步需要 switchroot Android 或一台 Android TV 设备。
