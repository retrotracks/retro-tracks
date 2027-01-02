package app.retrotracks

import android.graphics.Matrix
import android.graphics.RectF
import android.graphics.SurfaceTexture
import android.media.MediaPlayer
import android.view.Surface
import android.view.TextureView
import androidx.compose.foundation.layout.height
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.viewinterop.AndroidView
import java.io.File

// A game's video on the screen.

/** How a video fills its frame. */
enum class VideoFit(val label: String) { FIT("Fit"), STRETCH("Stretch"), CROP("Crop centre") }

/** What of a video is picture, in parts of its width and height, and that picture's shape: many files have black bars recorded in them. */
class VideoShape(val cut: android.graphics.RectF, val ratio: Float) {
    companion object {
        private val known = object : LinkedHashMap<String, VideoShape>(16, 0.75f, true) {
            override fun removeEldestEntry(eldest: MutableMap.MutableEntry<String, VideoShape>?) = size > 80 }

        /** Measured from a few of its pictures (a moment, so not on the screen's thread); null when it can't be read. */
        fun of(path: String): VideoShape? {
            val f = java.io.File(path); val key = "$path ${f.length()} ${f.lastModified()}"
            synchronized(known) { known[key] }?.let { return it }
            val r = android.media.MediaMetadataRetriever()
            return try {
                r.setDataSource(path)
                val length = r.extractMetadata(android.media.MediaMetadataRetriever.METADATA_KEY_DURATION)?.toLongOrNull() ?: return null
                // How much of each side is black in every picture looked at (1: all of it, no picture seen yet).
                val side = FloatArray(4) { 1f }; var ratio = 0f; val seen = HashSet<Int>()
                fun look(how: Int, many: Int) {
                    for (i in 1..many) {
                        val b = r.getScaledFrameAtTime(length * 1000 * i / (many + 1), how, 480, 480) ?: continue
                        val w = b.width; val h = b.height; val p = IntArray(w * h)
                        b.getPixels(p, 0, w, 0, 0, w, h); b.recycle()
                        ratio = w.toFloat() / h
                        val rows = IntArray(h); val columns = IntArray(w)
                        for (y in 0 until h) for (x in 0 until w) { val c = p[y * w + x]
                            if (maxOf(c shr 16 and 255, c shr 8 and 255, c and 255) > 30) { rows[y]++; columns[x]++ } }
                        // (A lone bright dot, a star or what the packing left, is no picture yet.)
                        val top = rows.indexOfFirst { it > w / 100 + 1 }; val left = columns.indexOfFirst { it > h / 100 + 1 }
                        if (top < 0 || left < 0) continue
                        seen += p.contentHashCode()
                        val now = floatArrayOf(left / w.toFloat(), top / h.toFloat(), (w - 1 - columns.indexOfLast { it > h / 100 + 1 }) / w.toFloat(),
                            (h - 1 - rows.indexOfLast { it > w / 100 + 1 }) / h.toFloat())
                        for (k in 0..3) side[k] = minOf(side[k], now[k])
                    }
                }
                look(android.media.MediaMetadataRetriever.OPTION_CLOSEST_SYNC, 8)
                if (seen.size < 4) look(android.media.MediaMetadataRetriever.OPTION_CLOSEST, 6)
                if (ratio <= 0f) return null
                // Bars are the same on both sides. A game's own black (space, a night) isn't, and only the smaller side is taken of it.
                fun bar(a: Float, b: Float) = minOf(a, b).let { if (it < 0.012f || it > 0.4f) 0f else it + 0.003f }
                val across = bar(side[0], side[2]); val down = bar(side[1], side[3])
                VideoShape(android.graphics.RectF(across, down, 1f - across, 1f - down), ratio * (1f - 2 * across) / (1f - 2 * down))
                    .also { synchronized(known) { known[key] = it } }
            } catch (_: Exception) { null } finally { runCatching { r.release() } }
        }
    }
}

/** Where a [ScaledVideo]'s player is: prepared, the app out of sight, and paused because of that. */
private class VideoState { var ready = false; var away = false; var held = false }

/**
 * A looping game video scaled to its frame: [fit] shows all of it, stretch fills the frame, crop fills it from the
 * centre. [sound] plays its sound.
 */
@Composable
fun ScaledVideo(path: String, fit: VideoFit, sound: Boolean, modifier: Modifier = Modifier, loop: Boolean = true,
                onEnd: (() -> Unit)? = null, part: Int = 0, stretchWithin: Float = 1f,
                onStart: (() -> Unit)? = null, onFail: (() -> Unit)? = null, cut: android.graphics.RectF? = null) {
    androidx.compose.runtime.key(path) {
        val holder = remember { arrayOfNulls<MediaPlayer>(1) }
        val state = remember { VideoState() }
        // This kind of view keeps its picture when the app is left, and the video in it went on unseen, with the screen off
        // too: it waits until it can be seen again.
        val owner = androidx.lifecycle.compose.LocalLifecycleOwner.current
        DisposableEffect(owner) {
            val watch = androidx.lifecycle.LifecycleEventObserver { _, e ->
                if (e == androidx.lifecycle.Lifecycle.Event.ON_STOP) {
                    state.away = true
                    if (state.ready) runCatching { holder[0]?.let { if (it.isPlaying) { it.pause(); state.held = true } } }
                } else if (e == androidx.lifecycle.Lifecycle.Event.ON_START) {
                    state.away = false
                    if (state.held) { state.held = false; runCatching { holder[0]?.start() } }
                }
            }
            owner.lifecycle.addObserver(watch)
            onDispose { owner.lifecycle.removeObserver(watch) }
        }
        AndroidView(modifier = modifier, factory = { ctx ->
            TextureView(ctx).apply {
                var vw = 0; var vh = 0; var shown = false
                fun apply() {
                    if (vw == 0 || vh == 0 || width == 0 || height == 0) return
                    val m = Matrix()
                    // [cut]: that part of the video fills the view ([VideoShape]: without the black bars recorded in it).
                    if (cut != null) { m.setRectToRect(android.graphics.RectF(cut.left * width, cut.top * height, cut.right * width, cut.bottom * height),
                        android.graphics.RectF(0f, 0f, width.toFloat(), height.toFloat()), Matrix.ScaleToFit.FILL); setTransform(m); return }
                    val sx = width.toFloat() / vw; val sy = height.toFloat() / vh
                    // [stretchWithin]: a video near the view's shape (a 4:3 game on a 16:9 TV) is stretched to fill it.
                    val ratio = sy / sx
                    if (part == 0 && stretchWithin > 1f && ratio < stretchWithin && ratio > 1f / stretchWithin) { setTransform(m); return }
                    when (fit) {
                        // The texture is stretched to the view by default: undo that on one axis.
                        // [part] 1 / 2: only the top / bottom half of the video (a DS's two screens, one in each).
                        VideoFit.STRETCH -> when (part) {
                            1 -> m.setScale(1f, 2f, 0f, 0f)
                            2 -> m.setScale(1f, 2f, 0f, height.toFloat())
                            else -> Unit
                        }
                        VideoFit.FIT -> { val s = minOf(sx, sy); m.setScale(s / sx, s / sy, width / 2f, height / 2f) }
                        VideoFit.CROP -> { val s = maxOf(sx, sy); m.setScale(s / sx, s / sy, width / 2f, height / 2f) }
                    }
                    setTransform(m)
                }
                addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> apply() }
                surfaceTextureListener = object : TextureView.SurfaceTextureListener {
                    override fun onSurfaceTextureAvailable(st: SurfaceTexture, w: Int, h: Int) {
                        runCatching {
                            val mp = MediaPlayer()
                            holder[0] = mp
                            mp.setDataSource(path)
                            mp.setSurface(Surface(st))
                            mp.isLooping = loop
                            if (!loop) mp.setOnCompletionListener { onEnd?.invoke() }
                            mp.setOnVideoSizeChangedListener { _, a, b -> vw = a; vh = b; apply() }
                            mp.setOnPreparedListener { p -> if (!sound) p.setVolume(0f, 0f); state.ready = true; if (state.away) state.held = true else p.start() }
                            mp.setOnErrorListener { _, _, _ -> (onFail ?: onEnd)?.invoke(); true }
                            mp.prepareAsync()
                        }
                    }
                    override fun onSurfaceTextureSizeChanged(st: SurfaceTexture, w: Int, h: Int) = apply()
                    override fun onSurfaceTextureDestroyed(st: SurfaceTexture): Boolean {
                        state.ready = false; state.held = false
                        runCatching { holder[0]?.release() }; holder[0] = null; return true
                    }
                    override fun onSurfaceTextureUpdated(st: SurfaceTexture) { if (!shown) { shown = true; onStart?.invoke() } }
                }
            }
        }, onRelease = { runCatching { holder[0]?.release() }; holder[0] = null })
    }
}
