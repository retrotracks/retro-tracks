package app.retrotracks

import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.os.Process
import app.retrotracks.music.OpenAlbum
import kotlin.math.abs

/**
 * Plays songs from the games' files: one thread decodes and writes to one [AudioTrack]. Songs of the same sample rate
 * follow each other without a gap. The calls below are for any thread; [onStart], [onEnd] and [onFail] come from the
 * engine's own.
 *
 * It never waits inside a write, so a button is heard at once. While the app is on the screen it keeps about half a second
 * ahead. With the app out of sight ([deep]) it makes several seconds in one go and sleeps until they are nearly used up:
 * the phone is woken every few seconds instead of twenty times a second.
 */
class MusicEngine(private val context: Context, private val name: String, private val usage: Int = AudioAttributes.USAGE_MEDIA) {
    /** A song to play from [at] on; [place]: where it is in the player's queue (for the player's own use). */
    class Request(val song: Song, val album: Soundtrack, val at: Double, val forever: Boolean, val place: Int = -1)

    /** A song is made to its end (it may still be heard for a few seconds): the next one to play, or null to stop. */
    @Volatile var onEnd: ((Request) -> Request?)? = null
    /** A song begins to be heard. */
    @Volatile var onStart: ((Request) -> Unit)? = null
    /** A song that can't be played: the next one to play, or null to stop. */
    @Volatile var onFail: ((Request) -> Request?)? = null
    /** The last song is over and nothing follows. */
    @Volatile var onStop: (() -> Unit)? = null
    /** The place jumped to is still being made (true), and there (false): a song of a costly set, right after it began. */
    @Volatile var onWait: ((Boolean) -> Unit)? = null

    private val lock = Object()
    private var want: Request? = null      // a song to switch to
    private var running = false            // playing (else paused)
    private var quit = false
    private var seekTo = -1.0
    private var loud = 1f                  // the volume asked for
    private var fadeSeconds = 0.25f
    private var thread: Thread? = null
    private val main = android.os.Handler(android.os.Looper.getMainLooper())

    @Volatile private var heard = 0.0      // seconds into the song, as heard
    @Volatile var song: Song? = null; private set
    /** Where in the song it is, as heard right now. */
    val position: Double get() = if (ringRate > 0 && playing) heard + ((System.nanoTime() - stamp) / 1e9).coerceIn(0.0, 16.0) else heard

    // ---- what was handed to the sound device lately ------------------------------------------------------------------
    // The last samples (stereo), in a ring that holds more than the device's buffer does. For the visualizers and the level:
    // [behind] of them were not heard yet when [stamp] was taken. And for going on after a pause: what wasn't heard is played
    // again from here, not made again (a Nintendo 64 or PlayStation set would have to be played from far back). Read without
    // a lock: a visualizer seeing a sample half-written does no harm.
    @Volatile private var ring = ShortArray(0)
    @Volatile private var ringEnd = 0L
    @Volatile private var behind = 0L
    @Volatile private var ringRate = 0
    @Volatile private var stamp = 0L
    @Volatile private var fadeNow = 0f

    /** The [dst].size samples being heard now (mono, -1 to 1) into [dst]; their sample rate, or 0 when nothing plays. */
    fun heard(dst: FloatArray): Int {
        val rate = ringRate
        val r = ring
        val frames = r.size / 2
        if (rate == 0 || frames == 0 || !playing) return 0
        val end0 = ringEnd
        val since = ((System.nanoTime() - stamp) / 1e9 * rate).toLong()
        val n = dst.size.coerceAtMost(frames / 4)
        val end = (end0 - behind + since).coerceIn(end0 - frames + n + 8192, end0)
        for (i in 0 until n) {
            val at = ((end - n + i) and (frames - 1).toLong()).toInt() * 2
            dst[i] = (r[at] + r[at + 1]) / 65536f
        }
        return rate
    }

    private val levelOf = FloatArray(1024)
    private var levelAt = 0L
    private var levelWas = 0f
    /** How loud it is right now, 0 to 1 (the stereo's needle and the bars on the Now playing page). */
    val level: Float get() {
        val now = System.nanoTime()
        var peak = 0f
        if (heard(levelOf) > 0) for (v in levelOf) if (abs(v) > peak) peak = abs(v)
        val fall = Math.pow(0.013, ((now - levelAt) / 1e9).coerceIn(0.0, 2.0)).toFloat()
        levelAt = now
        levelWas = maxOf(peak, levelWas * fall)
        return levelWas * fadeNow
    }
    val playing: Boolean get() = synchronized(lock) { running && (song != null || want != null) }

    fun play(r: Request) = synchronized(lock) {
        want = r; running = true; seekTo = -1.0; heard = r.at; stamp = System.nanoTime()
        start(); lock.notifyAll()
    }
    /** Gets [r] ready without sound (after a restart), at its place. */
    fun ready(r: Request) = synchronized(lock) { want = r; running = false; seekTo = -1.0; heard = r.at; song = r.song }
    fun resume() = synchronized(lock) { running = true; stamp = System.nanoTime(); start(); lock.notifyAll() }
    /** Fades out over [seconds], then waits. */
    fun pause(seconds: Float = 0.25f) = synchronized(lock) { fadeSeconds = seconds; running = false; lock.notifyAll() }
    fun seek(seconds: Double) = synchronized(lock) {
        heard = seconds; stamp = System.nanoTime()
        want?.let { want = Request(it.song, it.album, seconds, it.forever, it.place) } ?: run { seekTo = seconds }
        lock.notifyAll()
    }
    fun volume(v: Float) = synchronized(lock) { loud = v.coerceIn(0f, 1f); lock.notifyAll() }
    fun stop() = synchronized(lock) { quit = true; running = false; want = null; lock.notifyAll(); thread = null; song = null }

    private fun start() {
        if (thread != null) return
        quit = false
        thread = Thread({ run() }, name).apply { priority = Thread.MAX_PRIORITY; isDaemon = true; start() }
    }

    /** From [frame] of what is written on, [request]'s song is heard, from [at] seconds into it. */
    private class Mark(val frame: Long, val request: Request, val at: Double)

    // ---- the engine's thread ----------------------------------------------------------------------------------------

    private fun device(rate: Int): AudioTrack {
        val min = AudioTrack.getMinBufferSize(rate, AudioFormat.CHANNEL_OUT_STEREO, AudioFormat.ENCODING_PCM_16BIT)
        fun make(seconds: Float) = AudioTrack.Builder()
            .setAudioAttributes(AudioAttributes.Builder().setUsage(usage).setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
            .setAudioFormat(AudioFormat.Builder().setSampleRate(rate).setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO).build())
            .setPerformanceMode(if (seconds > 1) AudioTrack.PERFORMANCE_MODE_POWER_SAVING else AudioTrack.PERFORMANCE_MODE_NONE)
            .setBufferSizeInBytes(maxOf(min * 2, (rate * seconds).toInt() * 4)).build().also { check(it.state == AudioTrack.STATE_INITIALIZED) }
        // (A phone short of memory may not give the long one.)
        val t = if (deepest <= 0f) make(NEAR) else runCatching { make(deepest + 1f) }.recoverCatching { make(2f) }.getOrElse { make(NEAR) }
        // It begins as soon as a little is there, not when all of it is full.
        if (android.os.Build.VERSION.SDK_INT >= 31) runCatching { t.setStartThresholdInFrames(rate / 10) }
        else runCatching { t.setBufferSizeInFrames((rate * NEAR).toInt()) }
        return t
    }

    /** How far ahead it may go out of sight, in seconds; 0: never (short sounds). */
    var deepest = 0f

    /** A song being opened beside the engine. [left]: nobody waits for it any more, it closes what it got itself. */
    private class Opening { var album: OpenAlbum? = null; var track: Playing? = null; var done = false; var left = false }
    private var leaving = 0  // openings nobody waits for that are not through yet
    private fun keyOf(r: Request) = "${r.album.path}\t${r.song.part}"

    private fun run() {
        val me = Thread.currentThread()
        var priority = Process.THREAD_PRIORITY_AUDIO
        Process.setThreadPriority(priority)
        fun rank(p: Int) { if (p != priority) { priority = p; runCatching { Process.setThreadPriority(p) } } }
        if (ring.isEmpty()) ring = ShortArray(2 * if (deepest > 0f) RING_LONG else RING_SHORT)
        val ring = ring
        val frames = ring.size / 2

        var out: AudioTrack? = null
        var outRate = 0
        var written = 0L           // frames handed over since [out] was made
        var grown = false
        var album: OpenAlbum? = null
        var albumKey = ""
        var track: Playing? = null
        var current: Request? = null
        val marks = ArrayDeque<Mark>()  // the first: what is heard now; the others are written, but not heard yet
        var over = -1L             // [written] when the last song was made to its end and nothing follows
        var fade = 0f              // 0 silent, 1 full
        var ticked = System.nanoTime()
        var volumeSet = -1f
        val block = ShortArray(2 * BLOCK)
        var replay: ShortArray? = null
        var replayAt = 0
        // How fast songs are made when out of sight, in seconds of sound a second: the slow, thrifty cores do when it is plenty.
        var made = 0L; var making = 0L; var thrifty = true
        var asked = 0L             // when a song or a place in it was asked for, until its first sound is there (for the log)
        var came = 0L              // frames the song has given since it was opened
        var waits = false
        fun waiting(on: Boolean) { if (on != waits) { waits = on; onWait?.invoke(on) } }

        fun head(): Long = out?.let { it.playbackHeadPosition.toLong() and 0xffffffffL } ?: 0L
        fun place() {
            // (Paused, and another song was asked for since: its place is the one shown.)
            if (synchronized(lock) { !running && want != null }) return
            val h = head()
            while (marks.size > 1 && h >= marks[1].frame) {
                marks.removeFirst()
                val m = marks.first()
                song = m.request.song
                onStart?.invoke(m.request)
            }
            marks.firstOrNull()?.let { heard = it.at + (h - it.frame).coerceAtLeast(0).toDouble() / outRate.coerceAtLeast(1) }
            behind = written - h; stamp = System.nanoTime()
        }
        fun drop() { out?.let { o -> val gaps = runCatching { o.underrunCount }.getOrDefault(0); if (gaps > 0) android.util.Log.w("MusicEngine", "$name: $gaps gaps in ${written / outRate.coerceAtLeast(1)} s (${current?.song?.title})") }
            out?.let { o -> runCatching { o.pause(); o.flush() }; runCatching { o.release() } }; out = null; written = 0; volumeSet = -1f; grown = false }
        fun loudness(volume: Float) {
            fadeNow = fade
            val v = fade * fade * volume
            if (v != volumeSet) { out?.setVolume(v); volumeSet = v }
        }

        fun open(r: Request): Boolean {
            track?.close(); track = null
            val key = keyOf(r)
            if (key != albumKey) { album?.close(); album = null; albumKey = "" }
            // On a thread of its own: a big game takes seconds, and a tap on another game must not wait for that.
            val o = Opening().also { it.album = album }
            val rank = priority
            Thread({
                runCatching { Process.setThreadPriority(rank) }
                val a = o.album ?: runCatching { Soundtracks.open(context, r.album, r.song.part) }.getOrNull()
                val unasked = synchronized(lock) { o.left || want != null }
                val t = if (unasked) null else a?.let { runCatching { it.play(r.song, r.forever) }.getOrNull() }
                if (t != null && r.at > 0.05) runCatching { t.seek(r.at) }
                val left = synchronized(lock) { o.album = a; o.track = t; o.done = true; if (o.left) leaving--; lock.notifyAll(); o.left }
                if (left) { runCatching { t?.close() }; runCatching { a?.close() } }
            }, "$name opens").apply { isDaemon = true; start() }
            val done = synchronized(lock) {
                fun wanted() = want?.let { keyOf(it) == key || leaving >= 2 } ?: true
                try { while (!o.done && !quit && thread === me && wanted()) lock.wait() }
                finally { if (!o.done) { o.left = true; leaving++; album = null; albumKey = "" } }
                o.done
            }
            if (!done) return false
            album = o.album; albumKey = if (album != null) key else ""
            val t = o.track ?: return false
            if (t.rate !in 4000..192_000) { t.close(); return false }
            track = t; current = r; came = 0L
            made = 0; making = 0; thrifty = true
            return true
        }
        /** The first of [r] and those after it that can be played; null when a dozen could not, or something else is asked for. */
        fun openAny(r: Request?): Request? {
            var q = r; var tries = 0
            // A game that takes its time to open: seen after a moment, or the player looks stuck.
            val said = Object(); var open = true
            val late = Runnable { synchronized(said) { if (open && !waits) waiting(true) } }
            if (out == null) main.postDelayed(late, 400)
            try {
                while (q != null && !open(q)) {
                    if (++tries >= 12 || synchronized(lock) { quit || thread !== me || want != null }) return null
                    q = onFail?.invoke(q)
                }
                return q
            } finally { synchronized(said) { open = false }; main.removeCallbacks(late) }
        }
        fun nothing() {
            track?.close(); track = null; current = null; marks.clear(); over = -1L; replay = null; fade = 0f; fadeNow = 0f
            drop(); waiting(false)
            if (synchronized(lock) { (want == null).also { if (it) { running = false; song = null } } }) onStop?.invoke()
        }

        try {
            while (true) {
                var next: Request? = null
                var seek = -1.0
                var play = false
                var volume = 1f
                synchronized(lock) {
                    if (quit || thread !== me) return
                    // Paused and quiet: wait for something to do.
                    while (!running && fade <= 0f && !quit && thread === me) { ringRate = 0; lock.wait() }
                    if (quit || thread !== me) return
                    play = running; volume = loud
                    if (play && want != null) { next = want; want = null }
                    if (seekTo >= 0) { seek = seekTo; seekTo = -1.0 }
                }
                val far = deepest > 0f && deep
                val now = System.nanoTime()
                val dt = ((now - ticked) / 1e9f).coerceIn(0f, 0.1f)
                ticked = now

                if (next != null || seek >= 0) asked = now
                // Another song: the one before fades out quickly first.
                if (next != null) {
                    if (out != null) while (fade > 0f) { fade = (fade - 0.25f).coerceAtLeast(0f); loudness(volume); Thread.sleep(12) }
                    drop(); marks.clear(); replay = null; over = -1L
                    val r = openAny(next) ?: run { nothing(); null } ?: continue
                    if (synchronized(lock) { quit || thread !== me }) return  // (put away while it was being opened)
                    marks += Mark(0, r, r.at)
                    song = r.song; fade = 1f
                    onStart?.invoke(r)
                }
                if (track == null && over < 0) { nothing(); continue }
                if (seek >= 0) {
                    // What is written ahead may be the next song already: back to the one that is heard.
                    val m = marks.firstOrNull()?.request ?: current
                    drop(); replay = null
                    if (m == null) { nothing(); continue }
                    if (over >= 0 || m !== current) {
                        over = -1L
                        val r = openAny(Request(m.song, m.album, seek, m.forever, m.place)) ?: run { nothing(); null } ?: continue
                        marks.clear(); marks += Mark(0, r, r.at)
                    } else {
                        runCatching { track?.seek(seek) }
                        marks.clear(); marks += Mark(0, m, seek)
                    }
                }

                val t = track
                // The next song wants the device at another speed: what is still to be heard plays out first.
                if (out == null && replay == null && over < 0) outRate = t!!.rate
                val change = over < 0 && replay == null && t!!.rate != outRate
                val rate = outRate
                // (The time first: the lock screen asks for the place at this very moment, and an old one put it seconds ahead.)
                val o = out ?: device(rate).also { out = it; written = 0; behind = 0; stamp = System.nanoTime(); ringRate = rate }
                if (o.playState != AudioTrack.PLAYSTATE_PLAYING) { volumeSet = -1f; loudness(volume); o.play() }
                place()

                // Fades go by the clock: what is made ahead has nothing to do with what is heard.
                if (play) fade = (fade + dt / 0.2f).coerceAtMost(1f)
                else fade = (fade - maxOf(dt, 0.001f) / maxOf(0.02f, fadeSeconds)).coerceAtLeast(0f)
                loudness(volume)
                if (!play && fade <= 0f) {
                    // Paused: what was made but not heard is played again when it goes on.
                    waiting(false)
                    runCatching { o.pause() }
                    place()
                    val h = head()
                    val unheard = (written - h).coerceAtLeast(0L)
                    val at = heard
                    drop()
                    if (over >= 0 && unheard == 0L) { nothing(); continue }
                    // (What was already being played again, and not handed over yet, comes after it.)
                    val rest = replay?.let { it.copyOfRange((replayAt * 2).coerceAtMost(it.size), it.size) } ?: ShortArray(0)
                    if (unheard in 1..(frames - 8192).toLong() && unheard <= ringEnd) {
                        val copy = ShortArray(unheard.toInt() * 2 + rest.size)
                        for (i in 0 until unheard.toInt()) {
                            val from = ((ringEnd - unheard + i) and (frames - 1).toLong()).toInt() * 2
                            copy[2 * i] = ring[from]; copy[2 * i + 1] = ring[from + 1]
                        }
                        rest.copyInto(copy, unheard.toInt() * 2)
                        replay = copy
                    } else replay = rest.takeIf { it.isNotEmpty() }
                    replayAt = 0
                    val later = marks.drop(1).map { Mark(it.frame - h, it.request, it.at) }
                    val m = marks.firstOrNull()
                    marks.clear()
                    if (m != null) marks += Mark(0, m.request, at)
                    marks += later
                    if (over >= 0) over -= h
                    continue
                }

                val queued = written - head()
                // (Never more than the ring holds: a pause plays from there what was not heard yet.)
                val most = if (far && play && fade >= 1f) minOf((rate * deepest).toLong(), (frames - 8192 - 2 * BLOCK).toLong()) else (rate * NEAR).toLong()
                // Nothing left to make: the last song, or the one before another speed, is heard to its end.
                if (replay == null && (over >= 0 || change)) {
                    val end = if (change) marks.last().frame else over
                    if (head() >= end) {
                        if (change) { place(); val m = marks.last(); marks.clear(); marks += Mark(0, m.request, m.at); drop() }
                        else nothing()
                        continue
                    }
                    // (Silence behind it, or the device keeps the last bit to itself.)
                    if (written - end < rate / 2) { block.fill(0); val w = o.write(block, 0, block.size, AudioTrack.WRITE_NON_BLOCKING); if (w > 0) { written += w / 2; keep(ring, frames, block, w / 2) } }
                    pause(if (fade < 1f || !play) 12L else ((end - head()) * 1000 / rate).coerceIn(5L, 2000L), play, volume)
                    continue
                }
                if (queued >= most) {
                    // Enough for a while. Out of sight: until most of it is used up, or the next song begins to be heard.
                    var ms = if (fade < 1f || !play) 12L else if (far) (queued - (rate * LOW).toLong()) * 1000 / rate
                        // (At a low rate three blocks are longer than all that is ready: never past half of it, or the sound breaks off.)
                        else minOf(BLOCK * 3000L, queued * 500) / rate
                    if (marks.size > 1) ms = minOf(ms, (marks[1].frame - head()) * 1000 / rate + 4)
                    if (far && making > 0) thrifty = made.toDouble() / rate / (making / 1e9) > (if (thrifty) 3.0 else 12.0)
                    made = 0; making = 0
                    pause(ms.coerceIn(4L, 15_000L), play, volume)
                    continue
                }
                rank(if (!far || queued < rate) Process.THREAD_PRIORITY_AUDIO else if (thrifty) Process.THREAD_PRIORITY_BACKGROUND else Process.THREAD_PRIORITY_DEFAULT)

                val again = replay
                // The sound here is still being made: a button is heard meanwhile (another place, the next song, pause).
                if (again == null && !t!!.ready(40)) { if (queued <= 0) waiting(true); continue }
                waiting(false)
                val before = System.nanoTime()
                val n = if (again != null) {
                    val take = minOf(BLOCK, again.size / 2 - replayAt)
                    System.arraycopy(again, replayAt * 2, block, 0, take * 2)
                    replayAt += take
                    if (replayAt * 2 >= again.size) { replay = null; replayAt = 0 }
                    take
                } else runCatching { t!!.render(block, BLOCK) }.getOrDefault(0)
                if (n <= 0) {
                    // Made to its end: the next one follows at once, or this was the last.
                    val done = current ?: run { nothing(); null } ?: continue
                    if (synchronized(lock) { want != null }) continue
                    // (A song without a single sound counts as one that can't be played: repeated, it would go round for ever.)
                    val r = openAny(if (came == 0L && done.at < 1.0) onFail?.invoke(done) else onEnd?.invoke(done))
                    if (r == null) { track?.close(); track = null; over = written }
                    else marks += Mark(written, r, r.at)
                    continue
                }
                val gain = if (even && again == null) current!!.song.gain else 1f  // (played again: as it was)
                if (gain != 1f) for (i in 0 until n * 2) block[i] = (block[i] * gain).toInt().coerceIn(-32768, 32767).toShort()
                if (again == null) came += n
                made += n; making += System.nanoTime() - before
                if (asked != 0L) { android.util.Log.i("MusicEngine", "$name: ${current?.song?.title} from ${heard.toInt()} s, sound after ${(System.nanoTime() - asked) / 1_000_000} ms"); asked = 0L }
                keep(ring, frames, block, n)
                val w = o.write(block, 0, n * 2)
                if (w > 0) written += w / 2
                else if (w < 0) {
                    // The sound device went away: a new one next time, from where it was heard.
                    val m = marks.firstOrNull()
                    drop()
                    if (m != null) synchronized(lock) { if (want == null && seekTo < 0) seekTo = heard }
                    continue
                }
                // (Android 11 begins when the buffer is full: it was small at first, and may be as long as it is from now on.)
                if (!grown && written > rate * NEAR) { grown = true; if (android.os.Build.VERSION.SDK_INT < 31) runCatching { o.setBufferSizeInFrames(o.bufferCapacityInFrames) } }
            }
        } catch (_: InterruptedException) {
        } catch (e: Exception) {
            android.util.Log.e("MusicEngine", "$name: $e", e)
            synchronized(lock) { if (thread === me) { thread = null; running = false; song = null } }
            runCatching { onStop?.invoke() }
        } finally {
            runCatching { track?.close() }; runCatching { album?.close() }
            runCatching { out?.release() }
            ringRate = 0
            if (waits) onWait?.invoke(false)
        }
    }

    private fun keep(ring: ShortArray, frames: Int, block: ShortArray, n: Int) {
        val end = ringEnd
        for (i in 0 until n) {
            val at = ((end + i) and (frames - 1).toLong()).toInt() * 2
            ring[at] = block[2 * i]; ring[at + 1] = block[2 * i + 1]
        }
        ringEnd = end + n
    }

    /** Sleeps for [ms], or until a button is pressed ([play], [volume]: as they were when this round began). */
    private fun pause(ms: Long, play: Boolean, volume: Float) = synchronized(lock) { if (!quit && want == null && seekTo < 0 && running == play && loud == volume) lock.wait(ms) }

    companion object {
        private const val BLOCK = 2048
        /** How far ahead it is on the screen, and how little may be left out of sight before more is made (seconds). */
        private const val NEAR = 0.45f
        private const val LOW = 2.5f
        // (Frames: more than the longest buffer at 48,000 a second.)
        private const val RING_LONG = 1 shl 19
        private const val RING_SHORT = 1 shl 16
        /** Songs of different games equally loud (a setting). */
        @Volatile var even = true
        /** Nobody looks: the app is out of sight or the screen is off (as when its player is started from the notification). */
        @Volatile var deep = true
    }
}
