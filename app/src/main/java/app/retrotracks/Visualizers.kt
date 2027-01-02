package app.retrotracks

import android.content.Context
import android.graphics.Bitmap
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectHorizontalDragGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.selection.toggleable
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.material.icons.filled.KeyboardArrowUp
import androidx.compose.material3.Checkbox
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.snapshotFlow
import androidx.compose.runtime.withFrameNanos
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.FilterQuality
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalLifecycleOwner
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.isActive
import kotlinx.coroutines.withContext
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.ln
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sin
import kotlin.math.sqrt
import android.view.KeyEvent as AKey

// ---- what the music sounds like right now ------------------------------------------------------------------------------

/**
 * The music as the visualizers see it, made new each frame from the samples being heard: 32 bands from the lowest notes
 * to the highest (0 to 1, the louder the higher, each band evened out by how loud it has lately been), the wave, the
 * loudness, and a beat when the low notes jump.
 */
class SoundFrame {
    val bands = FloatArray(BANDS)
    val wave = FloatArray(256)
    var level = 0f; private set
    var bass = 0f; private set
    var mid = 0f; private set
    var treble = 0f; private set
    /** A beat in this frame (the low notes jumped). */
    var beat = false; private set
    /** 1 at a beat, falling to 0 over half a second. */
    var pulse = 0f; private set
    var playing = false; private set
    /** Seconds since the visualizer started. */
    var time = 0f; private set
    /** Beats a minute, roughly, from the time between the last beats. */
    var tempo = 120f; private set

    private val n = 2048
    private val samples = FloatArray(n)
    private val re = FloatArray(n)
    private val im = FloatArray(n)
    private val window = FloatArray(n) { (0.5 - 0.5 * cos(2 * PI * it / (n - 1))).toFloat() }
    private val loud = FloatArray(BANDS) { 0.05f }          // how loud each band has been lately
    private val raw = FloatArray(BANDS)
    private var bassAvg = 0f
    private var sinceBeat = 10f
    private var rate = 44100

    /** [n] numbers for [count] columns: the 32 bands spread or gathered. */
    fun bandsOf(count: Int, into: FloatArray = FloatArray(count)): FloatArray {
        for (i in 0 until count) {
            val a = i * BANDS / count.toFloat(); val b = (i + 1) * BANDS / count.toFloat()
            var s = 0f; var w = 0f; var k = a
            while (k < b - 1e-4f) {
                val j = k.toInt().coerceAtMost(BANDS - 1); val step = min(b, (j + 1).toFloat()) - k
                s += bands[j] * step; w += step; k += step
            }
            into[i] = if (w > 0f) s / w else bands[min(BANDS - 1, a.toInt())]
        }
        return into
    }

    fun update(dt: Float) {
        time += dt
        val r = SoundtrackPlayer.heard(samples)
        playing = r > 0
        beat = false
        if (!playing) {
            // Settles: everything sinks back.
            for (i in 0 until BANDS) bands[i] = max(0f, bands[i] - dt * 1.6f)
            for (i in wave.indices) wave[i] *= 0.85f
            level = max(0f, level - dt * 1.5f); bass = max(0f, bass - dt * 1.5f); mid = max(0f, mid - dt * 1.5f); treble = max(0f, treble - dt * 1.5f)
            pulse = max(0f, pulse - dt * 2f)
            return
        }
        rate = r
        // The wave: the newest samples from where the sound last rose through zero (so a held note stands still, like
        // an oscilloscope's trigger), evened out to fill the height.
        var start = n - wave.size
        var i = n - wave.size
        while (i > n - wave.size - 700) {
            if (samples[i - 2] + samples[i - 1] < 0f && samples[i] + samples[i + 1] >= 0f) { start = i; break }
            i--
        }
        var peak = 0.02f
        for (k in start until start + wave.size) peak = max(peak, abs(samples[k]))
        for (k in wave.indices) wave[k] = samples[start + k] / peak
        // The bands: an FFT of the newest 2048 samples.
        for (i in 0 until n) { re[i] = samples[i] * window[i]; im[i] = 0f }
        fft(re, im)
        var sum = 0f
        for (i in 0 until n) sum += samples[i] * samples[i]
        val rms = sqrt(sum / n)
        val nyquist = rate / 2f
        for (b in 0 until BANDS) {
            val f0 = LOW * Math.pow((HIGH / LOW).toDouble(), b / BANDS.toDouble()).toFloat()
            val f1 = LOW * Math.pow((HIGH / LOW).toDouble(), (b + 1) / BANDS.toDouble()).toFloat()
            val k0 = (f0 / nyquist * (n / 2)).toInt().coerceIn(1, n / 2 - 1)
            val k1 = (f1 / nyquist * (n / 2)).toInt().coerceIn(k0 + 1, n / 2)
            var e = 0f
            for (k in k0 until k1) e = max(e, re[k] * re[k] + im[k] * im[k])
            raw[b] = sqrt(e)
        }
        for (b in 0 until BANDS) {
            // Each band against how loud it has lately been (quiet games move as much as loud ones), with a floor so
            // silence stays still.
            val v = raw[b]
            loud[b] = max(v, loud[b] * (1f - dt * 0.35f)).coerceAtLeast(0.6f)
            val x = (ln(1f + 3f * (v / loud[b]).coerceIn(0f, 1f)) / ln(4f)).coerceIn(0f, 1f)
            val target = if (rms < 0.002f) 0f else x
            bands[b] = if (target > bands[b]) bands[b] + (target - bands[b]) * min(1f, dt * 30f) else max(target, bands[b] - dt * 2.2f)
        }
        fun avg(a: Int, b: Int): Float { var s = 0f; for (i in a until b) s += bands[i]; return s / (b - a) }
        bass = avg(0, 6); mid = avg(6, 20); treble = avg(20, BANDS)
        level = (rms * 4f).coerceIn(0f, 1f).let { if (it > level) it else max(it, level - dt * 1.2f) }
        // A beat: the low notes well above their recent average, not too soon after the last one.
        var lowNow = 0f
        for (i in 0 until 5) lowNow += raw[i] / loud[i]
        lowNow /= 5f
        sinceBeat += dt
        if (lowNow > bassAvg * 1.35f + 0.04f && lowNow > 0.25f && sinceBeat > 0.24f) {
            beat = true
            if (sinceBeat < 2f) tempo = (tempo * 0.8f + 60f / sinceBeat * 0.2f).coerceIn(60f, 200f)
            sinceBeat = 0f; pulse = 1f
        } else pulse = max(0f, pulse - dt * 2f)
        bassAvg += (lowNow - bassAvg) * min(1f, dt * 3f)
    }

    companion object {
        const val BANDS = 32
        private const val LOW = 40f
        private const val HIGH = 14000f

        /** An in-place radix-2 FFT ([re].size a power of two). */
        fun fft(re: FloatArray, im: FloatArray) {
            val n = re.size
            var j = 0
            for (i in 1 until n) {
                var bit = n shr 1
                while (j and bit != 0) { j = j xor bit; bit = bit shr 1 }
                j = j xor bit
                if (i < j) { var t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t }
            }
            var len = 2
            while (len <= n) {
                val ang = -2 * PI / len
                val wr = cos(ang).toFloat(); val wi = sin(ang).toFloat()
                var i = 0
                while (i < n) {
                    var cr = 1f; var ci = 0f
                    for (k in 0 until len / 2) {
                        val ar = re[i + k]; val ai = im[i + k]
                        val br = re[i + k + len / 2] * cr - im[i + k + len / 2] * ci
                        val bi = re[i + k + len / 2] * ci + im[i + k + len / 2] * cr
                        re[i + k] = ar + br; im[i + k] = ai + bi
                        re[i + k + len / 2] = ar - br; im[i + k + len / 2] = ai - bi
                        val nr = cr * wr - ci * wi; ci = cr * wi + ci * wr; cr = nr
                    }
                    i += len
                }
                len = len shl 1
            }
        }
    }
}

// ---- a small picture drawn pixel by pixel -------------------------------------------------------------------------------

/** A [w] × [h] picture of whole pixels, blown up without smoothing. Colours are 0xRRGGBB (always opaque). */
class Pixels(val w: Int, val h: Int) {
    val px = IntArray(w * h)
    val bitmap: Bitmap = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
    val image = bitmap.asImageBitmap()

    fun clear(c: Int) = px.fill(c or OPAQUE)
    fun set(x: Int, y: Int, c: Int) { if (x in 0 until w && y in 0 until h) px[y * w + x] = c or OPAQUE }
    fun get(x: Int, y: Int): Int = if (x in 0 until w && y in 0 until h) px[y * w + x] and 0xFFFFFF else 0
    /** A filled box from ([x0], [y0]) to ([x1], [y1]), both corners included. */
    fun rect(x0: Int, y0: Int, x1: Int, y1: Int, c: Int) {
        val a = max(0, min(x0, x1)); val b = min(w - 1, max(x0, x1)); val t = max(0, min(y0, y1)); val u = min(h - 1, max(y0, y1))
        if (a > b || t > u) return
        val cc = c or OPAQUE
        for (y in t..u) { val row = y * w; for (x in a..b) px[row + x] = cc }
    }
    fun frame(x0: Int, y0: Int, x1: Int, y1: Int, c: Int) { rect(x0, y0, x1, y0, c); rect(x0, y1, x1, y1, c); rect(x0, y0, x0, y1, c); rect(x1, y0, x1, y1, c) }
    fun line(x0: Int, y0: Int, x1: Int, y1: Int, c: Int) {
        var x = x0; var y = y0
        val dx = abs(x1 - x0); val dy = -abs(y1 - y0); val sx = if (x0 < x1) 1 else -1; val sy = if (y0 < y1) 1 else -1
        var err = dx + dy
        while (true) {
            set(x, y, c)
            if (x == x1 && y == y1) break
            val e2 = 2 * err
            if (e2 >= dy) { err += dy; x += sx }
            if (e2 <= dx) { err += dx; y += sy }
        }
    }
    fun disc(cx: Int, cy: Int, r: Int, c: Int) { for (y in -r..r) { val half = sqrt((r * r - y * y).toFloat()).toInt(); rect(cx - half, cy + y, cx + half, cy + y, c) } }
    /** Mixes [c] into the pixel by [a] (0 to 1). */
    fun blend(x: Int, y: Int, c: Int, a: Float) {
        if (x !in 0 until w || y !in 0 until h) return
        val o = px[y * w + x]
        px[y * w + x] = mix(o, c, a) or OPAQUE
    }
    fun sprite(x: Int, y: Int, s: Sprite, colours: IntArray, flip: Boolean = false) {
        for (r in 0 until s.h) for (k in 0 until s.w) {
            val v = s.at(if (flip) s.w - 1 - k else k, r)
            if (v > 0 && v <= colours.size) set(x + k, y + r, colours[v - 1])
        }
    }
    /** Small 3 × 5 letters (capitals, figures and a few signs). */
    fun text(x: Int, y: Int, s: String, c: Int) {
        var cx = x
        for (ch in s.uppercase()) {
            val g = FONT[ch] ?: FONT[' ']!!
            for (r in 0 until 5) for (k in 0 until 3) if (g[r * 3 + k] == 'X') set(cx + k, y + r, c)
            cx += 4
        }
    }
    fun upload() = bitmap.setPixels(px, 0, w, 0, 0, w, h)

    companion object {
        const val OPAQUE = -0x1000000
        fun mix(a: Int, b: Int, t: Float): Int {
            val u = t.coerceIn(0f, 1f)
            val r = ((a shr 16 and 255) + ((b shr 16 and 255) - (a shr 16 and 255)) * u).toInt()
            val g = ((a shr 8 and 255) + ((b shr 8 and 255) - (a shr 8 and 255)) * u).toInt()
            val bl = ((a and 255) + ((b and 255) - (a and 255)) * u).toInt()
            return (r shl 16) or (g shl 8) or bl
        }
        private val FONT: Map<Char, String> = mapOf(
            '0' to "XXXX.XX.XX.XXXX", '1' to ".X.XX..X..X.XXX", '2' to "XXX..XXXXX..XXX", '3' to "XXX..X.XX..XXXX",
            '4' to "X.XX.XXXX..X..X", '5' to "XXXX..XXX..XXXX", '6' to "XXXX..XXXX.XXXX", '7' to "XXX..X.X..X..X.",
            '8' to "XXXX.XXXXX.XXXX", '9' to "XXXX.XXXX..XXXX", 'A' to ".X.X.XXXXX.XX.X", 'B' to "XX.X.XXX.X.XXX.",
            'C' to ".XXX..X..X...XX", 'D' to "XX.X.XX.XX.XXX.", 'E' to "XXXX..XX.X..XXX", 'F' to "XXXX..XX.X..X..",
            'G' to ".XXX..X.XX.X.XX", 'H' to "X.XX.XXXXX.XX.X", 'I' to "XXX.X..X..X.XXX", 'J' to "..X..X..XX.X.X.",
            'K' to "X.XX.XXX.X.XX.X", 'L' to "X..X..X..X..XXX", 'M' to "X.XXXXXXXX.XX.X", 'N' to "XX.X.XX.XX.XX.X",
            'O' to ".X.X.XX.XX.X.X.", 'P' to "XX.X.XXX.X..X..", 'Q' to ".X.X.XX.XXX..XX", 'R' to "XX.X.XXX.X.XX.X",
            'S' to ".XXX...X...XXX.", 'T' to "XXX.X..X..X..X.", 'U' to "X.XX.XX.XX.XXXX", 'V' to "X.XX.XX.XX.X.X.",
            'W' to "X.XX.XXXXXXXX.X", 'X' to "X.XX.X.X.X.XX.X", 'Y' to "X.XX.X.X..X..X.", 'Z' to "XXX..X.X.X..XXX",
            ' ' to "...............", '-' to "......XXX......", ':' to "....X.....X....", '.' to "............X..",
            '/' to "..X..X.X.X..X..", '+' to "....X.XXX.X....", '!' to ".X..X..X.....X.",
        )
    }
}

/** A small picture given as rows of letters: '.' is see-through, '1' to '9' pick the colour of that number. */
class Sprite(vararg rows: String) {
    val h = rows.size
    val w = rows.maxOf { it.length }
    private val data = IntArray(w * h).also { d -> rows.forEachIndexed { r, s -> s.forEachIndexed { k, ch -> d[r * w + k] = if (ch in '1'..'9') ch - '0' else 0 } } }
    fun at(x: Int, y: Int) = data[y * w + x]
}

// ---- the visualizers --------------------------------------------------------------------------------------------------

/**
 * One visualizer. Most draw into a small [Pixels] picture each frame ([w] × [h], each pixel [aspect] times as wide as
 * high), blown up to fill the picture's place; a few draw straight onto the canvas instead ([vector]).
 */
abstract class Visualizer {
    abstract val id: String
    open val w = 180
    open val h = 180
    open val aspect = 1f
    /** Colour around the picture where the blown-up pixels don't reach. */
    open val edge = 0x000000
    /** Draws on the canvas instead of into pixels. */
    open val vector = false
    /** Pictures a second it needs at most (fewer when the setting says so). */
    open val most = 60
    abstract fun step(s: SoundFrame, dt: Float)
    open fun paint(p: Pixels) {}
    open fun DrawScope.draw(s: SoundFrame) {}
    /** Drawn over the blown-up pixels ([scale] screen pixels a picture pixel, the picture at [at]). */
    open fun DrawScope.over(scale: Float, at: Offset) {}
    /** The game the music is from, for visualizers that show its art. */
    open fun album(context: Context, a: Soundtrack) {}
}

object Visualizers {
    class Kind(val id: String, val name: String, val make: () -> Visualizer)
    val all: List<Kind> = listOf(
        Kind("pocket", "Green Screen") { GreenScreenViz() },
        Kind("bars", "Pixel Bars") { PixelBarsViz() },
        Kind("rocks", "Rock Field") { RockFieldViz() },
        Kind("formation", "Formation") { FormationViz() },
        Kind("bricks", "Brick Breaker") { BrickBreakerViz() },
        Kind("blocks", "Block Drop") { BlockDropViz() },
        Kind("jungle", "Jungle Run") { JungleRunViz() },
        Kind("horizon", "Horizon") { HorizonViz() },
        Kind("scope", "Pocket Scope") { PocketScopeViz() },
        Kind("fire", "Pixel Fire") { PixelFireViz() },
        Kind("lanes", "Chip Lanes") { ChipLanesViz() },
        Kind("mosaic", "Cover Mosaic") { CoverMosaicViz() },
    )
    fun kind(id: String?) = all.firstOrNull { it.id == id }

    /** What the picture on Now playing shows. */
    enum class Show(val label: String) { COVER("Box art"), VISUALIZER("Visualizer"), VIDEO("Game video") }
    enum class NewSong(val label: String) { SAME("Keep it"), NEXT("The next one"), RANDOM("A random one") }

    private fun p(c: Context) = Soundtracks.prefs(c)
    /** The user's order (user, 27 Dec): Now playing shows the first of these the game has. */
    fun order(c: Context): List<Show> {
        val said = p(c).getString("viz_order", null)?.split(',')?.mapNotNull { n -> Show.entries.firstOrNull { it.name == n } }?.distinct()
        // (Before there was an order: the picture picked last goes first.)
            ?: listOfNotNull(runCatching { Show.valueOf(p(c).getString("viz_show", null) ?: "") }.getOrNull())
        return said + ORDER.filter { it !in said }
    }
    fun setOrder(c: Context, v: List<Show>) = p(c).edit().putString("viz_order", v.joinToString(",") { it.name }).remove("viz_picked").apply()
    /** What was picked on Now playing itself: it stays for the next songs, and goes before the order (user, 31 Dec). */
    fun picked(c: Context): Show? = p(c).getString("viz_picked", null)?.let { n -> Show.entries.firstOrNull { it.name == n } }
    fun setPicked(c: Context, v: Show) = p(c).edit().putString("viz_picked", v.name).apply()
    val ORDER = listOf(Show.COVER, Show.VIDEO, Show.VISUALIZER)
    fun chosen(c: Context): String = p(c).getString("viz_id", null)?.takeIf { kind(it) != null } ?: all.first().id
    fun setChosen(c: Context, id: String) = p(c).edit().putString("viz_id", id).apply()
    fun off(c: Context): Set<String> = p(c).getStringSet("viz_off", null)?.toSet().orEmpty()
    fun setOff(c: Context, v: Set<String>) = p(c).edit().putStringSet("viz_off", v).apply()
    /** The visualizers in the rotation (all of them when every one was unticked). */
    fun rotation(c: Context): List<Kind> = all.filter { it.id !in off(c) }.ifEmpty { all }
    fun newSong(c: Context) = runCatching { NewSong.valueOf(p(c).getString("viz_new_song", null) ?: "") }.getOrDefault(NewSong.SAME)
    fun setNewSong(c: Context, v: NewSong) = p(c).edit().putString("viz_new_song", v.name).apply()
    fun matchConsole(c: Context) = p(c).getBoolean("viz_match", false)
    fun setMatchConsole(c: Context, v: Boolean) = p(c).edit().putBoolean("viz_match", v).apply()
    fun crt(c: Context) = p(c).getBoolean("viz_crt", false)
    fun setCrt(c: Context, v: Boolean) = p(c).edit().putBoolean("viz_crt", v).apply()
    fun fps(c: Context) = p(c).getInt("viz_fps", 60).let { if (it == 30) 30 else 60 }
    fun setFps(c: Context, v: Int) = p(c).edit().putInt("viz_fps", v).apply()
    fun videoInCycle(c: Context) = p(c).getBoolean("viz_video", true)
    fun setVideoInCycle(c: Context, v: Boolean) = p(c).edit().putBoolean("viz_video", v).apply()
    /** Videos without the black bars recorded in them and without black around them ([VideoShape]), box art without its frame: the page's background shows there. */
    fun hideBars(c: Context) = p(c).getBoolean("viz_bars", false)
    fun setHideBars(c: Context, v: Boolean) = p(c).edit().putBoolean("viz_bars", v).apply()

    /** The one that fits a console's music, for Match the console. */
    fun forConsole(system: String): String? = when (system) {
        "gb", "gbc", "pokemini" -> "scope"
        "nes", "fds", "famicom" -> "lanes"
        "snes", "sfc", "genesis", "megadrive", "pce", "pcecd", "segacd", "neogeo", "neocd" -> "horizon"
        "a2600", "a5200", "a7800", "intv", "coleco", "channelf" -> "jungle"
        "arcade", "mame", "fbneo" -> "formation"
        "gba" -> "blocks"
        else -> null
    }

    /** The visualizer for a song of [system] now, from the setting and Match the console. */
    fun current(c: Context, system: String?): String {
        val rot = rotation(c).map { it.id }
        if (matchConsole(c) && system != null) forConsole(system)?.takeIf { it in rot }?.let { return it }
        return chosen(c).takeIf { it in rot } ?: rot.first()
    }

    /** One along in the rotation ([step] 1 next, -1 previous). */
    fun step(c: Context, from: String, step: Int): String {
        val rot = rotation(c)
        val i = rot.indexOfFirst { it.id == from }.coerceAtLeast(0)
        return rot[(i + step).mod(rot.size)].id
    }

    /** The game's video for a soundtrack, when there is one. Not for the main thread. */
    fun videoOf(c: Context, a: Soundtrack): String? = runCatching {
        GameVideos.file(c, a.system, a.game.ifEmpty { a.path })?.path
    }.getOrNull()
}

/** A visualizer drawing, sixty (or thirty) times a second while the music plays; it settles and rests when it stops. */
@Composable
fun VisualizerView(kindId: String, album: Soundtrack?, modifier: Modifier = Modifier) {
    val c = LocalContext.current
    val kind = Visualizers.kind(kindId) ?: Visualizers.all.first()
    val viz = remember(kind.id) { kind.make() }
    val pixels = remember(kind.id) { if (viz.vector) null else Pixels(viz.w, viz.h) }
    val sound = remember(kind.id) { SoundFrame() }
    val crt = remember { Visualizers.crt(c) }
    val fps = remember(kind.id) { min(Visualizers.fps(c), viz.most) }
    var tick by remember { mutableLongStateOf(0L) }
    var started by remember { mutableStateOf(true) }
    val owner = LocalLifecycleOwner.current
    DisposableEffect(owner) {
        val watch = LifecycleEventObserver { _, e ->
            if (e == Lifecycle.Event.ON_START) started = true else if (e == Lifecycle.Event.ON_STOP) started = false
        }
        owner.lifecycle.addObserver(watch)
        started = owner.lifecycle.currentState.isAtLeast(Lifecycle.State.STARTED)
        onDispose { owner.lifecycle.removeObserver(watch) }
    }
    LaunchedEffect(kind.id, album?.id) {
        if (album != null) withContext(Dispatchers.IO) { runCatching { viz.album(c, album) } }
    }
    LaunchedEffect(kind.id, started) {
        if (!started) return@LaunchedEffect
        var last = 0L
        var still = 0f
        val every = 1_000_000_000L / fps - 2_000_000L
        while (isActive) {
            val now = withFrameNanos { it }
            if (last != 0L && now - last < every) continue
            val dt = if (last == 0L) 1f / fps else ((now - last) / 1e9f).coerceIn(0.001f, 0.1f)
            last = now
            sound.update(dt)
            viz.step(sound, dt)
            pixels?.let { viz.paint(it); it.upload() }
            tick++
            // Paused: a few seconds to settle, then it waits for the music.
            still = if (sound.playing) 0f else still + dt
            if (still > 2.5f) { snapshotFlow { SoundtrackPlayer.playing }.first { it }; last = 0L; still = 0f }
        }
    }
    Canvas(modifier) {
        if (tick < 0) return@Canvas   // (read so each new frame is drawn)
        if (pixels == null) { with(viz) { draw(sound) }; if (crt) scanLines(size.height / 180f); return@Canvas }
        drawRect(Color(Pixels.OPAQUE or viz.edge))
        // The largest whole-pixel blow-up that fits (pixels [aspect] times as wide), centred.
        val sy = max(1, min((size.width / (viz.w * viz.aspect)).toInt(), (size.height / viz.h).toInt())).toFloat()
        val sx = sy * viz.aspect
        val dw = viz.w * sx; val dh = viz.h * sy
        val at = Offset(((size.width - dw) / 2f).toInt().toFloat(), ((size.height - dh) / 2f).toInt().toFloat())
        drawImage(pixels.image, srcOffset = IntOffset.Zero, srcSize = IntSize(viz.w, viz.h),
            dstOffset = IntOffset(at.x.toInt(), at.y.toInt()), dstSize = IntSize(dw.toInt(), dh.toInt()), filterQuality = FilterQuality.None)
        with(viz) { over(sy, at) }
        if (crt) scanLines(sy)
    }
}

private fun DrawScope.scanLines(step: Float) {
    if (step < 3f) return
    var y = 0f
    val c = Color(0f, 0f, 0f, 0.28f)
    while (y < size.height) { drawRect(c, Offset(0f, y + step * 0.62f), Size(size.width, step * 0.38f)); y += step }
}

// ---- the picture on Now playing -----------------------------------------------------------------------------------------

/**
 * Now playing's picture: the box art, the game's video or a visualizer. A tap (A with a controller) goes to the next of
 * them, and that one stays for the songs after it too; a game that doesn't have it shows the first of the user's order it
 * has. On a visualizer a swipe (left / right with a controller) changes it. Its name and place show for a moment after a change.
 */
@Composable
fun NowPlayingPicture(album: Soundtrack, songId: Long, modifier: Modifier, focus: Modifier, cover: @Composable BoxScope.() -> Unit) {
    val c = LocalContext.current
    var vizId by remember { mutableStateOf(Visualizers.current(c, album.system)) }
    var label by remember { mutableIntStateOf(0) }      // counts up to show the name again
    var bySong by remember { mutableStateOf(false) }    // ... at a new song: only a visualizer says its name by itself
    val order = remember { Visualizers.order(c) }
    // What this game has. Until that is read (a moment, at a new game) the picture stays what it was.
    val has by produceState<GamePictures?>(null, album.id) {
        value = withContext(Dispatchers.IO) {
            val v = if (Visualizers.videoInCycle(c)) Visualizers.videoOf(c, album) else null
            GamePictures(album.id, runCatching { SoundtrackArt.file(c, album) }.getOrNull() != null, v,
                if (Visualizers.hideBars(c)) v?.let { VideoShape.of(it) } else null)
        }
    }
    val video = has?.takeIf { it.album == album.id }?.video
    val there = has?.takeIf { it.album == album.id }?.let { h ->
        order.filter { it == Visualizers.Show.VISUALIZER || it == Visualizers.Show.COVER && h.art || it == Visualizers.Show.VIDEO && h.video != null } }
    var picked by remember { mutableStateOf(Visualizers.picked(c)) }
    var before by remember { mutableStateOf<Visualizers.Show?>(null) }
    val shown = if (there == null) before ?: (picked ?: order.first()).takeIf { it != Visualizers.Show.VIDEO } ?: Visualizers.Show.COVER
        else picked?.takeIf { it in there } ?: there.first()
    LaunchedEffect(shown) { before = shown }
    val videoOk = video != null
    fun put(s: Visualizers.Show) { picked = s; Visualizers.setPicked(c, s); bySong = false; label++ }
    // A new song: keep the visualizer, take the next or a random one (Visualizer settings); Match the console goes first.
    var lastSong by remember { mutableLongStateOf(songId) }
    LaunchedEffect(songId, album.system) {
        if (songId == lastSong) return@LaunchedEffect
        lastSong = songId
        val rot = Visualizers.rotation(c)
        val matched = if (Visualizers.matchConsole(c)) Visualizers.forConsole(album.system)?.takeIf { id -> rot.any { it.id == id } } else null
        vizId = matched ?: when (Visualizers.newSong(c)) {
            Visualizers.NewSong.SAME -> Visualizers.current(c, album.system)
            Visualizers.NewSong.NEXT -> Visualizers.step(c, vizId, 1).also { Visualizers.setChosen(c, it) }
            Visualizers.NewSong.RANDOM -> (rot.filter { it.id != vizId }.ifEmpty { rot }).random().id.also { Visualizers.setChosen(c, it) }
        }
        if (shown == Visualizers.Show.VISUALIZER) { bySong = true; label++ }
    }
    fun next() {
        val all = there ?: return
        put(all[(all.indexOf(shown) + 1).mod(all.size)])
    }
    fun change(step: Int) {
        if (shown != Visualizers.Show.VISUALIZER) return
        vizId = Visualizers.step(c, vizId, step); Visualizers.setChosen(c, vizId); bySong = false; label++
    }
    // The Start menu's choices reach here through these.
    DisposableEffect(album.id, there) {
        PictureControl.next = ::next
        PictureControl.change = ::change
        PictureControl.set = ::put
        PictureControl.pick = { id -> vizId = id; Visualizers.setChosen(c, id); put(Visualizers.Show.VISUALIZER) }
        onDispose { PictureControl.next = null; PictureControl.change = null; PictureControl.set = null; PictureControl.pick = null }
    }
    PictureControl.showing = shown; PictureControl.vizId = vizId; PictureControl.there = there.orEmpty()
    val density = LocalDensity.current
    val shape = RoundedCornerShape(12.dp)
    Box(modifier.then(focus).clip(shape)
        .onPreviewKeyEvent { e ->
            val code = e.nativeKeyEvent.keyCode
            if (shown != Visualizers.Show.VISUALIZER || (code != AKey.KEYCODE_DPAD_LEFT && code != AKey.KEYCODE_DPAD_RIGHT)) return@onPreviewKeyEvent false
            if (e.type == KeyEventType.KeyDown) change(if (code == AKey.KEYCODE_DPAD_LEFT) -1 else 1)
            true
        }
        .pointerInput(shown) {
            var drag = 0f
            val far = with(density) { 56.dp.toPx() }
            detectHorizontalDragGestures(onDragStart = { drag = 0f }, onDragEnd = {
                if (abs(drag) > far) change(if (drag < 0) 1 else -1)
            }) { _, d -> drag += d }
        }
        .clickable(onClickLabel = tr("Change the picture")) { next() }) {
        when (shown) {
            Visualizers.Show.COVER -> cover()
            Visualizers.Show.VISUALIZER -> VisualizerView(vizId, album, Modifier.fillMaxSize())
            // (With Hide black bars: as large as its picture allows, without black around it. Its place keeps its size, so nothing else moves.)
            Visualizers.Show.VIDEO -> video?.let { v ->
                val s = has?.shape
                if (s != null) ScaledVideo(v, VideoFit.STRETCH, sound = false, modifier = Modifier.align(Alignment.Center).aspectRatio(s.ratio).clip(shape), cut = s.cut)
                else Box(Modifier.fillMaxSize().background(Color.Black)) { ScaledVideo(v, VideoFit.FIT, sound = false, modifier = Modifier.fillMaxSize()) }
            }
        }
        PictureLabel(if (bySong && shown != Visualizers.Show.VISUALIZER) 0 else label, shown, vizId, videoOk, ::change)
    }
}

/** What a game has for the picture on Now playing. */
private class GamePictures(val album: Long, val art: Boolean, val video: String?, val shape: VideoShape?)

/** The name and the dots, shown for two seconds after a change. */
@Composable
private fun BoxScope.PictureLabel(label: Int, shown: Visualizers.Show, vizId: String, videoOk: Boolean, change: (Int) -> Unit) {
    val c = LocalContext.current
    var visible by remember { mutableStateOf(false) }
    LaunchedEffect(label) { if (label == 0) { visible = false; return@LaunchedEffect }; visible = true; delay(2200); visible = false }
    AnimatedVisibility(visible, Modifier.align(Alignment.BottomCenter).padding(bottom = 10.dp), enter = fadeIn(), exit = fadeOut()) {
        Column(horizontalAlignment = Alignment.CenterHorizontally) {
            val rot = Visualizers.rotation(c)
            val name = when (shown) {
                Visualizers.Show.COVER -> tr("Box art")
                Visualizers.Show.VIDEO -> tr("Game video")
                Visualizers.Show.VISUALIZER -> tr(Visualizers.kind(vizId)?.name ?: "")
            }
            Row(Modifier.height(36.dp).clip(CircleShape).background(Color(0xA6000000)).padding(horizontal = 6.dp), verticalAlignment = Alignment.CenterVertically) {
                if (shown == Visualizers.Show.VISUALIZER) Text("◀", Modifier.clip(CircleShape).clickable { change(-1) }.padding(horizontal = 10.dp, vertical = 6.dp), color = Color.White)
                else Spacer(Modifier.width(12.dp))
                Text(name, color = Color.White, fontWeight = FontWeight.SemiBold, maxLines = 1, overflow = TextOverflow.Ellipsis)
                if (shown == Visualizers.Show.VISUALIZER) Text("▶", Modifier.clip(CircleShape).clickable { change(1) }.padding(horizontal = 10.dp, vertical = 6.dp), color = Color.White)
                else Spacer(Modifier.width(12.dp))
            }
            if (shown == Visualizers.Show.VISUALIZER && rot.size > 1) Row(Modifier.padding(top = 6.dp), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                rot.forEach { k ->
                    val on = k.id == vizId
                    Box(Modifier.size(if (on) 9.dp else 6.dp).clip(CircleShape).background(if (on) MaterialTheme.colorScheme.primary else Color(0x99FFFFFF)))
                }
            }
        }
    }
}

/** Lets the Start menu of Now playing change the picture. */
object PictureControl {
    var next: (() -> Unit)? = null
    var change: ((Int) -> Unit)? = null
    var set: ((Visualizers.Show) -> Unit)? = null
    var pick: ((String) -> Unit)? = null
    var showing = Visualizers.Show.COVER
    var vizId = ""
    /** What the game playing has, in the user's order. */
    var there: List<Visualizers.Show> = emptyList()

    /** The Start menu's rows for the picture. */
    fun menu(): List<NavItem> {
        if (set == null) return emptyList()
        val rows = mutableListOf(navChoice("Picture", there.ifEmpty { listOf(showing) }, showing, { it.label }) { set?.invoke(it) })
        val kinds = Visualizers.all
        rows += navChoice("Visualizer", kinds, kinds.firstOrNull { it.id == vizId } ?: kinds.first(), { it.name }) { pick?.invoke(it.id) }
        return rows
    }
}

// ---- Visualizer settings ------------------------------------------------------------------------------------------------

/** Soundtrack settings → Playing: which picture Now playing shows first, moved up and down with arrows. */
@Composable
fun PictureOrderRow() {
    val c = LocalContext.current
    var order by remember { mutableStateOf(Visualizers.order(c)) }
    fun move(s: Visualizers.Show, by: Int) {
        val i = order.indexOf(s); val to = i + by
        if (to !in order.indices) return
        order = order.toMutableList().apply { add(to, removeAt(i)) }
        Visualizers.setOrder(c, order)
    }
    Column(Modifier.fillMaxWidth().padding(horizontal = 10.dp, vertical = 8.dp)) {
        Text(tr("Picture on Now playing"), style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.Bold)
        Text(tr("The first one the game has. One you pick on Now playing goes first."), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        order.forEachIndexed { i, s ->
            // (By its name: the highlight goes along with the one being moved.)
            key(s) {
                Row(Modifier.fillMaxWidth().padding(start = 12.dp), verticalAlignment = Alignment.CenterVertically) {
                    Text("${i + 1}", Modifier.width(26.dp), style = MaterialTheme.typography.bodyLarge, fontWeight = FontWeight.Bold, color = MaterialTheme.colorScheme.primary)
                    Text(tr(s.label), Modifier.weight(1f), style = MaterialTheme.typography.bodyLarge, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    RoundButton(Icons.Filled.KeyboardArrowUp, tr("Move {1} up", tr(s.label)), 44.dp, Modifier.alpha(if (i > 0) 1f else 0.35f)) { move(s, -1) }
                    Spacer(Modifier.width(6.dp))
                    RoundButton(Icons.Filled.KeyboardArrowDown, tr("Move {1} down", tr(s.label)), 44.dp, Modifier.alpha(if (i < order.lastIndex) 1f else 0.35f)) { move(s, 1) }
                }
            }
        }
    }
}

/** Soundtrack settings → Visualizers: which are in the rotation, what a new song does, and how they look. */
@Composable
fun VisualizerSettingsScreen(shell: Shell) {
    val c = LocalContext.current
    var off by remember { mutableStateOf(Visualizers.off(c)) }
    var newSong by remember { mutableStateOf(Visualizers.newSong(c)) }
    var match by remember { mutableStateOf(Visualizers.matchConsole(c)) }
    var crt by remember { mutableStateOf(Visualizers.crt(c)) }
    var fps by remember { mutableIntStateOf(Visualizers.fps(c)) }
    var video by remember { mutableStateOf(Visualizers.videoInCycle(c)) }
    var bars by remember { mutableStateOf(Visualizers.hideBars(c)) }
    val switch = listOf("off" to tr("Off"), "on" to tr("On"))
    fun onOff(v: Boolean) = if (v) "on" else "off"
    Column(Modifier.fillMaxSize()) {
        TopBar(tr("Visualizers"), shell::back)
        WrapColumn(contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp)) {
            item {
                Text(tr("Tap the picture on Now playing (or A) for the next one. Swipe changes the visualizer."),
                    Modifier.padding(horizontal = 10.dp, vertical = 4.dp), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            item {
                ChoiceRow(tr("A new song"), Visualizers.NewSong.entries.map { it.name to tr(it.label) }, newSong.name, default = Visualizers.NewSong.SAME.name, inset = false,
                    note = tr("What the visualizer does when the next song starts.")) {
                    newSong = Visualizers.NewSong.valueOf(it); Visualizers.setNewSong(c, newSong)
                }
            }
            item {
                ChoiceRow(tr("Match the console"), switch, onOff(match), default = "off", inset = false,
                    note = tr("Starts the visualizer that suits the game's console.")) {
                    match = it == "on"; Visualizers.setMatchConsole(c, match)
                }
            }
            item {
                ChoiceRow(tr("Game videos"), switch, onOff(video), default = "on", inset = false,
                    note = tr("Without its sound. Scrape games gets the videos.")) {
                    video = it == "on"; Visualizers.setVideoInCycle(c, video)
                }
            }
            item {
                ChoiceRow(tr("Hide black bars"), switch, onOff(bars), default = "off", inset = false,
                    note = tr("Videos and box art without a frame.")) {
                    bars = it == "on"; Visualizers.setHideBars(c, bars)
                }
            }
            item {
                ChoiceRow(tr("CRT lines"), switch, onOff(crt), default = "off", inset = false, note = tr("More lines, over the visualizers only.")) {
                    crt = it == "on"; Visualizers.setCrt(c, crt)
                }
            }
            item {
                ChoiceRow(tr("Smoothness"), listOf("60" to tr("60 a second"), "30" to tr("30 a second")), fps.toString(), default = "60", inset = false,
                    note = tr("Pictures a second. 30 saves battery.")) {
                    fps = it.toInt(); Visualizers.setFps(c, fps)
                }
            }
            item { SettingsGroup(tr("In the rotation")) }
            Visualizers.all.forEach { k ->
                item(key = k.id) {
                    val on = k.id !in off
                    val shape = RoundedCornerShape(10.dp)
                    Row(Modifier.fillMaxWidth().focusRing(shape, zoom = false).clip(shape)
                        .toggleable(value = on, role = androidx.compose.ui.semantics.Role.Checkbox) {
                            off = if (on) off + k.id else off - k.id
                            if (off.size >= Visualizers.all.size) off = off - k.id   // one stays in
                            Visualizers.setOff(c, off)
                        }.padding(end = 10.dp, top = 2.dp, bottom = 2.dp), verticalAlignment = Alignment.CenterVertically) {
                        Checkbox(on, null, Modifier.padding(end = 2.dp))
                        Column(Modifier.weight(1f)) {
                            Text(tr(k.name), style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.Bold)
                            Text(tr(VIZ_NOTES[k.id].orEmpty()), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant,
                                maxLines = 2, overflow = TextOverflow.Ellipsis)
                        }
                    }
                }
            }
        }
    }
}

private val VIZ_NOTES = mapOf(
    "bars" to "Chunky LED bars, green to yellow to red, with peaks that fall back.",
    "rocks" to "Rocks swell with the bass; the ship fires on the beat.",
    "formation" to "Rows of pixel aliens, a column for each band: loud columns hop and glow.",
    "bricks" to "Bricks light up to the music; the ball bounces on the beat.",
    "blocks" to "Blocks fall and stack to the music; full rows flash and clear.",
    "pocket" to "A grey handheld with a slow green screen; its keys press on the beat.",
    "jungle" to "An explorer swings over pits and jumps rolling stones.",
    "horizon" to "A 16-bit sunset: the sun's stripes follow the music, the mountains are the wave.",
    "scope" to "A four-green handheld screen: the wave over a bar meter.",
    "fire" to "Pixel fire: flames climb higher where the music is louder.",
    "lanes" to "A lane each for low, middle and high notes and the drums.",
    "mosaic" to "The game's own cover in big tiles, rings rippling out on the beat.",
)
