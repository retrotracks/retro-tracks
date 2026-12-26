package app.retrotracks

import android.content.Context
import android.util.Log
import app.retrotracks.music.OpenAlbum
import app.retrotracks.music.OpenTrack
import kotlinx.coroutines.flow.MutableStateFlow
import kotlin.concurrent.thread
import kotlin.math.abs
import kotlin.math.ceil
import kotlin.math.max
import kotlin.math.sqrt

/** A track being played: the whole of it, or the piece a split made of it (then time 0 is where the piece starts). */
class Playing internal constructor(private val track: OpenTrack, private val from: Double, private val to: Double) : AutoCloseable {
    val rate: Int get() = track.rate
    init { if (from > 0) track.seek(from) }
    fun render(out: ShortArray, frames: Int): Int {
        if (to <= 0) return track.render(out, frames)
        val left = ((to - track.seconds) * rate).toLong()
        return if (left <= 0) 0 else track.render(out, minOf(frames.toLong(), left).toInt())
    }
    fun seek(seconds: Double) = track.seek(from + if (to > 0) seconds.coerceIn(0.0, to - from) else seconds)
    /** False when the sound here is still being made and isn't there within [ms]. */
    fun ready(ms: Int): Boolean = (to > 0 && track.seconds >= to) || track.ready(ms)
    val seconds: Double get() = (track.seconds - from).coerceAtLeast(0.0)
    override fun close() = track.close()
}

/** Plays [song]: a piece of a track starts and ends where it was cut. */
fun OpenAlbum.play(song: Song, forever: Boolean): Playing? = play(Soundtracks.playFile(song), song.sub, forever && !song.cut)?.let { Playing(it, song.from, song.to) }

/**
 * Long tracks cut into their songs. Some games keep several songs (and sounds) end to end in one stream, with nothing
 * on the disc to say where one ends: a PlayStation disc weaves eight such streams together, and every stream is as long
 * as the file. What tells the songs apart is the quiet between them, so the track is listened to once, the quiet gaps
 * are found, and the track is cut there. Streams woven together change songs at the same moments, so a gap that
 * several of them share also cuts the ones that play straight through it.
 *
 * The track itself is not changed (it is only hidden): Join brings it back, and a cut can be made by hand as well.
 */
object Splits {
    /** One value of loudness for every twentieth of a second. */
    private const val WINDOW = 0.05
    /** A gap this long cuts a track by itself; a shorter one (from 0.4 s) only where other streams of the file have one too. */
    private const val OWN_GAP = 1.5
    private const val SHARED_GAP = 0.4
    /** Shorter pieces are clicks and are left out; pieces under 20 s count as sounds. */
    private const val LEAST = 3.0
    private const val SOUND_UNDER = 20.0

    class Progress(val title: String, val done: Int, val total: Int, val now: String, val part: Float, val made: Int, val ended: Boolean, val message: String = "")
    val progress = MutableStateFlow<Progress?>(null)
    @Volatile private var stop = false
    fun stop() { stop = true }
    val running get() = progress.value?.ended == false

    /** Tracks long enough to hold more than one song: worth offering a split for. */
    fun worth(song: Song) = !song.cut && song.seconds >= 300

    /** How loud [song] is, window by window; null when [step] stopped it, empty when it can't be played. */
    fun envelope(open: OpenAlbum, song: Song, step: (Float) -> Boolean): FloatArray? {
        val t = open.play(Soundtracks.playFile(song), song.sub, false) ?: return FloatArray(0)
        t.use {
            val per = (t.rate * WINDOW).toInt().coerceAtLeast(1)
            val most = (song.seconds * 1.02 / WINDOW).toInt() + 20
            var out = FloatArray(max(16, most)); var made = 0
            val block = ShortArray(2 * 4096)
            var left = 0.0; var right = 0.0; var n = 0; var blocks = 0
            while (made < most) {
                val got = t.render(block, 4096)
                if (got <= 0) break
                for (i in 0 until got) {
                    val l = block[2 * i].toDouble(); val r = block[2 * i + 1].toDouble()
                    left += l * l; right += r * r
                    if (++n == per) {
                        if (made == out.size) out = out.copyOf(out.size * 2)
                        out[made++] = sqrt(max(left, right) / per).toFloat()
                        left = 0.0; right = 0.0; n = 0
                    }
                }
                if ((++blocks and 31) == 0 && !step((made.toFloat() / most).coerceAtMost(1f))) return null
            }
            return out.copyOf(made)
        }
    }

    /** A stretch of quiet, in windows: from the first quiet one to the first loud one after it. */
    class Gap(val from: Int, val to: Int) { val length get() = to - from }

    /** The quiet stretches of at least 0.4 s. Quiet is measured against how loud the track is, as its silence is seldom nothing at all. */
    fun gaps(env: FloatArray): List<Gap> {
        val loud = env.filter { it > 100f }.sorted()
        val limit = (if (loud.isEmpty()) 0f else loud[loud.size / 2] * 0.02f).coerceIn(60f, 200f)
        val least = (SHARED_GAP / WINDOW).toInt()
        val out = ArrayList<Gap>()
        var i = 0
        while (i < env.size) {
            if (env[i] < limit) {
                var j = i
                while (j < env.size && env[j] < limit) j++
                if (j - i >= least) out += Gap(i, j)
                i = j
            } else i++
        }
        return out
    }

    /**
     * Where to cut tracks that lie woven together in one file ([envs]: each one's loudness): for every track its pieces,
     * from / to in seconds. An empty list for a track means it is one piece already.
     */
    fun pieces(envs: List<FloatArray>): List<List<Pair<Double, Double>>> {
        val all = envs.map { gaps(it) }
        val own = (OWN_GAP / WINDOW).toInt()
        val near = (1.0 / WINDOW).toInt()
        // The moments at which several of the tracks start again after a quiet stretch.
        val shared = ArrayList<Int>()
        if (envs.size > 1) {
            val starts = all.flatMapIndexed { k, gs -> gs.filter { it.to < envs[k].size && it.from > 0 }.map { it.to to k } }.sortedBy { it.first }
            val needed = max(2, ceil(envs.size / 3.0).toInt())
            var i = 0
            while (i < starts.size) {
                var j = i
                while (j + 1 < starts.size && starts[j + 1].first - starts[i].first <= near) j++
                if (starts.subList(i, j + 1).map { it.second }.toSet().size >= needed) shared += starts[i].first
                i = j + 1
            }
        }
        return envs.mapIndexed { k, env ->
            val total = env.size
            // The gaps that cut: long ones, those at the start and the end, and those at a shared moment.
            val cuts = all[k].filter { g -> g.length >= own || g.from == 0 || g.to >= total || shared.any { abs(it - g.to) <= near } }.toMutableList()
            // A shared moment this track plays straight through (it filled its slot to the last second): cut there as well.
            for (t in shared) if (t in 1 until total && cuts.none { t >= it.from - near && t <= it.to + near }) cuts += Gap(t, t)
            cuts.sortBy { it.from }
            val out = ArrayList<Pair<Double, Double>>()
            var at = 0
            for (g in cuts + Gap(total, total)) {
                if (g.from > at) {
                    // A little quiet is kept at both ends (a breath before, the last note dying away), but never past a cut.
                    val from = if (at == 0) 0 else max(at - 2, 0)
                    val to = if (g.length == 0) g.from else minOf(g.from + 6, total)
                    if ((to - from) * WINDOW >= LEAST) out += from * WINDOW to to * WINDOW
                }
                at = max(at, g.to)
            }
            // One piece that is (nearly) the whole track: nothing to cut.
            if (out.size == 1 && out[0].second - out[0].first >= total * WINDOW - 5.0) emptyList() else out
        }
    }

    /**
     * Cuts [songs] (whole tracks) at their quiet gaps, in the background. Tracks of one file that are equally long are
     * taken as woven together. Returns how many tracks there are to listen to.
     */
    fun start(context: Context, songs: List<Song>): Int {
        if (running || Soundtracks.running) return 0
        val db = Soundtracks.db(context)
        val asked = songs.mapNotNull { if (it.cut) db.wholeOf(it) else it }.distinctBy { it.id }
        if (asked.isEmpty()) return 0
        val wanted = asked.map { it.id }.toSet()
        // The tracks woven together with the ones asked for (same file, same length) are listened to as well: where
        // they all change songs is what tells a short gap from a pause in a song. Only the ones asked for are cut.
        val todo = asked.groupBy { it.album }.flatMap { (album, mine) ->
            db.songs(album).filter { o -> !o.cut && mine.any { it.part == o.part && it.file == o.file && abs(it.seconds - o.seconds) < 1.0 } }
        }.ifEmpty { asked }
        val title = tr("Looking for the songs in long tracks")
        stop = false
        progress.value = Progress(title, 0, todo.size, todo.first().title, 0f, 0, false)
        val app = context.applicationContext
        MusicJobService.start(app)
        thread(name = "soundtracks-split", isDaemon = true) {
            // Quiet work in the background, with rests when the phone gets warm.
            android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_BACKGROUND)
            var done = 0; var made = 0; var message = ""
            try {
                // File by file; within a file, the tracks of the same length together.
                val files = todo.groupBy { Triple(it.album, it.part, it.file) }
                loop@ for ((key, inFile) in files) {
                    val album = db.album(key.first) ?: continue
                    val open = Soundtracks.open(context, album, key.second)
                    if (open == null) { done += inFile.size; continue }
                    open.use {
                        val groups = ArrayList<MutableList<Song>>()
                        for (s in inFile.sortedBy { it.seconds }) {
                            val g = groups.lastOrNull()
                            if (g != null && abs(g.first().seconds - s.seconds) < 1.0) g += s else groups += mutableListOf(s)
                        }
                        for (group in groups) {
                            val envs = ArrayList<FloatArray>()
                            for (s in group) {
                                if (stop) return@use
                                val env = envelope(open, s) { p ->
                                    progress.value = Progress(title, done, todo.size, "${album.title}: ${s.title}", p, made, false); !stop
                                } ?: return@use
                                envs += env
                                done++
                                Cool.rest(app) { !stop }
                            }
                            val cut = pieces(envs)
                            for ((i, s) in group.withIndex()) {
                                if (cut[i].isEmpty() || s.id !in wanted) continue
                                db.split(s, cut[i].map { (from, to) -> Triple(from, to, s.music && to - from >= SOUND_UNDER) })
                                made += cut[i].size
                            }
                            Soundtracks.changed()
                        }
                    }
                    if (stop) break@loop
                }
            } catch (e: Throwable) {
                Log.w("Splits", "$e"); message = e.message ?: e.javaClass.simpleName
            }
            if (message.isEmpty()) message = when {
                stop -> tr("Stopped")
                made == 0 -> tr("No quiet gaps to cut at were found: these tracks play without a break.")
                else -> trPlural(made, "{1} piece made", "{1} pieces made", made)
            }
            runCatching { SoundtrackPlayer.reread() }
            progress.value = Progress(title, done, todo.size, "", 1f, made, true, message)
            // Said on whatever page is open: not every Soundtracks page shows the progress line.
            android.os.Handler(android.os.Looper.getMainLooper()).post { android.widget.Toast.makeText(app, message, android.widget.Toast.LENGTH_LONG).show() }
        }
        return asked.size
    }

    /** [song] (a track or a piece of one) cut in two, [at] seconds into it. */
    fun cutAt(context: Context, song: Song, at: Double) { Soundtracks.db(context).cutAt(song, at); Soundtracks.changed() }

    /** The track [song] is a piece of, in one piece again. */
    fun join(context: Context, song: Song) { Soundtracks.db(context).join(song); Soundtracks.changed() }
}
