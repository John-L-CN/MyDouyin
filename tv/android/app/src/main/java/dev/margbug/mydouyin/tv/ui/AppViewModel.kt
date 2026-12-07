package dev.margbug.mydouyin.tv.ui

import android.app.Application
import android.content.Context
import android.content.ComponentCallbacks2
import android.net.wifi.WifiManager
import android.os.Build
import android.os.SystemClock
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import coil3.ImageLoader
import dev.margbug.mydouyin.tv.core.AuthStatus
import dev.margbug.mydouyin.tv.core.ChannelKind
import dev.margbug.mydouyin.tv.core.ChannelTab
import dev.margbug.mydouyin.tv.core.Comment
import dev.margbug.mydouyin.tv.core.CompanionPeer
import dev.margbug.mydouyin.tv.core.CompanionStatus
import dev.margbug.mydouyin.tv.core.CoreClient
import dev.margbug.mydouyin.tv.core.CoreEvent
import dev.margbug.mydouyin.tv.core.CoreException
import dev.margbug.mydouyin.tv.core.CoreRuntime
import dev.margbug.mydouyin.tv.core.CoreStart
import dev.margbug.mydouyin.tv.core.Detail
import dev.margbug.mydouyin.tv.core.DiskEntry
import dev.margbug.mydouyin.tv.core.ErrorAction
import dev.margbug.mydouyin.tv.core.ErrorDetail
import dev.margbug.mydouyin.tv.core.FeedPage
import dev.margbug.mydouyin.tv.core.InteractAction
import dev.margbug.mydouyin.tv.core.InteractRequest
import dev.margbug.mydouyin.tv.core.LiveGroup
import dev.margbug.mydouyin.tv.core.MediaCard
import dev.margbug.mydouyin.tv.core.Mode
import dev.margbug.mydouyin.tv.core.ModeInfo
import dev.margbug.mydouyin.tv.core.NativeCrash
import dev.margbug.mydouyin.tv.core.NativeReverseBridge
import dev.margbug.mydouyin.tv.core.PairRequest
import dev.margbug.mydouyin.tv.core.PlayRequest
import dev.margbug.mydouyin.tv.core.PlaySession
import dev.margbug.mydouyin.tv.core.QrStart
import dev.margbug.mydouyin.tv.core.SearchResponse
import dev.margbug.mydouyin.tv.core.SuggestResponse
import dev.margbug.mydouyin.tv.core.ToastLevel
import dev.margbug.mydouyin.tv.core.TvSettings
import dev.margbug.mydouyin.tv.core.TvboxSources
import dev.margbug.mydouyin.tv.core.WebLoginSite
import dev.margbug.mydouyin.tv.core.episodeIndex
import dev.margbug.mydouyin.tv.image.CoverImages
import dev.margbug.mydouyin.tv.player.ExternalPlayer
import dev.margbug.mydouyin.tv.player.PlaybackController
import dev.margbug.mydouyin.tv.remote.Effect
import dev.margbug.mydouyin.tv.remote.KeyInput
import dev.margbug.mydouyin.tv.remote.KeyPhase
import dev.margbug.mydouyin.tv.remote.RemoteKey
import dev.margbug.mydouyin.tv.remote.ModalKind
import dev.margbug.mydouyin.tv.remote.OpenAction
import dev.margbug.mydouyin.tv.remote.RemoteMachine
import dev.margbug.mydouyin.tv.remote.RemoteState
import dev.margbug.mydouyin.tv.remote.Transition
import dev.margbug.mydouyin.tv.remote.UiIntent
import dev.margbug.mydouyin.tv.remote.openActionFor
import java.io.File
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.launch
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put

/** A value fetched from the core. */
sealed interface Load<out T> {
    data object Loading : Load<Nothing>
    data class Ready<T>(val value: T) : Load<T>
    data class Failed(val error: ErrorDetail) : Load<Nothing>
}

val <T> Load<T>.valueOrNull: T? get() = (this as? Load.Ready)?.value

sealed interface CoreUi {
    data object Starting : CoreUi
    data object Ready : CoreUi
    data class Missing(val reason: String) : CoreUi
    data class Failed(val message: String) : CoreUi
    /** The last start killed the process (#224); [report] is CoreRuntime.previousCrash's. */
    data class Crashed(val report: String) : CoreUi
}

/** Content panes reachable from the rail; a channel's own kind decides how [FEED] renders. */
enum class Page { FEED, SEARCH, HISTORY, SETTINGS, COMPANION }

data class FeedState(
    val load: Load<FeedPage> = Load.Loading,
    val filter: Map<String, String> = emptyMap(),
    val loadingMore: Boolean = false,
)

data class DetailUi(val card: MediaCard, val load: Load<Detail> = Load.Loading, val routeId: String = "", val group: Int = 0)

private fun MediaCard.reservationOnly() = extra["reservationOnly"] == JsonPrimitive(true)

/** The feed being watched. Its queue grows as more cards load. */
data class PlaybackQueue(val cards: List<MediaCard>, val index: Int, val feedKey: String?) {
    val current: MediaCard get() = cards[index]

    fun step(delta: Int): PlaybackQueue? = (index + delta).takeIf { it in cards.indices }?.let { copy(index = it) }

    fun append(items: List<MediaCard>): PlaybackQueue {
        val action = openActionFor(current)
        val playable = items.filter { !it.reservationOnly() && (action != OpenAction.LONG_PLAYER || openActionFor(it) == action) }
        return copy(cards = cards + playable)
    }
}

/** Live channels the player can step through with CH+/CH- or the channel list. */
data class LiveList(val groups: List<Pair<String, List<MediaCard>>>, val index: Int) {
    val flat: List<MediaCard> get() = groups.flatMap { it.second }
}

enum class KeyboardLayout { T9, LETTERS }

/**
 * The search box and its remote keyboard. Both layouts type real characters into [text]; on T9 a
 * lettered key first opens [picking], its letters and digit to choose from (#305).
 */
data class SearchUi(
    val text: String = "",
    val layout: KeyboardLayout = KeyboardLayout.T9,
    val picking: String? = null,
    val suggest: SuggestResponse = SuggestResponse(),
    val submission: SearchSubmission? = null,
) {
    fun press(key: String): SearchUi =
        if (layout == KeyboardLayout.T9 && T9.options(key).isNotEmpty()) copy(picking = key) else copy(text = text + key, picking = null)

    fun pick(char: String) = copy(text = text + char, picking = null)
    fun cancelPick() = copy(picking = null)
    fun backspace() = copy(text = text.dropLast(1), picking = null)
    fun withText(value: String) = copy(text = value, picking = null)

    /** Switching layouts keeps what was typed: both type the same characters. */
    fun toggleLayout() = copy(layout = if (layout == KeyboardLayout.T9) KeyboardLayout.LETTERS else KeyboardLayout.T9, picking = null)

    /** The core answers a typed query without hot words; keep the last ones for [candidates]. */
    fun withSuggest(r: SuggestResponse) = copy(suggest = if (r.hot.isEmpty()) r.copy(hot = suggest.hot) else r)

    /** Words offered next to the keyboard: the source's suggestions, then recent and hot words matching [text]. */
    fun candidates(): List<String> =
        (suggest.suggestions + (suggest.recent + suggest.hot).filter { T9.matches(text, it) }).distinct()
}

data class SearchSubmission(
    val query: String,
    val mode: Mode?,
    val load: Load<SearchResponse> = Load.Loading,
)

data class LoginUi(val mode: Mode, val start: Load<QrStart> = Load.Loading, val message: String = "", val retry: Boolean = false)

internal data class WebLoginUi(val site: WebLoginSite, val importing: Boolean = false, val error: String = "")

data class PairUi(val peer: CompanionPeer, val code: String = "", val busy: Boolean = false, val error: String = "")

data class ToastUi(val message: String, val level: ToastLevel, val id: Long)

data class DiskUi(val sourceId: String, val sourceName: String, val path: List<String> = listOf("/"), val entries: Load<List<DiskEntry>> = Load.Loading)

/** A phone can open the remote's QR code only when it names the TV's LAN address, not loopback (#306). */
internal fun phoneCanReach(remoteWebUrl: String): Boolean {
    val host = remoteWebUrl.substringAfter("://", "").substringBefore('/').substringBeforeLast(':')
    return host.isNotEmpty() && host != "127.0.0.1" && host != "localhost"
}

/** Error code of MyTV calls made before any subscription is added (HTTP 409). */
const val NEED_SOURCE = "need_source"

/** [AppViewModel.restoreFocusKey] value asking the page's first card to take focus once it exists. */
const val FOCUS_FIRST = "\u0000first"

internal fun startupMode(lastModeId: String?, defaultMode: Mode, modes: List<ModeInfo>): Mode {
    val available = modes.map { it.id }
    return Mode.fromId(lastModeId.orEmpty())?.takeIf { it in available }
        ?: defaultMode.takeIf { it in available }
        ?: Mode.TVBOX
}

class AppViewModel(app: Application) : AndroidViewModel(app) {
    var core by mutableStateOf<CoreUi>(CoreUi.Starting)
        private set
    var client: CoreClient? = null
        private set
    var imageLoader by mutableStateOf<ImageLoader?>(null)
        private set
    var remoteWebUrl by mutableStateOf("")
        private set
    private var bridge: NativeReverseBridge? = null

    // --- remote control ---
    var remote by mutableStateOf<RemoteState>(RemoteState.BrowseRail)
        private set
    private val _focus = MutableSharedFlow<Effect>(extraBufferCapacity = 8)
    /** [Effect.FocusRail] / [Effect.FocusContent] for the composition to act on. */
    val focusEffects: SharedFlow<Effect> = _focus
    private val _injectKeys = MutableSharedFlow<String>(extraBufferCapacity = 8)
    /** Phone-remote keys (`remote.key`) the activity replays as real key events. */
    val injectKeys: SharedFlow<String> = _injectKeys
    private val _exit = MutableSharedFlow<Unit>(extraBufferCapacity = 1)
    val exitRequests: SharedFlow<Unit> = _exit
    private var lastBackAt = 0L

    // --- browsing ---
    private val modePreferences = app.getSharedPreferences("browsing", Context.MODE_PRIVATE)
    private var channelsJob: Job? = null

    var modes by mutableStateOf(Mode.entries.map { ModeInfo(it) })
        private set
    var mode by mutableStateOf(Mode.TVBOX)
        private set
    var channels by mutableStateOf<Load<List<ChannelTab>>>(Load.Loading)
        private set
    var channelId by mutableStateOf<String?>(null)
        private set
    var page by mutableStateOf(Page.FEED)
        private set
    val feeds = mutableStateMapOf<String, FeedState>()
    var hero by mutableStateOf<MediaCard?>(null)
        private set
    private var heroJob: Job? = null
    /**
     * Key of the card to refocus when it is composed again ([FOCUS_FIRST]: the first card of the
     * page, for a page that is still loading). Cleared by the card that takes focus or by any key.
     */
    var restoreFocusKey by mutableStateOf<String?>(null)
    var detail by mutableStateOf<DetailUi?>(null)
        private set

    // --- playback ---
    var settings by mutableStateOf(TvSettings())
        private set
    val playback = PlaybackController(app, viewModelScope, { client }, { settings }, ::onPlaybackEnded)

    /**
     * 外部播放器（Next Player）的入口与回执：Activity 需要它来注册 activity
     * result，所以 ViewModel 只持有回调，由 MainActivity 在 onCreate 里接上。
     */
    var externalPlayerLauncher: ((android.content.Intent) -> Unit)? = null
    var lastExternalResult by mutableStateOf<ExternalPlayer.Result?>(null)
        private set

    /** 把当前流交给 Next Player（没装就交给系统选择器），本端暂停并保留进度。 */
    fun playInExternalPlayer() {
        val s = playback.session
        if (s == null || s.streamUrl.isBlank()) {
            showToast("还没有可播放的流地址", ToastLevel.WARN)
            return
        }
        val launch = externalPlayerLauncher
        if (launch == null) {
            showToast("这个构建没有接外部播放器入口", ToastLevel.WARN)
            return
        }
        val context = getApplication<android.app.Application>()
        playback.playWhenReady(false)
        launch(ExternalPlayer.intent(context, s, playback.positionMs(), speed = playback.speed))
        showToast(
            if (ExternalPlayer.installed(context)) "已交给 Next Player 播放" else "选择外部播放器打开",
        )
    }

    /**
     * 不进本端播放器，直接解出会话交给外部播放器：详情页、卡片都能用。
     * 解析失败照原样报错；本端 playback 不动，所以回来仍在原来那一页。
     */
    fun playInExternalPlayer(request: PlayRequest, startAtSec: Int? = null) {
        val c = client ?: return
        val launch = externalPlayerLauncher
        if (launch == null) {
            showToast("这个构建没有接外部播放器入口", ToastLevel.WARN)
            return
        }
        resolveJob?.cancel()
        resolveJob = viewModelScope.launch {
            showToast("正在解析播放地址…")
            val ctx = getApplication<android.app.Application>()
            runCatching { c.play(request) }
                .onSuccess { session ->
                    val startMs = ((startAtSec ?: session.resumePositionSec).coerceAtLeast(0)) * 1000L
                    launch(
                        ExternalPlayer.intent(
                            ctx,
                            session,
                            startMs,
                            speed = playback.speed,
                        ),
                    )
                    showToast(
                        if (ExternalPlayer.installed(ctx)) "已交给 Next Player 播放"
                        else "选择外部播放器打开",
                    )
                }
                .onFailure { showError(it) }
        }
    }

    /** 详情页的「外部播放」：与播放按钮同一条请求，只是不走本端播放器。 */
    fun playFromDetailExternally(episodeIndex: Int, resume: Boolean) {
        val d = detail ?: return
        val det = d.load.valueOrNull ?: return
        val route = det.routes.firstOrNull { it.id == d.routeId } ?: det.routes.firstOrNull()
        val ep = route?.episodes?.firstOrNull { it.index == episodeIndex }
        val card = det.card ?: d.card
        playOrigin = card
        val req = PlayRequest(
            card.source,
            card.id,
            routeId = route?.id.orEmpty(),
            episodeIndex = episodeIndex,
            episodeId = ep?.id.orEmpty(),
            extra = card.extra,
        )
        playInExternalPlayer(req, if (resume) det.resumePositionSec else 0)
    }

    /** MainActivity 收到 activity result 后回传：位置记进进度，续播从这里开始。 */
    fun onExternalPlayerReturn(result: ExternalPlayer.Result?) {
        lastExternalResult = result
        playback.adoptExternalPosition(result?.positionMs)
        result?.decoder?.let { showToast("外部播放器解码：$it") }
    }
    var playbackQueue by mutableStateOf<PlaybackQueue?>(null)
        private set
    var liveList by mutableStateOf<LiveList?>(null)
        private set
    private var resolveJob: Job? = null
    private val prefetched = HashMap<String, PlaySession>()
    var comments by mutableStateOf<Load<List<Comment>>?>(null)
        private set

    // --- other panes ---
    var search by mutableStateOf(SearchUi())
        private set
    var history by mutableStateOf<Load<List<MediaCard>>>(Load.Loading)
        private set
    var auth by mutableStateOf(AuthStatus())
        private set
    var login by mutableStateOf<LoginUi?>(null)
        private set
    private var loginJob: Job? = null
    internal var webLogin by mutableStateOf<WebLoginUi?>(null)
        private set
    var companion by mutableStateOf(CompanionStatus())
        private set
    var peers by mutableStateOf<Load<List<CompanionPeer>>?>(null)
        private set
    var pairing by mutableStateOf<PairUi?>(null)
        private set
    var sources by mutableStateOf<Load<TvboxSources>>(Load.Loading)
        private set
    var disk by mutableStateOf<DiskUi?>(null)
        private set
    var liveGroups by mutableStateOf<Load<List<LiveGroup>>>(Load.Loading)
        private set
    var toast by mutableStateOf<ToastUi?>(null)
        private set

    init {
        val app = getApplication<Application>()
        // Starting again would only crash again: show why, and start on 重试.
        val dataDir = CoreRuntime.dataDir(app)
        val device = CoreRuntime.deviceLine(app)
        val crash = CoreRuntime.previousCrash(dataDir, device, nativeLines = null)
        if (crash == null) {
            startCore()
        } else {
            core = CoreUi.Crashed(crash)
            viewModelScope.launch {
                val native = NativeCrash.readCrashBuffer()
                if (core is CoreUi.Crashed) CoreRuntime.previousCrash(dataDir, device, native)?.let { core = CoreUi.Crashed(it) }
            }
        }
    }

    fun startCore() {
        core = CoreUi.Starting
        viewModelScope.launch {
            val app = getApplication<Application>()
            when (val r = CoreRuntime.start(app, NativeReverseBridge.currentProxy(app))) {
                is CoreStart.LibraryMissing -> core = CoreUi.Missing(r.reason)
                is CoreStart.Failed -> core = CoreUi.Failed(r.message)
                is CoreStart.Ready -> {
                    val c = CoreClient(r.endpoint)
                    client = c
                    imageLoader = CoverImages.loader(app, c)
                    remoteWebUrl = r.endpoint.remoteWebUrl
                    bridge = NativeReverseBridge(app, c, viewModelScope).also { it.start() }
                    core = CoreUi.Ready
                    launch { c.events(onConnected = { viewModelScope.launch { refreshCompanion() } }).collect(::onEvent) }
                    settings = runCatching { c.settings() }.getOrDefault(TvSettings())
                    loadModes()
                    val lastModeId = modePreferences.all["lastMode"] as? String
                    selectMode(startupMode(lastModeId, settings.defaultMode, modes))
                    refreshHistory()
                    launch { refreshCompanion() }
                    refreshRemoteUrl()
                }
            }
        }
    }

    fun coverUrl(card: MediaCard): String {
        val c = client ?: return card.cover
        return if (card.cover.isBlank()) "" else c.imageUrl(card.cover, card.source)
    }

    // ---------------------------------------------------------------- remote control

    var playerInputTick by mutableIntStateOf(0)
        private set

    fun showPlayerChrome() {
        playerInputTick++
    }

    /** Feeds one key into the state machine; false hands it to Compose focus. */
    fun onKey(input: KeyInput): Boolean {
        if (restoreFocusKey == FOCUS_FIRST) restoreFocusKey = null
        if (input.key == RemoteKey.BACK && input.phase == KeyPhase.DOWN && remote == RemoteState.BrowseContent && backInsidePage()) return true
        if (remote is RemoteState.LongPlayer || remote is RemoteState.ShortFeed) showPlayerChrome()
        return apply(RemoteMachine.onKey(remote, input))
    }

    /** Back inside a pane with its own depth (disk folders, the pairing pad, the T9 letter picker) steps back there first. */
    private fun backInsidePage(): Boolean = when {
        page == Page.COMPANION && pairing != null -> { cancelPairing(); true }
        page == Page.SEARCH && search.picking != null -> { cancelPick(); true }
        page == Page.FEED && currentChannel()?.kind == ChannelKind.DISK && disk != null -> diskUp()
        else -> false
    }

    /** Number keys on remotes that have them: the pairing code, else the T9 keyboard. */
    fun onDigit(digit: String): Boolean = when {
        page == Page.COMPANION && pairing != null -> { pairDigit(digit); true }
        page == Page.SEARCH && remote == RemoteState.BrowseContent -> { pressKey(digit); true }
        else -> false
    }

    fun intent(intent: UiIntent) {
        apply(RemoteMachine.onIntent(remote, intent))
    }

    private fun apply(t: Transition): Boolean {
        remote = t.state
        t.effects.forEach(::run)
        return t.consumed
    }

    private fun run(effect: Effect) {
        when (effect) {
            Effect.FocusRail -> _focus.tryEmit(effect)
            Effect.FocusContent -> {
                if (restoreFocusKey == null) restoreFocusKey = FOCUS_FIRST
                _focus.tryEmit(effect)
            }
            Effect.RequestExit -> {
                val now = SystemClock.uptimeMillis()
                if (now - lastBackAt < 2_000) _exit.tryEmit(Unit) else showToast("再按一次返回键退出")
                lastBackAt = now
            }
            Effect.ClosePlayer -> {
                resolveJob?.cancel()
                playback.close()
                playbackQueue = null
                liveList = null
                comments = null
                prefetched.clear()
            }
            Effect.TogglePlayPause -> playback.togglePlayPause()
            is Effect.SetPlaying -> playback.playWhenReady(effect.playing)
            is Effect.SeekBy -> playback.seekBy(effect.seconds)
            is Effect.Boost -> playback.boost(effect.on)
            is Effect.FeedStep -> shortStep(effect.delta)
            is Effect.VideoStep -> videoStep(effect.delta)
            is Effect.ChannelStep -> liveStep(effect.delta)
        }
    }

    // ---------------------------------------------------------------- events

    private fun onEvent(event: CoreEvent) {
        when (event) {
            is CoreEvent.RemoteSearch -> {
                leaveOverlays()
                setSearchText(event.query.trim())
                showPage(Page.SEARCH)
                submitSearch(event.query)
                _focus.tryEmit(Effect.FocusContent)
            }
            is CoreEvent.RemoteOpen -> {
                leaveOverlays()
                openCard(MediaCard(source = event.source, id = event.id, extra = buildJsonObject { if (event.url.isNotEmpty()) put("url", event.url) }))
            }
            is CoreEvent.SourceAdded -> {
                showToast("手机已添加片源：${event.name.ifEmpty { event.kind }}")
                refreshSources()
                feeds.keys.filter { it.startsWith("${Mode.TVBOX.id}/") }.forEach(feeds::remove)
                if (mode == Mode.TVBOX) loadChannels(Mode.TVBOX)
            }
            is CoreEvent.ProxyUpdated -> showToast(if (event.proxyUrl.isEmpty()) "已关闭代理" else "代理已更新：${event.proxyUrl}")
            is CoreEvent.RemoteKeyPressed -> _injectKeys.tryEmit(event.key)
            is CoreEvent.Handoff -> {
                leaveOverlays()
                showToast("已从电脑接力：${event.card.title}")
                // `episode` here is the 0-based index (internal/companion Handoff); the card's is 1-based.
                val req = PlayRequest(event.card.source, event.card.id, episodeIndex = event.episode, extra = event.card.extra)
                playOrigin = event.card
                play(req, live = event.card.isLive, startAtSec = event.positionSec)
            }
            is CoreEvent.CompanionChanged -> companion = companion.copy(paired = event.paired, online = event.online, peerName = event.peerName)
            is CoreEvent.AuthUpdated -> {
                modes = modes.map { if (it.id == event.mode) it.copy(signedIn = event.signedIn, needsLogin = !event.signedIn && it.needsLogin) else it }
                if (event.signedIn) showToast("${event.mode.fallbackLabel} 已登录 ${event.account}")
                if (login?.mode == event.mode && event.signedIn) closeLogin()
                viewModelScope.launch { refreshAuth() }
                invalidateMode(event.mode)
            }
            is CoreEvent.Toast -> showToast(event.message, event.level)
            is CoreEvent.Unknown -> Unit
        }
    }

    /** A phone action takes over the screen: drop players, details and modals first. */
    /** MyTV has no subscription yet (`need_source`): go to its source manager, or the phone remote. */
    fun openSources() {
        leaveOverlays()
        val tab = channels.valueOrNull?.firstOrNull { it.kind == ChannelKind.SOURCES }
        if (mode == Mode.TVBOX && tab != null) {
            selectChannel(tab)
            run(Effect.FocusContent)
        } else {
            openPhoneRemote()
        }
    }

    private fun leaveOverlays() {
        when (remote) {
            is RemoteState.LongPlayer, is RemoteState.ShortFeed -> intent(UiIntent.ClosePlayer)
            else -> Unit
        }
        if (remote is RemoteState.Modal) intent(UiIntent.CloseModal)
        closeWebLogin()
        if (remote == RemoteState.DetailSheet || remote is RemoteState.ModePicker || remote is RemoteState.Browse) remote = RemoteState.BrowseContent
    }

    fun showToast(message: String, level: ToastLevel = ToastLevel.INFO) {
        val t = ToastUi(message, level, SystemClock.uptimeMillis())
        toast = t
        viewModelScope.launch {
            delay(3_000)
            if (toast?.id == t.id) toast = null
        }
    }

    private fun showError(e: Throwable) {
        val detail = (e as? CoreException)?.detail
        val hint = when (detail?.action) {
            ErrorAction.LOGIN -> "（到 设置 → 账号 扫码登录）"
            ErrorAction.PROXY -> if (detail.code == "youtube_verification") "" else "（需要代理：手机扫码助手里填写）"
            ErrorAction.COMPANION -> "（需要桌面伴侣在线）"
            else -> if (detail?.code == NEED_SOURCE) "（MyTV → 片源，或用手机扫码助手粘贴订阅）" else ""
        }
        showToast((detail?.message ?: e.message ?: "出错了") + hint, ToastLevel.ERROR)
    }

    private fun errorOf(e: Throwable): ErrorDetail =
        (e as? CoreException)?.detail ?: ErrorDetail(code = "io", message = e.message ?: "网络错误", action = ErrorAction.RETRY)

    // ---------------------------------------------------------------- modes & feeds

    private suspend fun loadModes() {
        val c = client ?: return
        runCatching { c.modes() }.onSuccess { list -> if (list.isNotEmpty()) modes = list }
    }

    fun modeInfo(m: Mode = mode): ModeInfo = modes.firstOrNull { it.id == m } ?: ModeInfo(m)

    fun chooseMode(m: Mode) {
        if (modes.none { it.id == m }) return
        modePreferences.edit().putString("lastMode", m.id).apply()
        selectMode(m)
    }

    fun selectMode(m: Mode) {
        if (m != mode) {
            searchJob?.cancel()
            suggestJob?.cancel()
            search = search.copy(suggest = SuggestResponse(), submission = null)
        }
        if (m != mode || channels !is Load.Ready) {
            mode = m
            hero = null
            channelId = null
            loadChannels(m)
        }
        page = Page.FEED
    }

    private fun loadChannels(m: Mode) {
        val c = client ?: return
        channelsJob?.cancel()
        channels = Load.Loading
        channelsJob = viewModelScope.launch {
            val result = runCatching { c.channels(m) }
            ensureActive()
            channels = result.fold({ Load.Ready(it) }, { Load.Failed(errorOf(it)) })
            val list = channels.valueOrNull.orEmpty()
            if (channelId == null || list.none { it.id == channelId }) list.firstOrNull()?.let { selectChannel(it) }
        }
    }

    fun currentChannel(): ChannelTab? = channels.valueOrNull?.firstOrNull { it.id == channelId }

    fun selectChannel(tab: ChannelTab) {
        channelId = tab.id
        page = Page.FEED
        hero = null
        when (tab.kind) {
            ChannelKind.SOURCES -> refreshSources()
            ChannelKind.DISK -> refreshSources()
            ChannelKind.LIVE -> if (mode == Mode.TVBOX) refreshLiveGroups() else ensureFeed(mode, tab.id)
            else -> ensureFeed(mode, tab.id)
        }
    }

    fun showPage(p: Page) {
        page = p
        when (p) {
            Page.HISTORY -> refreshHistory()
            Page.SETTINGS -> {
                viewModelScope.launch { refreshAuth() }
                if (update == UpdateUi.Idle) checkUpdate()
            }
            Page.COMPANION -> viewModelScope.launch { refreshCompanion() }
            Page.SEARCH -> if (search.suggest.hot.isEmpty()) loadSuggest()
            Page.FEED -> Unit
        }
    }

    fun feedKey(m: Mode, channel: String) = "${m.id}/$channel"

    private fun ensureFeed(m: Mode, channel: String) {
        val key = feedKey(m, channel)
        val st = feeds[key]
        if (st == null || st.load is Load.Failed || (m == Mode.HONGGUO && channel == "track")) {
            loadFeed(m, channel, st?.filter ?: emptyMap())
        }
    }

    fun reloadFeed() {
        val ch = channelId ?: return
        loadFeed(mode, ch, feeds[feedKey(mode, ch)]?.filter ?: emptyMap())
    }

    fun setFilter(key: String, value: String) {
        val ch = channelId ?: return
        val old = feeds[feedKey(mode, ch)]?.filter ?: emptyMap()
        loadFeed(mode, ch, old + (key to value))
    }

    private fun loadFeed(m: Mode, channel: String, filter: Map<String, String>) {
        val c = client ?: return
        val key = feedKey(m, channel)
        val pending = FeedState(Load.Loading, filter)
        if (feeds[key] == pending) return
        feeds[key] = pending
        viewModelScope.launch {
            val r = runCatching { c.feed(m, channel, "", filter) }
            if (feeds[key] === pending) {
                feeds[key] = FeedState(r.fold({ Load.Ready(it) }, { Load.Failed(errorOf(it)) }), filter)
            }
        }
    }

    /** Appends the next page for a grid or short feed, if its current request still owns the feed. */
    fun loadMore(m: Mode, channel: String) {
        val c = client ?: return
        val key = feedKey(m, channel)
        val st = feeds[key] ?: return
        val pageNow = st.load.valueOrNull ?: return
        if (!pageNow.hasMore || st.loadingMore) return
        val pending = st.copy(loadingMore = true)
        feeds[key] = pending
        viewModelScope.launch {
            val next = runCatching { c.feed(m, channel, pageNow.nextCursor, st.filter) }.getOrNull()
            if (feeds[key] !== pending) return@launch
            val merged = if (next == null) pageNow else pageNow.copy(items = pageNow.items + next.items, nextCursor = next.nextCursor, hasMore = next.hasMore)
            feeds[key] = st.copy(load = Load.Ready(merged))
            playbackQueue?.let { q -> if (q.feedKey == key && next != null) playbackQueue = q.append(next.items) }
        }
    }

    private fun invalidateMode(m: Mode) {
        feeds.keys.filter { it.startsWith("${m.id}/") }.forEach(feeds::remove)
        if (m == mode && page == Page.FEED) channelId?.let { ensureFeed(m, it) }
    }

    /** Card focus drives the hero header after 400 ms so fast scrolling never flickers it. */
    fun onCardFocused(card: MediaCard, focusKey: String) {
        restoreFocusKey = null
        lastFocusKey = focusKey
        heroJob?.cancel()
        heroJob = viewModelScope.launch {
            delay(dev.margbug.mydouyin.tv.ui.theme.TvDims.HERO_DEBOUNCE_MS)
            hero = card
        }
    }

    private var lastFocusKey: String? = null

    // ---------------------------------------------------------------- opening things

    /** OK on a card. [list] is its row or grid, used for adjacent videos or live channels. */
    fun openCard(card: MediaCard, list: List<MediaCard> = listOf(card), feedKey: String? = null) {
        if (card.reservationOnly()) {
            showToast("这部短剧还未上线")
            return
        }
        restoreFocusKey = lastFocusKey
        when (openActionFor(card)) {
            OpenAction.DETAIL -> openDetail(card)
            OpenAction.LONG_PLAYER -> {
                val cards = list.filter { openActionFor(it) == OpenAction.LONG_PLAYER }.ifEmpty { listOf(card) }
                playbackQueue = PlaybackQueue(cards, cards.indexOf(card).coerceAtLeast(0), feedKey)
                playOrigin = card
                play(requestFor(card), live = false)
            }
            OpenAction.LIVE_PLAYER -> {
                val lives = list.filter { it.isLive }.ifEmpty { listOf(card) }
                liveList = LiveList(listOf("" to lives), lives.indexOf(card).coerceAtLeast(0))
                playOrigin = card
                play(requestFor(card), live = true)
            }
            OpenAction.SHORT_FEED -> {
                val cards = list.filterNot { it.reservationOnly() }.ifEmpty { listOf(card) }
                playbackQueue = PlaybackQueue(cards, cards.indexOf(card).coerceAtLeast(0), feedKey)
                intent(UiIntent.PlayShort)
                playQueuedCard()
            }
        }
    }

    private fun requestFor(card: MediaCard) = PlayRequest(card.source, card.id, episodeIndex = card.episodeIndex, extra = card.extra)

    /** The card behind what is playing, for progress reports (hub history). */
    private var playOrigin: MediaCard? = null

    fun openDetail(card: MediaCard) {
        val c = client ?: return
        detail = DetailUi(card)
        intent(UiIntent.OpenDetail)
        viewModelScope.launch {
            val r = runCatching { c.detail(card) }
            val d = detail ?: return@launch
            if (d.card != card) return@launch
            detail = r.fold(
                { det -> d.copy(load = Load.Ready(det), routeId = det.resumeRouteId.ifEmpty { det.routes.firstOrNull()?.id.orEmpty() }) },
                { d.copy(load = Load.Failed(errorOf(it))) },
            )
        }
    }

    fun selectRoute(routeId: String) { detail = detail?.copy(routeId = routeId, group = 0) }
    fun selectEpisodeGroup(group: Int) { detail = detail?.copy(group = group) }

    fun playFromDetail(episodeIndex: Int, resume: Boolean) {
        val d = detail ?: return
        val det = d.load.valueOrNull ?: return
        val route = det.routes.firstOrNull { it.id == d.routeId } ?: det.routes.firstOrNull()
        val ep = route?.episodes?.firstOrNull { it.index == episodeIndex }
        val card = det.card ?: d.card
        playOrigin = card
        val req = PlayRequest(card.source, card.id, routeId = route?.id.orEmpty(), episodeIndex = episodeIndex, episodeId = ep?.id.orEmpty(), extra = card.extra)
        play(req, live = card.isLive, startAtSec = if (resume) det.resumePositionSec else 0)
    }

    fun toggleDetailAction(action: InteractAction) {
        val d = detail ?: return
        val det = d.load.valueOrNull ?: return
        val card = det.card ?: d.card
        val target = when (action) {
            InteractAction.COLLECT -> !det.collected
            InteractAction.FOLLOW -> !det.followed
            else -> true
        }
        val c = client ?: return
        viewModelScope.launch {
            runCatching { c.interact(InteractRequest(card.source, card.id, action, target, card.authorId)) }
                .onSuccess { a -> detail = detail?.copy(load = Load.Ready(det.copy(collected = a.collected, followed = a.followed))) }
                .onFailure(::showError)
        }
    }

    /** Resolves [request] and opens it; the player layer shows right away with a spinner. */
    fun play(request: PlayRequest, live: Boolean, startAtSec: Int? = null) {
        if (remote !is RemoteState.LongPlayer) intent(UiIntent.PlayLong(live))
        resolve(request, startAtSec)
    }

    private fun resolve(request: PlayRequest, startAtSec: Int? = null) {
        val c = client ?: return
        resolveJob?.cancel()
        resolveJob = viewModelScope.launch {
            val cached = prefetched.remove(keyOf(request))
            val r = if (cached != null) Result.success(cached) else runCatching { c.play(request) }
            ensureActive()
            r.onSuccess { s ->
                if (remote is RemoteState.LongPlayer || remote is RemoteState.ShortFeed) {
                    playback.open(s, request, startAtSec, playOrigin)
                    if (remote is RemoteState.ShortFeed) {
                        comments = null
                        prefetchNext()
                    }
                }
            }.onFailure { e ->
                showError(e)
                if (playback.session == null) intent(UiIntent.ClosePlayer)
            }
        }
    }

    private fun keyOf(r: PlayRequest) = "${r.source.id}|${r.id}|${r.routeId}|${r.episodeIndex}|${r.quality}"

    fun switchQuality(id: String) {
        val r = playback.request ?: return
        resolve(r.copy(quality = id), (playback.positionMs() / 1000).toInt())
    }

    fun switchRoute(id: String) {
        val r = playback.request ?: return
        resolve(r.copy(routeId = id), (playback.positionMs() / 1000).toInt())
    }

    fun playEpisode(index: Int) {
        val s = playback.session ?: return
        val r = playback.request ?: return
        val ep = s.episodes.firstOrNull { it.index == index } ?: return
        resolve(r.copy(episodeIndex = ep.index, episodeId = ep.id), 0)
    }

    private fun episodeStep(delta: Int) {
        val s = playback.session ?: return
        val pos = s.episodes.indexOfFirst { it.index == s.currentEpisodeIndex }
        val next = s.episodes.getOrNull(pos + delta)
        if (next == null) {
            showToast(if (delta > 0) "已经是最后一集" else "已经是第一集")
            return
        }
        playEpisode(next.index)
    }

    private fun onPlaybackEnded() {
        val s = playback.session ?: return
        when {
            remote is RemoteState.ShortFeed -> shortStep(+1)
            settings.autoplayNext && s.episodes.any { it.index > s.currentEpisodeIndex } -> episodeStep(+1)
            settings.autoplayNext && s.nextCard != null -> s.nextCard.let {
                playOrigin = it
                play(requestFor(it), live = it.isLive)
            }
        }
    }

    // --- vertical feed ---

    private fun playQueuedCard() {
        val q = playbackQueue ?: return
        playOrigin = q.current
        resolve(queuedRequestFor(q.current))
    }

    /** A quality picked while playing a queue carries to the next card from the same source. */
    private fun queuedRequestFor(card: MediaCard): PlayRequest {
        val now = playback.request
        return requestFor(card).copy(quality = now?.quality?.takeIf { now.source == card.source }.orEmpty())
    }

    /** ↑/↓ in the vertical stage: a drama steps episodes, a feed steps videos. */
    private fun shortStep(delta: Int) {
        val s = playback.session
        if (s != null && s.episodes.size > 1) {
            episodeStep(delta)
            return
        }
        stepQueue(delta)
    }

    private fun videoStep(delta: Int) {
        val session = playback.session ?: return
        if (session.episodes.size > 1) episodeStep(delta) else stepQueue(delta)
    }

    private fun stepQueue(delta: Int) {
        val now = playbackQueue ?: return
        val q = now.step(delta)
        if (q != null) {
            playbackQueue = q
            playQueuedCard()
        }
        // Near the end, and at it too: a page that brought nothing playable (图文 are left out) or had not come
        // yet left ↓ only saying 没有更多了, with the list stuck at a card or two (#267).
        val at = q ?: now
        val key = at.feedKey
        if (key != null && (q != null || delta > 0) && at.index >= at.cards.size - 3) {
            val (m, ch) = key.split('/', limit = 2)
            Mode.fromId(m)?.let { loadMore(it, ch) }
        }
        if (q == null) {
            val more = delta > 0 && key != null && feeds[key]?.load?.valueOrNull?.hasMore == true
            showToast(if (delta < 0) "已经是第一个" else if (more) "正在加载更多…" else "没有更多了")
        }
    }

    /** Resolves the next video in the background so ↓ starts at once. */
    private fun prefetchNext() {
        val q = playbackQueue ?: return
        val next = q.cards.getOrNull(q.index + 1) ?: return
        val req = queuedRequestFor(next)
        val key = keyOf(req)
        if (prefetched.containsKey(key)) return
        val c = client ?: return
        viewModelScope.launch { runCatching { c.play(req) }.onSuccess { prefetched[key] = it } }
    }

    fun loadComments() {
        val s = playback.session ?: return
        val c = client ?: return
        comments = Load.Loading
        viewModelScope.launch {
            comments = runCatching { c.comments(s.source, s.id) }.fold({ Load.Ready(it.items) }, { Load.Failed(errorOf(it)) })
        }
    }

    fun interact(action: InteractAction) {
        val s = playback.session ?: return
        val c = client ?: return
        val current = s.actions
        val target = when (action) {
            InteractAction.LIKE -> !current.liked
            InteractAction.COLLECT -> !current.collected
            InteractAction.FOLLOW -> !current.followed
            else -> true
        }
        viewModelScope.launch {
            runCatching { c.interact(InteractRequest(s.source, s.id, action, target, authorIdOf(s))) }
                .onSuccess { a ->
                    if (playback.session?.sessionId == s.sessionId) playback.updateActions(a)
                    showToast(actionToast(action, a))
                }
                .onFailure(::showError)
        }
    }

    private fun authorIdOf(s: PlaySession): String =
        playbackQueue?.current?.takeIf { it.id == s.id }?.authorId ?: ""

    private fun actionToast(action: InteractAction, a: dev.margbug.mydouyin.tv.core.PlayActions) = when (action) {
        InteractAction.LIKE -> if (a.liked) "已点赞" else "已取消点赞"
        InteractAction.COLLECT -> if (a.collected) "已收藏" else "已取消收藏"
        InteractAction.FOLLOW -> if (a.followed) "已关注" else "已取消关注"
        InteractAction.COIN -> "已投币"
        InteractAction.TRIPLE -> "三连成功"
    }

    // --- live ---

    fun playLiveChannel(index: Int) {
        val l = liveList ?: return
        val card = l.flat.getOrNull(index) ?: return
        liveList = l.copy(index = index)
        playOrigin = card
        resolve(requestFor(card))
    }

    private fun liveStep(delta: Int) {
        val l = liveList ?: return
        val n = l.flat.size
        if (n == 0) return
        playLiveChannel(((l.index + delta) % n + n) % n)
    }

    /** MyTV live channels become cards so every live source shares one player path. */
    fun playTvboxLive(groups: List<LiveGroup>, groupIndex: Int, channelIndex: Int) {
        val asCards = groups.map { g ->
            g.name to g.channels.map { ch ->
                // The channel id is a full MyTV id (`live:` prefix); the core resolves its URLs.
                MediaCard(source = Mode.TVBOX, id = ch.id, title = ch.name, cover = ch.logo, isLive = true)
            }
        }
        val flatIndex = asCards.take(groupIndex).sumOf { it.second.size } + channelIndex
        liveList = LiveList(asCards, flatIndex)
        restoreFocusKey = lastFocusKey
        playOrigin = asCards[groupIndex].second[channelIndex]
        play(requestFor(asCards[groupIndex].second[channelIndex]), live = true)
    }

    // ---------------------------------------------------------------- search

    /** An on-screen key or a remote's number key: types it, or opens its T9 letter picker. */
    fun pressKey(key: String) = edit(search.press(key))
    fun pickLetter(char: String) = edit(search.pick(char))
    fun cancelPick() = edit(search.cancelPick())
    fun backspace() = edit(search.backspace())
    fun setSearchText(text: String) = edit(search.withText(text))
    fun clearInput() = setSearchText("")
    fun toggleKeyboard() = edit(search.toggleLayout())

    private fun edit(next: SearchUi) {
        val typed = next.text != search.text
        search = next
        if (typed) loadSuggest()
    }

    private var suggestJob: Job? = null
    private var searchJob: Job? = null

    private fun loadSuggest() {
        val c = client ?: return
        val q = search.text
        val currentMode = mode
        suggestJob?.cancel()
        suggestJob = viewModelScope.launch {
            delay(250)
            runCatching { c.suggest(q, currentMode) }.onSuccess {
                ensureActive()
                search = search.withSuggest(it)
            }
        }
    }

    fun submitSearch(query: String, allSources: Boolean = false) {
        val q = query.trim()
        if (q.isEmpty()) return
        runSearch(SearchSubmission(q, if (allSources) null else mode))
    }

    fun retrySearch() {
        search.submission?.let { runSearch(it.copy(load = Load.Loading)) }
    }

    private fun runSearch(submission: SearchSubmission) {
        val c = client ?: return
        searchJob?.cancel()
        search = search.copy(submission = submission)
        searchJob = viewModelScope.launch {
            val result = runCatching { c.search(submission.query, submission.mode) }
            ensureActive()
            val load = result.fold({ Load.Ready(it) }, { Load.Failed(errorOf(it)) })
            search = search.copy(submission = submission.copy(load = load))
            loadSuggest()
        }
    }

    fun deleteRecent(query: String) {
        val c = client ?: return
        viewModelScope.launch {
            runCatching { c.deleteRecent(query) }.onSuccess { loadSuggest() }.onFailure(::showError)
        }
    }

    // ---------------------------------------------------------------- history

    fun refreshHistory() {
        val c = client ?: return
        viewModelScope.launch { history = runCatching { c.history() }.fold({ Load.Ready(it) }, { Load.Failed(errorOf(it)) }) }
    }

    fun deleteHistory(card: MediaCard) {
        val c = client ?: return
        viewModelScope.launch {
            runCatching { c.deleteHistory(card.source, card.id) }
                .onSuccess {
                    history = history.valueOrNull?.let { list -> Load.Ready(list.filterNot { it.source == card.source && it.id == card.id }) } ?: history
                    showToast("已删除「${card.title}」的观看记录")
                }
                .onFailure(::showError)
        }
    }

    // ---------------------------------------------------------------- app update (#304)

    var update by mutableStateOf<UpdateUi>(UpdateUi.Idle)
        private set
    private var updateJob: Job? = null

    fun checkUpdate() {
        val c = client ?: return
        if (update is UpdateUi.Checking || update is UpdateUi.Downloading) return
        update = UpdateUi.Checking
        updateJob?.cancel()
        updateJob = viewModelScope.launch {
            update = runCatching { c.checkUpdate(Build.SUPPORTED_ABIS.toList()) }
                .fold(::checked) { UpdateUi.Failed("检查失败：" + errorOf(it).message) }
        }
    }

    /** Downloads the found release's APK, following the core's progress, then opens the installer. */
    fun downloadUpdate() {
        val c = client ?: return
        val u = update.release ?: return
        if (update is UpdateUi.Downloading) return
        update = UpdateUi.Downloading(u, 0, 0)
        updateJob?.cancel()
        updateJob = viewModelScope.launch {
            var d = runCatching { c.startUpdateDownload(u.asset) }
                .getOrElse { update = UpdateUi.Failed("下载失败：" + errorOf(it).message, u); return@launch }
            while (true) {
                update = downloadStep(u, d)
                if (d.state != "downloading") break
                delay(500)
                d = runCatching { c.updateDownload() }
                    .getOrElse { update = UpdateUi.Failed("下载失败：" + errorOf(it).message, u); return@launch }
            }
            installUpdate()
        }
    }

    fun cancelUpdate() {
        val c = client ?: return
        val u = update.release ?: return
        updateJob?.cancel()
        update = UpdateUi.Found(u)
        viewModelScope.launch { runCatching { c.cancelUpdateDownload() } }
    }

    /** Opens the system installer on the checked APK, or asks for the permission Android 8 wants first. */
    fun installUpdate() {
        val r = update as? UpdateUi.Ready ?: return
        val app = getApplication<Application>()
        update = when {
            !ApkInstall.allowed(app) -> r.copy(needsPermission = true)
            ApkInstall.start(app, File(r.path)) -> r.copy(needsPermission = false)
            else -> UpdateUi.Failed("这台设备没有系统安装器，打不开安装包", r.update)
        }
    }

    fun allowInstalls() {
        if (!ApkInstall.openPermissionSettings(getApplication())) showToast("请在系统设置 → 安全里允许 MyDouyin 安装未知应用")
    }

    /** Back from the system page that grants the install permission: carry on installing. */
    fun onResumed() {
        val r = update as? UpdateUi.Ready ?: return
        if (r.needsPermission && ApkInstall.allowed(getApplication())) installUpdate()
    }

    // ---------------------------------------------------------------- settings & accounts

    fun updateSettings(transform: (TvSettings) -> TvSettings) {
        val c = client ?: return
        val next = transform(settings)
        settings = next
        viewModelScope.launch {
            runCatching { c.saveSettings(next) }.onSuccess { settings = it }.onFailure(::showError)
        }
    }

    private suspend fun refreshAuth() {
        val c = client ?: return
        runCatching { c.authStatus() }.onSuccess { auth = it }
    }

    fun startLogin(m: Mode = mode, preferWeb: Boolean = false) {
        val c = client ?: return
        if (webLogin?.importing == true) return
        val site = if (preferWeb) WebLoginSite.forMode(m) else null
        if (site != null) {
            closeLogin()
            webLogin = WebLoginUi(site)
            return
        }

        closeWebLogin()
        closeLogin()
        login = LoginUi(m)
        intent(UiIntent.OpenModal(ModalKind.LOGIN))
        loginJob = viewModelScope.launch {
            val start = runCatching { c.qrStart(m) }.getOrElse {
                if (it is CancellationException) throw it
                login = login?.copy(start = Load.Failed(errorOf(it)))
                return@launch
            }
            var code = start
            login = login?.copy(start = Load.Ready(code))
            val deadline = SystemClock.uptimeMillis() + start.expiresInSec * 1000L
            var interval = start.pollIntervalSec.coerceAtLeast(2) * 1_000L
            while (SystemClock.uptimeMillis() < deadline) {
                delay(interval)
                if (SystemClock.uptimeMillis() >= deadline) break
                val poll = runCatching { c.qrPoll(m, start.sessionId) }.getOrElse {
                    if (it is CancellationException) throw it
                    null
                } ?: continue
                if (poll.slowDown) interval += 5_000
                if (poll.qrUrl.isNotEmpty()) code = code.copy(qrUrl = poll.qrUrl)
                login = login?.copy(start = Load.Ready(code), message = poll.message.ifEmpty { pollLabel(poll.status) }, retry = poll.dead)
                if (poll.done) {
                    showToast("${m.fallbackLabel} 登录成功 ${poll.account}")
                    refreshAuth()
                    loadModes()
                    invalidateMode(m)
                    closeLogin()
                    return@launch
                }
                if (poll.dead) return@launch
            }
            login = login?.copy(message = "二维码已过期", retry = true)
        }
    }

    private fun pollLabel(status: String) = when (status) {
        "scanned" -> "已扫码，请在手机上确认"
        "waiting" -> "等待扫码…"
        else -> status
    }

    fun closeLogin() {
        loginJob?.cancel()
        login = null
        if ((remote as? RemoteState.Modal)?.kind == ModalKind.LOGIN) intent(UiIntent.CloseModal)
    }

    internal fun closeWebLogin() {
        if (webLogin?.importing != true) webLogin = null
    }

    internal fun finishWebLogin(cookieHeader: String?) {
        val current = webLogin ?: return
        val c = client ?: return
        if (current.importing) return
        val cookies = current.site.cookiesForImport(cookieHeader)
        if (cookies == null) {
            webLogin = current.copy(error = "尚未检测到登录。请先在网页中完成登录和验证。")
            return
        }

        val m = current.site.mode
        webLogin = current.copy(importing = true, error = "")
        viewModelScope.launch {
            val result = runCatching { c.importAuth(m, cookies) }.getOrElse {
                if (it is CancellationException) throw it
                webLogin = current.copy(error = "无法导入登录状态，请确认已在网页中登录后重试。")
                return@launch
            }
            if (!result.signedIn) {
                webLogin = current.copy(error = "登录状态未生效，请在网页中重新登录。")
                return@launch
            }

            webLogin = null
            auth = auth.copy(modes = auth.modes + (m.id to result))
            modes = modes.map { if (it.id == m) it.copy(signedIn = true, needsLogin = false) else it }
            refreshAuth()
            loadModes()
            invalidateMode(m)
        }
    }

    var accountMode by mutableStateOf(Mode.YOUTUBE)
        private set

    fun openAccount(m: Mode) {
        accountMode = m
        intent(UiIntent.OpenModal(ModalKind.LOGOUT))
    }

    fun logout(m: Mode) {
        val c = client ?: return
        viewModelScope.launch {
            runCatching { c.logout(m) }.onSuccess {
                if ((remote as? RemoteState.Modal)?.kind == ModalKind.LOGOUT) closeModal()
                showToast("已退出 ${m.fallbackLabel}")
                refreshAuth()
                loadModes()
                invalidateMode(m)
            }.onFailure(::showError)
        }
    }

    fun openPhoneRemote() {
        intent(UiIntent.OpenModal(ModalKind.PHONE_REMOTE))
        refreshRemoteUrl()
    }

    /** The core finds the TV's LAN address again: Wi-Fi may have come up or changed since it started (#306). */
    fun refreshRemoteUrl() {
        val c = client ?: return
        viewModelScope.launch { runCatching { c.health() }.onSuccess { if (it.remoteWebUrl.isNotEmpty()) remoteWebUrl = it.remoteWebUrl } }
    }
    fun closeModal() = intent(UiIntent.CloseModal)

    // ---------------------------------------------------------------- companion

    private suspend fun refreshCompanion() {
        val c = client ?: return
        runCatching { c.companionStatus() }.onSuccess { companion = it }
    }

    /** mDNS needs a multicast lock on Android, held only while the core searches. */
    fun discoverCompanions() {
        val c = client ?: return
        peers = Load.Loading
        viewModelScope.launch {
            val appContext = getApplication<Application>().applicationContext
            val wifi = appContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager
            val lock = runCatching { wifi?.createMulticastLock("mydouyin-companion")?.apply { setReferenceCounted(false); acquire() } }.getOrNull()
            try {
                peers = runCatching { c.discoverCompanions() }.fold({ Load.Ready(it) }, { Load.Failed(errorOf(it)) })
            } finally {
                runCatching { lock?.release() }
            }
        }
    }

    fun beginPairing(peer: CompanionPeer) { pairing = PairUi(peer) }
    fun cancelPairing() { pairing = null }

    fun pairDigit(d: String) {
        val p = pairing ?: return
        if (p.busy) return
        val code = when (d) {
            "⌫" -> p.code.dropLast(1)
            else -> (p.code + d).take(6)
        }
        pairing = p.copy(code = code, error = "")
        if (code.length == 6) submitPairing()
    }

    private fun submitPairing() {
        val p = pairing ?: return
        val c = client ?: return
        pairing = p.copy(busy = true)
        viewModelScope.launch {
            runCatching { c.pair(PairRequest(p.peer.host, p.peer.port, p.code)) }
                .onSuccess { r ->
                    if (r.paired) {
                        pairing = null
                        showToast("已与「${r.peerName}」配对，正在同步…")
                        runCatching { c.companionSync() }
                        refreshCompanion()
                        loadModes()
                        refreshSources()
                    } else {
                        pairing = p.copy(code = "", busy = false, error = "配对码不对，请看电脑上的 6 位数字")
                    }
                }
                .onFailure { pairing = p.copy(code = "", busy = false, error = errorOf(it).message) }
        }
    }

    fun syncCompanion() {
        val c = client ?: return
        viewModelScope.launch {
            runCatching { c.companionSync() }.onSuccess {
                showToast("已同步桌面配置、登录与观看记录")
                refreshCompanion()
                loadModes()
                refreshSources()
            }.onFailure(::showError)
        }
    }

    fun unpairCompanion() {
        val c = client ?: return
        viewModelScope.launch {
            runCatching { c.unpair() }.onSuccess { showToast("已解除配对"); refreshCompanion() }.onFailure(::showError)
        }
    }

    // ---------------------------------------------------------------- MyTV sources, disks, live

    fun refreshSources() {
        val c = client ?: return
        viewModelScope.launch { sources = runCatching { c.tvboxSources() }.fold({ Load.Ready(it) }, { Load.Failed(errorOf(it)) }) }
    }

    fun activateSource(id: String) {
        val c = client ?: return
        viewModelScope.launch {
            runCatching { c.activateSource(id) }.onSuccess {
                showToast("已切换片源")
                refreshSources()
                invalidateMode(Mode.TVBOX)
                loadChannels(Mode.TVBOX)
            }.onFailure(::showError)
        }
    }

    fun deleteSource(id: String, kind: String) {
        val c = client ?: return
        viewModelScope.launch {
            runCatching { c.deleteSource(id, kind) }.onSuccess { showToast("已删除"); refreshSources() }.onFailure(::showError)
        }
    }

    fun openDisk(sourceId: String, name: String) {
        disk = DiskUi(sourceId, name)
        listDisk()
    }

    fun diskEnter(entry: DiskEntry) {
        val d = disk ?: return
        if (entry.isDir) {
            disk = d.copy(path = d.path + entry.path, entries = Load.Loading)
            listDisk()
        } else if (entry.isVideo && entry.id.isNotEmpty()) {
            restoreFocusKey = lastFocusKey
            playOrigin = MediaCard(source = Mode.TVBOX, id = entry.id, title = entry.name, cover = entry.cover)
            play(PlayRequest(Mode.TVBOX, entry.id), live = false)
        }
    }

    /** Back inside the disk browser goes up one folder; false at the root. */
    fun diskUp(): Boolean {
        val d = disk ?: return false
        if (d.path.size <= 1) {
            disk = null
            return true
        }
        disk = d.copy(path = d.path.dropLast(1), entries = Load.Loading)
        listDisk()
        return true
    }

    private fun listDisk() {
        val d = disk ?: return
        val c = client ?: return
        viewModelScope.launch {
            val r = runCatching { c.diskList(d.sourceId, d.path.last()) }
            if (disk?.path == d.path) disk = disk?.copy(entries = r.fold({ Load.Ready(it) }, { Load.Failed(errorOf(it)) }))
        }
    }

    fun refreshLiveGroups() {
        val c = client ?: return
        viewModelScope.launch { liveGroups = runCatching { c.liveGroups() }.fold({ Load.Ready(it) }, { Load.Failed(errorOf(it)) }) }
    }

    // ---------------------------------------------------------------- lifecycle

    fun onStart() = playback.resume()
    fun onStop() = playback.suspend()

    fun trimMemory(level: Int) {
        CoreRuntime.trimMemory(level)
        if (level >= ComponentCallbacks2.TRIM_MEMORY_UI_HIDDEN) imageLoader?.memoryCache?.clear()
        if (level >= ComponentCallbacks2.TRIM_MEMORY_BACKGROUND) prefetched.clear()
    }

    override fun onCleared() {
        playback.close()
        bridge?.stop()
        CoreRuntime.stop()
    }
}
