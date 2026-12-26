package app.retrotracks

import android.graphics.Matrix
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

// A game's video on the screen.

/** How a video fills its frame. */
enum class VideoFit(val label: String) { FIT("Fit"), STRETCH("Stretch"), CROP("Crop centre") }

/** Where a [ScaledVideo]'s player is: prepared, the app out of sight, and paused because of that. */
private class VideoState { var ready = false; var away = false; var held = false }

/**
 * A looping game video scaled to its frame: [fit] shows all of it, stretch fills the frame, crop fills it from the
 * centre. [sound] plays its sound.
 */
@Composable
fun ScaledVideo(path: String, fit: VideoFit, sound: Boolean, modifier: Modifier = Modifier, loop: Boolean = true,
                onEnd: (() -> Unit)? = null, part: Int = 0, stretchWithin: Float = 1f,
                onStart: (() -> Unit)? = null, onFail: (() -> Unit)? = null) {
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
