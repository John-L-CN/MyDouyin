package dev.margbug.mydouyin.tv.player

import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import dev.margbug.mydouyin.tv.core.PlaySession

/**
 * Hands a stream to Next Player (https://github.com/anilbeesetti/nextplayer).
 *
 * Next Player documents an MX-Player-compatible VIEW intent contract
 * (PLAYER_API.md there): ACTION_VIEW at
 * dev.anilbeesetti.nextplayer/.feature.player.PlayerActivity with `title`,
 * `position` (ms, Int), `headers` (name/value pairs), `subs` (Uri[]) and
 * `return_result`. It runs on Android and Android TV, which is what a Switch
 * under switchroot Android provides; the native NRO build has no runtime to
 * host it and plays with its own ffmpeg pipeline instead
 * (docs/switch/NEXTPLAYER.md).
 *
 * Nothing is linked against Next Player: it is GPL-3.0 and this is a separate
 * process, launched the way any player is launched on Android.
 */
object ExternalPlayer {
    const val NEXT_PACKAGE = "dev.anilbeesetti.nextplayer"
    const val NEXT_ACTIVITY = "dev.anilbeesetti.nextplayer.feature.player.PlayerActivity"

    /** Next Player's own extension: 1 hardware, 2 FFmpeg software. */
    private const val DECODE_HW: Byte = 1
    private const val DECODE_SW: Byte = 2

    fun installed(context: Context): Boolean = try {
        context.packageManager.getPackageInfo(NEXT_PACKAGE, 0)
        true
    } catch (_: PackageManager.NameNotFoundException) {
        false
    }

    /** The MIME type the intent carries: concrete where the stream says so. */
    private fun mimeOf(s: PlaySession): String {
        val path = s.streamUrl.substringBefore('?').lowercase()
        return when {
            s.streamKind.name == "HLS" || path.endsWith(".m3u8") -> "application/vnd.apple.mpegurl"
            s.streamKind.name == "DASH" || path.endsWith(".mpd") -> "application/dash+xml"
            path.endsWith(".mp4") || path.endsWith(".m4v") -> "video/mp4"
            path.endsWith(".mkv") -> "video/x-matroska"
            path.endsWith(".webm") -> "video/webm"
            path.endsWith(".ts") -> "video/mp2t"
            path.endsWith(".flv") -> "video/x-flv"
            else -> "video/*"
        }
    }

    /**
     * intent builds the request: stream, title, resume position, the headers the
     * core's media proxy needs, and the subtitles the session carries.
     *
     * nextPlayer is false when the package is missing: the intent then stays an
     * implicit VIEW, so Android offers whatever players are installed instead of
     * failing with ActivityNotFoundException.
     */
    fun intent(
        context: Context,
        s: PlaySession,
        positionMs: Long,
        softwareDecode: Boolean = false,
        speed: Float = 1f,
        zoom: Int = -1,
    ): Intent {
        val hasNext = installed(context)
        val i = Intent(Intent.ACTION_VIEW).apply {
            setDataAndType(Uri.parse(s.streamUrl), mimeOf(s))
            putExtra("title", s.title)
            if (positionMs > 0) {
                putExtra("position", positionMs.coerceAtMost(Int.MAX_VALUE.toLong()).toInt())
            }
            val pairs = s.headers.entries.flatMap { listOf(it.key, it.value) }
            if (pairs.isNotEmpty()) putExtra("headers", pairs.toTypedArray())
            val subs = s.subtitles.filter { it.url.isNotBlank() }
            if (subs.isNotEmpty()) {
                putExtra("subs", subs.map { Uri.parse(it.url) }.toTypedArray())
                putExtra("subs.name", subs.map { it.label.ifBlank { it.lang } }.toTypedArray())
                putExtra("subs.filename", subs.map { it.url.substringAfterLast('/') }.toTypedArray())
                s.subtitles.firstOrNull { it.bilingual }?.let {
                    putExtra("subs.enable", arrayOf(Uri.parse(it.url)))
                }
            }
            if (softwareDecode) putExtra("decode_mode", DECODE_SW) else putExtra("decode_mode", DECODE_HW)
            // The speed the caller was using carries over; 1f is the neutral value.
            if (speed > 0f && speed != 1f) putExtra("playback_speed", speed)
            // 0 stretch, 1 fit, 2 original size, 3 crop (MX-compatible zoom codes).
            if (zoom in 0..3) putExtra("video_zoom", zoom)
            // Watching on a Switch pad: Up/Down switch items, as Next Player's
            // TV build expects. Only while its controls are hidden.
            putExtra("keys.dpad_up_down", 1)
            putExtra("return_result", true)
            if (hasNext) {
                setClassName(NEXT_PACKAGE, NEXT_ACTIVITY)
            } else {
                addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                addCategory(Intent.CATEGORY_DEFAULT)
            }
        }
        return i
    }

    /** Result is what the player reported when it closed (Next Player only). */
    data class Result(val positionMs: Int?, val durationMs: Int?, val decoder: String?, val endBy: String?)

    /**
     * result reads the payload of the activity result. Motion pictures land in
     * `position` (ms) and `decode_mode` (1 hardware, 2 software); a caller that
     * did not get a result gets null and keeps its own progress.
     */
    fun result(data: Intent?): Result? {
        if (data == null) return null
        val pos = if (data.hasExtra("position")) data.getIntExtra("position", 0) else null
        val dur = if (data.hasExtra("duration")) data.getIntExtra("duration", 0) else null
        val dec = if (data.hasExtra("decode_mode")) when (data.getByteExtra("decode_mode", 0)) {
            DECODE_HW -> "hardware"
            DECODE_SW -> "software"
            else -> null
        } else null
        val endBy = data.getStringExtra("end_by")
        if (pos == null && dur == null && dec == null && endBy == null) return null
        return Result(pos, dur, dec, endBy)
    }
}
