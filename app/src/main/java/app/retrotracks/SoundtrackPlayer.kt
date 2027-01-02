package app.retrotracks

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ServiceInfo
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.drawable.Icon
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioManager
import android.media.MediaMetadata
import android.media.session.MediaSession
import android.media.session.PlaybackState
import android.os.Bundle
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import java.io.File
import app.retrotracks.music.MusicNative
import kotlin.concurrent.thread

enum class Repeat(val label: String) { OFF("Off"), ALL("The list"), ONE("This song") }

/**
 * Plays soundtracks: a queue of songs with shuffle and repeat, in the background and with the phone asleep
 * ([SoundtrackService] keeps it going and gives the lock screen and headphones their buttons). Sounds have an engine of
 * their own, so trying one never touches the queue. The music waits while a game is played and carries on from the same
 * place after it. Everything here is called on the main thread unless it says otherwise.
 */
object SoundtrackPlayer {
    class Now(val song: Song, val album: Soundtrack, /** The playlist or page it was started from. */ val from: String)

    var now by mutableStateOf<Now?>(null); private set
    var playing by mutableStateOf(false); private set
    /** The place jumped to is still being made (a costly song, right after it began). */
    var waiting by mutableStateOf(false); private set
    var shuffle by mutableStateOf(false); private set
    var repeat by mutableStateOf(Repeat.OFF); private set
    /** The queue, in the order it plays, and the place in it. */
    var queue by mutableStateOf<List<Long>>(emptyList()); private set
    var at by mutableIntStateOf(0); private set
    /** The sound being tried ([sound]). */
    var sounding by mutableStateOf<Long?>(null); private set
    /** 0 to 1: the player's own volume, beside the phone's. */
    var volume by mutableFloatStateOf(1f); private set

    private val main = Handler(Looper.getMainLooper())
    private var app: Context? = null
    private var engine: MusicEngine? = null
    private var sounds: MusicEngine? = null
    /** The songs as they were listed (shuffle off goes back to this order). Guarded by [this], with [order] and [place]. */
    private var listed: List<Long> = emptyList()
    private var order: List<Long> = emptyList()
    private var place = 0
    private var mode = Repeat.OFF
    private var from = ""
    private var focus: AudioFocusRequest? = null
    /** Another app has the sound for a moment (a call): the music comes back by itself. */
    internal var resumeOnFocus = false; private set
    /** Those of [listed] that are sounds: shuffle leaves them out. */
    private var noMusic: Set<Long> = emptySet()
    /** Goes up when the player is put away: what was still being looked up then is not played any more. */
    private var turn = 0
    private var focusLostAt = 0L
    private var receiver: BroadcastReceiver? = null
    private var restored = false
    /** What to do when something changes (the service's notification and session). */
    internal var listener: (() -> Unit)? = null

    val position: Double get() = engine?.position ?: 0.0
    /** The loudness right now, 0 to 1. */
    val level: Float get() = if (playing) engine?.level ?: 0f else sounds?.level ?: 0f
    /** The samples being heard now, for the visualizers (see [MusicEngine.heard]): their rate, or 0. */
    fun heard(dst: FloatArray): Int = if (playing) engine?.heard(dst) ?: 0 else 0

    private fun prefs(c: Context) = Soundtracks.prefs(c)
    private fun db(c: Context) = Soundtracks.db(c)

    private fun engine(c: Context): MusicEngine = engine ?: MusicEngine(c.applicationContext, "soundtrack").also { e ->
        app = c.applicationContext
        MusicEngine.even = prefs(c).getBoolean("even", true)
        e.volume(volume)
        e.deepest = 8f
        runCatching { MusicNative.unseen(MusicEngine.deep) }
        e.onStart = { r -> main.post { shown(r) } }
        e.onEnd = { following(it, false) }
        e.onFail = { r ->
            val lacks = Soundtracks.lacks(c.applicationContext, r.album.system, r.song.file)
            main.post {
                asked = null
                android.widget.Toast.makeText(app, lacks ?: tr("“{1}” can't be played", r.song.title), if (lacks != null) android.widget.Toast.LENGTH_LONG else android.widget.Toast.LENGTH_SHORT).show()
            }
            following(r, true)
        }
        e.onStop = { main.post { stopped() } }
        e.onWait = { w -> main.post { waiting = w; listener?.invoke() } }
        engine = e
    }

    /** The request for a song ([forever]: it goes round and round, for Repeat this song). For any thread. */
    private fun request(id: Long, at: Double = 0.0, place: Int = -1): MusicEngine.Request? {
        val c = app ?: return null
        val s = db(c).song(id) ?: return null
        val a = db(c).album(s.album) ?: return null
        return MusicEngine.Request(s, a, at, mode == Repeat.ONE && s.loops, place)
    }

    private var failures = 0

    /** The song asked for last, until it is heard. */
    private var asked: MusicEngine.Request? = null

    /**
     * A song asked for by hand is shown at once. Getting it ready to be heard can take a moment (a large set, a file on a
     * slow card), and its page, in its own console's look, used to wait for that.
     */
    private fun ask(r: MusicEngine.Request) { asked = r; now = Now(r.song, r.album, from); refresh(); settle() }

    /** Songs that go to Sounds as soon as they are over, or another one begins (user, 31 Dec: nothing is interrupted). */
    var leaving by mutableStateOf<Set<Long>>(emptySet()); private set

    /** The song playing goes to Sounds once it is over; [on] false: it stays after all. */
    fun toSounds(c: Context, song: Song, on: Boolean) {
        app = c.applicationContext
        leaving = if (on) leaving + song.id else leaving - song.id
        noteLeaving()
        if (now?.song?.id != song.id) settle()
    }
    private fun noteLeaving() { app?.let { prefs(it).edit().putString("to_sounds", leaving.joinToString(",")).apply() } }

    /** Moves those of [leaving] that are no longer the song shown; [over]: that one too, it has ended. */
    private fun settle(over: Boolean = false) {
        val c = app ?: return
        val go = leaving.filter { over || it != now?.song?.id }
        if (go.isEmpty()) return
        leaving = leaving - go.toSet()
        noteLeaving()
        synchronized(this) {
            // They don't come round again either. (A queue is never left empty.)
            val rest = order.filter { it !in go }
            if (rest.isNotEmpty()) {
                place = (place - order.take(place).count { it in go }).coerceIn(0, rest.lastIndex)
                order = rest; listed = listed.filter { it !in go }
            }
        }
        refresh(); save()
        thread {
            runCatching { val d = db(c); d.setKinds(go.mapNotNull { d.song(it) }, SOUND) }.onFailure { android.util.Log.w("Soundtracks", "not written: $it") }
            main.post { Soundtracks.changed(); reread() }
        }
    }

    /** Where a request's song is in the queue now (the queue may have changed since). */
    private fun placeOf(r: MusicEngine.Request): Int =
        if (order.getOrNull(r.place) == r.song.id) r.place else order.indexOf(r.song.id).let { if (it >= 0) it else place }

    /** The next one by itself (on the engine's thread; [ended] may still be heard for a few seconds). */
    private fun following(ended: MusicEngine.Request, failed: Boolean): MusicEngine.Request? = synchronized(this) {
        if (failed) { if (++failures > 8) { failures = 0; return null } } else failures = 0
        if (mode == Repeat.ONE && !failed) return request(ended.song.id, place = ended.place)
        var i = placeOf(ended) + 1
        if (i > order.lastIndex) {
            if (mode != Repeat.ALL || order.isEmpty()) return null
            if (shuffle) order = mixed(null)
            i = 0
        }
        repeat(order.size) {
            request(order[i], place = i)?.let { return it }
            i = (i + 1) % order.size
        }
        null
    }

    /** The listed songs in a random order, [first] before them; only music, never sounds. */
    private fun mixed(first: Long?): List<Long> = listOfNotNull(first) + listed.filter { it != first && it !in noMusic }.shuffled()

    // ---- what the pages call ----------------------------------------------------------------------------------------

    /**
     * Plays [songs] from [start] on; [name] is where they are from (a game, a playlist). [mix]: shuffled, starting with
     * any of them.
     */
    fun play(c: Context, songs: List<Song>, start: Int = 0, name: String = "", mix: Boolean? = null) {
        if (songs.isEmpty()) return
        // Hidden tracks are never played along with the rest; only the one that was asked for by itself.
        val asked = songs.getOrNull(start)
        if (songs.any { it.hidden && it !== asked }) {
            val shown = songs.filter { !it.hidden || it === asked }
            play(c, shown, shown.indexOf(asked).coerceAtLeast(0), name, mix); return
        }
        engine(c)
        stopSound()
        val mine = turn
        synchronized(this) {
            from = name
            listed = songs.map { it.id }
            noMusic = songs.filter { !it.music }.map { it.id }.toSet()
            mix?.let { shuffle = it }
            if (shuffle) {
                order = mixed(if (mix == true) null else songs.getOrNull(start)?.id)
                place = 0
                if (order.isEmpty()) { order = listed; place = start }
            } else { order = listed; place = start.coerceIn(0, listed.lastIndex) }
        }
        opener.execute {
            val r = synchronized(this) { order.getOrNull(place)?.let { request(it, place = place) } }
            main.post {
                if (mine != turn) return@post  // (closed meanwhile)
                if (r == null) { gone(); return@post }
                if (!takeFocus(c)) return@post
                engine(c).play(r); ask(r); begun(c)
            }
        }
    }

    /** All of these ([ids]: music only), in a random order. (Without their names and lengths: there may be half a million.) */
    fun shuffleAll(c: Context, ids: List<Long>, name: String) {
        if (ids.isEmpty()) return
        engine(c)
        stopSound()
        synchronized(this) { from = name; listed = ids; noMusic = emptySet(); shuffle = true; order = mixed(null); place = 0 }
        go(0)
    }

    /** Songs are looked up one after the other, off the screen's thread: a busy phone never holds the buttons up. */
    private val opener = java.util.concurrent.Executors.newSingleThreadExecutor { r -> Thread(r, "soundtrack-open").apply { isDaemon = true } }

    private fun gone() {
        android.util.Log.w("Soundtracks", "player: the song asked for is no longer in the library")
        app?.let { android.widget.Toast.makeText(it, tr("That song is no longer there: open its game again."), android.widget.Toast.LENGTH_SHORT).show() }
    }

    fun toggle(c: Context) { if (playing) pause() else resume(c) }

    fun pause(seconds: Float = 0.25f) {
        engine?.pause(seconds)
        playing = false
        tally(false)
        resumeOnFocus = false
        save(); listener?.invoke()
    }

    fun resume(c: Context) {
        restore(c)
        if (now == null) return
        val e = engine(c)
        if (!takeFocus(c)) return
        if (e.song == null) { go(0) ; return }
        e.resume()
        begun(c)
    }

    /** The next song. Paused stays paused (user, 31 Dec): it waits at its start until Play. */
    fun next() = go(1, keep = true)
    /** Back to the start of the song, or (in its first seconds) to the one before. */
    fun previous() { if (position > 4 && now != null) seek(0.0) else go(-1, keep = true) }

    /** [keep]: when the music is paused the other song only gets ready. */
    private fun go(step: Int, keep: Boolean = false) {
        val c = app ?: return
        val mine = turn
        opener.execute {
            val r = synchronized(this) {
                if (order.isEmpty()) return@execute
                var i = place + step
                if (i > order.lastIndex) { if (shuffle && repeat == Repeat.ALL) order = mixed(null); i = 0 }
                if (i < 0) i = order.lastIndex
                // A song that is no longer there (its game was looked through again) is passed over.
                val way = if (step < 0) -1 else 1
                var found: MusicEngine.Request? = null
                for (n in order.indices) {
                    found = request(order[i], place = i)
                    if (found != null) break
                    i = (i + way + order.size) % order.size
                }
                place = i
                found
            }
            main.post {
                if (mine != turn) return@post
                if (r == null) { gone(); return@post }
                if (keep && !playing) { engine(c).ready(r); waiting = false; ask(r); save(); listener?.invoke(); return@post }
                if (!takeFocus(c)) return@post
                engine(c).play(r); ask(r); begun(c)
            }
        }
    }

    /** Plays the queue's [i]th song. */
    fun jump(i: Int) { synchronized(this) { if (i !in order.indices) return; place = i }; go(0) }

    fun seek(seconds: Double) {
        engine?.seek(seconds.coerceAtLeast(0.0))
        save(); main.postDelayed({ listener?.invoke() }, 60)
    }

    fun setShuffle(c: Context, on: Boolean) {
        app = c.applicationContext
        synchronized(this) {
            shuffle = on
            val song = order.getOrNull(place)
            if (listed.isNotEmpty()) {
                order = if (on) mixed(song) else listed
                place = order.indexOf(song).coerceAtLeast(0)
            }
        }
        refresh(); save(); listener?.invoke()
    }

    fun setRepeat(c: Context, r: Repeat) {
        app = c.applicationContext
        val before = mode
        synchronized(this) { mode = r; repeat = r }
        // A song that goes round has to be told so (or that it should end after all): opened again at its place.
        val n = now
        if (n != null && n.song.loops && (before == Repeat.ONE) != (r == Repeat.ONE) && engine?.song != null)
            request(n.song.id, position.coerceAtMost(n.song.seconds), synchronized(this) { place })?.let { if (playing) engine(c).play(it) else engine(c).ready(it) }
        save(); listener?.invoke()
    }

    fun nextRepeat(c: Context) = setRepeat(c, Repeat.entries[(repeat.ordinal + 1) % Repeat.entries.size])

    fun changeVolume(v: Float) { volume = v; engine?.volume(v) }

    /** The app is on the screen, or out of sight: then the music is made far ahead and the phone sleeps in between. */
    fun seen(on: Boolean) {
        MusicEngine.deep = !on
        if (engine != null) runCatching { MusicNative.unseen(!on) }
    }

    /** [song] after the one playing. */
    fun playNext(c: Context, song: Song, name: String) {
        if (now == null) { play(c, listOf(song), 0, name); return }
        synchronized(this) {
            val rest = order.filterIndexed { i, id -> i <= place || id != song.id }.toMutableList()
            rest.add(place + 1, song.id)
            order = rest
            if (song.id !in listed) { listed = listed + song.id; if (!song.music) noMusic = noMusic + song.id }
        }
        refresh(); save()
    }
    fun addToQueue(c: Context, songs: List<Song>, name: String) {
        if (now == null) { play(c, songs, 0, name); return }
        synchronized(this) {
            val there = listed.toSet()
            val new = songs.map { it.id }.filter { it !in there }
            listed = listed + new; order = order + new
            noMusic = noMusic + songs.filter { !it.music }.map { it.id }
        }
        refresh(); save()
    }
    fun removeFromQueue(i: Int) {
        synchronized(this) {
            if (i !in order.indices || i == place) return
            val id = order[i]
            order = order.filterIndexed { k, _ -> k != i }
            listed = listed - id
            if (i < place) place--
        }
        refresh(); save()
    }

    /** Stops and puts the player away. */
    fun close() {
        // (The queue stays written down: Play on a widget goes on with it. In the app nothing is left of it.)
        val gone = now?.song?.id in leaving
        settle(over = true)
        save()
        app?.let { prefs(it).edit().putBoolean("closed", true).apply { if (gone) putFloat("pos", 0f) }.apply() }
        restored = false
        turn++
        stopSound()
        engine?.stop(); engine = null
        synchronized(this) { listed = emptyList(); order = emptyList(); noMusic = emptySet(); place = 0 }
        now = null; asked = null; playing = false; waiting = false; resumeOnFocus = false
        tally(false); hearing = 0L
        dropFocus(); refresh()
        app?.let { it.stopService(Intent(it, SoundtrackService::class.java)); SoundtrackService.putAway(it) }
    }

    /** A favourite, a name or a kind changed: what is shown follows. */
    fun reread() {
        val c = app ?: return
        val n = now ?: return
        thread { val s = db(c).song(n.song.id) ?: return@thread; main.post { if (now?.song?.id == s.id) { now = Now(s, n.album, n.from); listener?.invoke() } } }
    }

    // ---- sounds -----------------------------------------------------------------------------------------------------

    /** Plays one sound by itself (again: stops it); music that is playing goes quieter meanwhile and carries on. */
    fun sound(c: Context, song: Song) {
        val was = sounding
        stopSound()
        if (was == song.id) return
        app = c.applicationContext
        val e = sounds ?: MusicEngine(c.applicationContext, "soundtrack-sounds").also { s ->
            s.onStop = { main.post { sounding = null; engine?.volume(volume) } }
            s.onEnd = { null }
            s.onFail = { main.post { sounding = null; engine?.volume(volume) }; null }
            sounds = s
        }
        sounding = song.id
        engine?.volume(volume * 0.22f)
        thread {
            val a = db(c).album(song.album) ?: return@thread
            main.post { if (sounding == song.id) e.play(MusicEngine.Request(song, a, 0.0, false)) }
        }
    }

    fun stopSound() {
        if (sounding == null) return
        sounding = null
        sounds?.stop(); sounds = null
        engine?.volume(volume)
    }

    // ---- inside -----------------------------------------------------------------------------------------------------

    private fun begun(c: Context) {
        playing = true
        tally(true)
        runCatching { c.applicationContext.startForegroundService(Intent(c.applicationContext, SoundtrackService::class.java)) }
            .onFailure { android.util.Log.w("SoundtrackPlayer", "service: $it") }
        if (receiver == null) receiver = object : BroadcastReceiver() {
            override fun onReceive(c: Context, i: Intent) {
                if (playing) { said("headphones or a speaker went away"); pause(0f) }
                // (During a call: the music must not come back out loud.)
                else if (resumeOnFocus) { resumeOnFocus = false; listener?.invoke() }
            }
        }.also { r ->
            // Headphones pulled out: pause, rather than play out loud.
            c.applicationContext.registerReceiver(r, IntentFilter(AudioManager.ACTION_AUDIO_BECOMING_NOISY), Context.RECEIVER_NOT_EXPORTED)
        }
        refresh(); listener?.invoke()
    }

    // How long the song has been heard, for "Most played": half a minute, or half of a short one, counts as once.
    private var hearing = 0L; private var need = 0L; private var heardMs = 0L; private var heardAt = 0L
    private val tallied = Runnable { tally(playing) }
    /** Adds up the time heard till now; [on]: it goes on. */
    private fun tally(on: Boolean) {
        val t = android.os.SystemClock.elapsedRealtime()
        if (heardAt != 0L) heardMs += t - heardAt
        heardAt = if (on) t else 0L
        main.removeCallbacks(tallied)
        val c = app ?: return
        if (hearing == 0L) return
        if (heardMs >= need) {
            val id = hearing
            hearing = 0L
            if (prefs(c).getBoolean("count_plays", true)) opener.execute { runCatching { db(c).heard(id) }; SoundTracker.soon(90) }
        } else if (on) main.postDelayed(tallied, need - heardMs + 200)
    }

    /** A song begins to be heard. */
    private fun shown(r: MusicEngine.Request) {
        val c = app ?: return
        val mine = turn
        val song = r.song
        // Another one was asked for meanwhile: that one is on the page already.
        if (asked.let { it != null && it.song.id != song.id }) return
        asked = null
        tally(false)
        hearing = song.id; heardMs = 0L; need = (song.seconds * 500).toLong().coerceIn(1_000L, 30_000L)
        tally(playing)
        failures = 0
        synchronized(this) { place = placeOf(r) }
        // The next one by itself: on the page at once too (what was read with it), then as the library has it now.
        if (now?.song?.id != song.id || now?.album?.id != r.album.id) { now = Now(song, r.album, from); refresh() }
        settle()
        thread {
            val a = db(c).album(song.album) ?: return@thread
            val s = db(c).song(song.id) ?: song
            Soundtracks.played(c, a.id)
            main.post {
                if (mine != turn || now?.song?.id != s.id) return@post
                now = Now(s, a, from); refresh(); save(); listener?.invoke()
                // Once the new song is the one heard (the last one's tail has left the speaker), its place is right.
                main.postDelayed({ if (now?.song?.id == s.id) listener?.invoke() }, 1500)
            }
        }
    }

    private fun stopped() {
        // Something else was asked for meanwhile: that one plays.
        if (engine?.playing == true) return
        playing = false; waiting = false
        tally(false)
        synchronized(this) { place = 0 }
        settle(over = true)
        dropFocus(); refresh(); save(); listener?.invoke()
    }

    private fun refresh() = synchronized(this) { queue = order; at = place }

    private fun queueFile(c: Context) = java.io.File(c.filesDir, "soundtrack-queue.txt")
    private var written: Pair<List<Long>, List<Long>>? = null

    private fun save() {
        val c = app ?: return
        val o: List<Long>; val l: List<Long>; val no: Set<Long>
        synchronized(this) {
            if (order.isEmpty()) { prefs(c).edit().putBoolean("shuffle", shuffle).putInt("repeat", mode.ordinal).apply(); return }
            prefs(c).edit().putBoolean("closed", false).putInt("at", place).putString("from", from).putBoolean("shuffle", shuffle).putInt("repeat", mode.ordinal).putFloat("pos", position.toFloat()).apply()
            o = order; l = listed; no = noMusic
        }
        // The queue can be a hundred thousand songs long: it is written when it changed, not each time the place did.
        if (written?.let { it.first === o && it.second === l } == true) return
        written = o to l
        opener.execute {
            runCatching { queueFile(c).writeTextSafe(o.joinToString(",") + "\n" + (if (l == o) "" else l.joinToString(",")) + "\n" + no.joinToString(",")) }
                .onFailure { android.util.Log.w("Soundtracks", "player: the queue was not saved: $it") }
                .onSuccess { if (prefs(c).contains("queue")) prefs(c).edit().remove("queue").remove("listed").apply() }
        }
    }

    /** The song played last, without making anything ready (for the widgets). Not for the main thread. */
    fun last(c: Context): Now? {
        val p = prefs(c)
        val id = runCatching { queueFile(c).takeIf { it.isFile }?.bufferedReader()?.use { it.readLine() } }.getOrNull().orEmpty().split(',').getOrNull(p.getInt("at", 0))?.toLongOrNull() ?: return null
        return runCatching { val s = db(c).song(id) ?: return null; Now(s, db(c).album(s.album) ?: return null, p.getString("from", "").orEmpty()) }.getOrNull()
    }

    /** The queue as it was when the app last ran, ready but quiet. A player that was closed only comes back when asked to play ([closed]). */
    fun restore(c: Context, closed: Boolean = false) {
        if (restored) return
        val p = prefs(c)
        if (!closed && p.getBoolean("closed", false)) return
        restored = true
        app = c.applicationContext
        if (leaving.isEmpty()) leaving = p.getString("to_sounds", "").orEmpty().split(',').mapNotNull { it.toLongOrNull() }.toSet()
        val lines = runCatching { queueFile(c).takeIf { it.isFile }?.readLines() }.getOrNull() ?: listOf(p.getString("queue", "").orEmpty(), p.getString("listed", "").orEmpty())
        fun ids(line: Int) = lines.getOrNull(line).orEmpty().split(',').mapNotNull { it.toLongOrNull() }
        shuffle = p.getBoolean("shuffle", false)
        mode = Repeat.entries.getOrElse(p.getInt("repeat", 0)) { Repeat.OFF }; repeat = mode
        val q = ids(0)
        if (q.isEmpty() || now != null) return
        synchronized(this) { order = q; listed = ids(1).ifEmpty { q }; noMusic = ids(2).toSet(); place = p.getInt("at", 0).coerceIn(0, q.lastIndex); from = p.getString("from", "").orEmpty() }
        val r = runCatching { request(q[place], p.getFloat("pos", 0f).toDouble(), place) }.getOrNull() ?: return
        engine(c).ready(r)
        now = Now(r.song, r.album, from)
        refresh()
    }

    private fun takeFocus(c: Context): Boolean {
        // Always the app's own AudioManager. Every Context (a page, the service, the app) has one of its own, and Android
        // tells the askers apart by it: asking through another one took the sound away from the first, whose answer
        // ("lost") then paused the song that had just started. That was Next / a tapped song "moving on but pausing".
        val am = c.applicationContext.getSystemService(AudioManager::class.java) ?: return true
        val r = focus ?: AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
            .setAudioAttributes(AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA).setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
            .setOnAudioFocusChangeListener({ change ->
                when (change) {
                    AudioManager.AUDIOFOCUS_LOSS -> if (playing) { said("another app took the sound"); pause(); focusLostAt = System.currentTimeMillis() }
                    AudioManager.AUDIOFOCUS_LOSS_TRANSIENT -> if (playing) { said("another app took the sound for a moment"); pause(); resumeOnFocus = true; focusLostAt = System.currentTimeMillis() }
                    AudioManager.AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK -> engine?.volume(volume * 0.25f)
                    // (The sound is this player's again: it need not ask for it, which Android refuses an app out of sight.)
                    AudioManager.AUDIOFOCUS_GAIN -> { engine?.volume(volume); if (resumeOnFocus) { resumeOnFocus = false; val a = app; if (a != null && now != null && engine?.song != null) { engine?.resume(); begun(a) } } }
                }
            }, main).build().also { focus = it }
        val ok = am.requestAudioFocus(r) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED
        if (!ok) {
            said("the phone did not give the sound (a call, or another app holds it)")
            android.widget.Toast.makeText(c.applicationContext, tr("Another app is using the sound"), android.widget.Toast.LENGTH_SHORT).show()
        }
        return ok
    }
    /** Why the music paused by itself, for the log (a warning, so a phone that hides the app's notes still keeps it). */
    private fun said(why: String) = android.util.Log.w("Soundtracks", "player: paused, $why")
    private fun dropFocus() { val c = app?.applicationContext ?: return; focus?.let { c.getSystemService(AudioManager::class.java)?.abandonAudioFocusRequest(it) } }

    /** Every ten seconds while playing (the service): the place is written down. */
    internal fun tick() { if (playing) save() }
}

/** Keeps the music going with the app in the background or the phone asleep, and gives Android its player (lock screen, headphones, car). */
class SoundtrackService : Service() {
    private lateinit var session: MediaSession
    private var wake: PowerManager.WakeLock? = null
    private val main = Handler(Looper.getMainLooper())
    private var art: Bitmap? = null
    private var artFor: String? = null
    // Now and then: the place in the song is saved, and with the screen on the lock screen's bar put right (Android moves it
    // by itself; the whole card is sent only when something on it changes).
    private val tick = object : Runnable {
        override fun run() {
            val lit = getSystemService(PowerManager::class.java)?.isInteractive != false
            SoundtrackPlayer.tick()
            if (SoundtrackPlayer.playing) { wake?.acquire(6 * 3600_000L); if (lit) { state(); follow() } }
            main.postDelayed(this, if (lit) 15_000 else 60_000)
        }
    }
    // The bar of the widget on the home screen, only while somebody can see it.
    private var following = false
    private val bar = object : Runnable {
        override fun run() {
            following = SoundtrackPlayer.playing && getSystemService(PowerManager::class.java)?.isInteractive != false && SoundWidgets.progress(this@SoundtrackService)
            if (following) main.postDelayed(this, 5_000)
        }
    }
    private fun follow() { if (!following) { following = true; main.postDelayed(bar, 1_000) } }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        getSystemService(NotificationManager::class.java).createNotificationChannel(
            NotificationChannel(CHANNEL, tr("Soundtracks"), NotificationManager.IMPORTANCE_LOW).apply {
                description = tr("The music playing, with its buttons"); setShowBadge(false); lockscreenVisibility = Notification.VISIBILITY_PUBLIC
            })
        session = MediaSession(this, "Retro Tracks soundtracks").apply {
            setSessionActivity(openIntent())
            setCallback(object : MediaSession.Callback() {
                override fun onPlay() = SoundtrackPlayer.resume(this@SoundtrackService)
                override fun onPause() = SoundtrackPlayer.pause()
                override fun onSkipToNext() = SoundtrackPlayer.next()
                override fun onSkipToPrevious() = SoundtrackPlayer.previous()
                override fun onSeekTo(pos: Long) = SoundtrackPlayer.seek(pos / 1000.0)
                override fun onStop() = SoundtrackPlayer.pause()
                override fun onCustomAction(action: String, extras: Bundle?) = own(action)
            }, main)
            isActive = true
        }
        wake = getSystemService(PowerManager::class.java).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "retrotracks:soundtracks").apply { setReferenceCounted(false) }
        SoundtrackPlayer.listener = { main.post { show() } }
        main.postDelayed(tick, 10_000)
    }

    /** A widget's Play with nothing to go on with: all music is on its way, and the notification stays until it is there. */
    private var starting = false

    private fun own(action: String) {
        // (A widget's button after the app was closed: the last song and its queue first.)
        if (SoundtrackPlayer.now == null && action != CLOSE) SoundtrackPlayer.restore(this, closed = true)
        val favourites = action == FAVORITES && SoundtrackPlayer.now?.from != tr("Favourites")
        if (favourites || SoundtrackPlayer.now == null && action == PLAY) {
            starting = true
            thread {
                val db = Soundtracks.db(this)
                val all = if (favourites) emptyList() else runCatching { db.allMusic() }.getOrDefault(emptyList())
                val liked = if (favourites) runCatching { db.favorites().filter { it.music && !it.hidden } }.getOrDefault(emptyList()) else emptyList()
                main.post {
                    if (liked.isNotEmpty()) SoundtrackPlayer.play(this, liked, 0, tr("Favourites"), mix = true)
                    else if (all.isNotEmpty()) SoundtrackPlayer.shuffleAll(this, all, tr("All music"))
                    else { starting = false; show() }
                }
            }
            main.postDelayed({ if (starting) { starting = false; show() } }, 9_000)
            return
        }
        when (action) {
            FAVORITE -> SoundtrackPlayer.now?.song?.let { s ->
                thread { Soundtracks.db(this).setFavorite(s.id, !s.favorite); main.post { Soundtracks.changed(); SoundtrackPlayer.reread() } }
            }
            SHUFFLE -> SoundtrackPlayer.setShuffle(this, !SoundtrackPlayer.shuffle)
            PLAY, FAVORITES -> SoundtrackPlayer.toggle(this)
            NEXT -> SoundtrackPlayer.next()
            PREVIOUS -> SoundtrackPlayer.previous()
            CLOSE -> SoundtrackPlayer.close()
        }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        // Android wants the notification at once, whatever the command.
        startForeground(ID, build(), ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK)
        intent?.action?.let(::own)
        show()
        return START_NOT_STICKY
    }

    /** The app was swiped away: music that plays goes on, music that is paused is put away. */
    override fun onTaskRemoved(rootIntent: Intent?) { if (!SoundtrackPlayer.playing) { stopForeground(STOP_FOREGROUND_REMOVE); putAway(this); stopSelf() } }

    override fun onDestroy() {
        main.removeCallbacks(tick); main.removeCallbacks(bar)
        SoundtrackPlayer.listener = null; SoundtrackArt.late = null
        SoundWidgets.draw(this)
        session.isActive = false; session.release()
        wake?.let { if (it.isHeld) it.release() }
        super.onDestroy()
    }

    private fun show() {
        val now = SoundtrackPlayer.now
        if (now == null) { if (!starting) { stopForeground(STOP_FOREGROUND_REMOVE); putAway(this); SoundWidgets.draw(this) }; return }
        starting = false
        SoundWidgets.draw(this)
        if (SoundtrackPlayer.playing) follow()
        loadArt(now)
        val playing = SoundtrackPlayer.playing
        session.setMetadata(MediaMetadata.Builder()
            .putString(MediaMetadata.METADATA_KEY_TITLE, now.song.title)
            .putString(MediaMetadata.METADATA_KEY_ARTIST, now.album.title)
            .putString(MediaMetadata.METADATA_KEY_ALBUM, now.album.title)
            .putString(MediaMetadata.METADATA_KEY_COMPOSER, now.song.artist)
            .putLong(MediaMetadata.METADATA_KEY_DURATION, if (SoundtrackPlayer.repeat == Repeat.ONE && now.song.loops) -1L else (now.song.seconds * 1000).toLong())
            .apply { art?.let { putBitmap(MediaMetadata.METADATA_KEY_ALBUM_ART, it) } }.build())
        state()
        if (playing) {
            wake?.acquire(6 * 3600_000L)
            runCatching { startForeground(ID, build(), ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK) }
        } else if (SoundtrackPlayer.resumeOnFocus) {
            // A call: the music comes back after it, and Android only lets it when this service never left the front.
            wake?.let { if (it.isHeld) it.release() }
            runCatching { startForeground(ID, build(), ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK) }
        } else {
            wake?.let { if (it.isHeld) it.release() }
            // Paused: the notification stays and can be swiped away.
            stopForeground(STOP_FOREGROUND_DETACH)
            getSystemService(NotificationManager::class.java).notify(ID, build())
        }
    }

    /** Playing or not, where in the song, and the buttons. */
    private fun state() {
        val now = SoundtrackPlayer.now ?: return
        val playing = SoundtrackPlayer.playing
        session.setPlaybackState(PlaybackState.Builder()
            .setActions(PlaybackState.ACTION_PLAY or PlaybackState.ACTION_PAUSE or PlaybackState.ACTION_PLAY_PAUSE or PlaybackState.ACTION_SKIP_TO_NEXT or
                PlaybackState.ACTION_SKIP_TO_PREVIOUS or PlaybackState.ACTION_SEEK_TO or PlaybackState.ACTION_STOP)
            .setState(if (!playing) PlaybackState.STATE_PAUSED else if (SoundtrackPlayer.waiting) PlaybackState.STATE_BUFFERING else PlaybackState.STATE_PLAYING,
                (SoundtrackPlayer.position * 1000).toLong(), if (playing && !SoundtrackPlayer.waiting) 1f else 0f)
            .addCustomAction(PlaybackState.CustomAction.Builder(FAVORITE, if (now.song.favorite) tr("Remove from favourites") else tr("Favourite"),
                if (now.song.favorite) R.drawable.ic_song_favorite_on else R.drawable.ic_song_favorite).build())
            .addCustomAction(PlaybackState.CustomAction.Builder(SHUFFLE, if (SoundtrackPlayer.shuffle) tr("Shuffle off") else tr("Shuffle"),
                if (SoundtrackPlayer.shuffle) R.drawable.ic_song_shuffle_on else R.drawable.ic_song_shuffle).build())
            .build())
    }

    private fun loadArt(now: SoundtrackPlayer.Now) {
        val key = "${now.album.id}"
        if (artFor == key) return
        artFor = key; art = null
        thread {
            val b = SoundtrackArt.bitmap(this, now.album, 640)
            // (None yet: it may still be on its way.)
            SoundtrackArt.late = if (b != null) null else { { main.post { if (artFor == key) { artFor = null; SoundtrackPlayer.now?.let(::loadArt) } } } }
            main.post { if (artFor == key && b != null) { art = b; show() } }
        }
    }

    private fun openIntent() = PendingIntent.getActivity(this, 7,
        Intent(this, MainActivity::class.java).putExtra("open", "nowplaying").addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP),
        PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT)

    private fun button(icon: Int, label: String, action: String) = Notification.Action.Builder(Icon.createWithResource(this, icon), label, press(this, action)).build()

    private fun build(): Notification {
        val now = SoundtrackPlayer.now
        val playing = SoundtrackPlayer.playing
        return Notification.Builder(this, CHANNEL).setSmallIcon(R.drawable.ic_song_note).setContentIntent(openIntent())
            .setContentTitle(now?.song?.title ?: tr("Soundtracks")).setContentText(now?.album?.title.orEmpty())
            .setVisibility(Notification.VISIBILITY_PUBLIC).setOnlyAlertOnce(true).setOngoing(playing).setCategory(Notification.CATEGORY_TRANSPORT)
            .apply { if (android.os.Build.VERSION.SDK_INT >= 31) setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE) }
            .apply { art?.let { setLargeIcon(it) } }
            .setDeleteIntent(PendingIntent.getService(this, 9, Intent(this, SoundtrackService::class.java).setAction(CLOSE),
                PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT))
            .addAction(button(R.drawable.ic_song_previous, tr("Previous"), PREVIOUS))
            .addAction(button(if (playing) R.drawable.ic_song_pause else R.drawable.ic_song_play, if (playing) tr("Pause") else tr("Play"), PLAY))
            .addAction(button(R.drawable.ic_song_next, tr("Next"), NEXT))
            .setStyle(Notification.MediaStyle().setMediaSession(session.sessionToken).setShowActionsInCompactView(0, 1, 2)).build()
    }

    companion object {
        private const val CHANNEL = "soundtracks"
        private const val ID = 4401
        internal const val FAVORITE = "favorite"
        /** The favourite songs, shuffled; or pause and go on, once they are what plays. */
        internal const val FAVORITES = "favorites"
        internal const val SHUFFLE = "shuffle"
        internal const val PLAY = "play"
        internal const val NEXT = "next"
        internal const val PREVIOUS = "previous"
        private const val CLOSE = "close"
        /** One of the buttons, on the notification or a widget. */
        internal fun press(c: Context, action: String): PendingIntent = PendingIntent.getForegroundService(c, action.hashCode(), Intent(c, SoundtrackService::class.java).setAction(action),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT)
        /** (A paused player's notification no longer belongs to the service: it has to be taken away by itself.) */
        fun putAway(c: Context) { runCatching { c.getSystemService(NotificationManager::class.java).cancel(ID) } }
    }
}

/** Keeps the long jobs (looking through games, saving songs) going in the background. */
class MusicJobService : Service() {
    private val main = Handler(Looper.getMainLooper())
    private var wake: PowerManager.WakeLock? = null
    private var idle = 0
    private val look = object : Runnable {
        override fun run() {
            val t = tasks()
            // (One job often follows another, a moment later: from out of sight the service could not begin again.)
            if (t.isEmpty()) { if (++idle < 5) main.postDelayed(this, 1_000) else { stopForeground(STOP_FOREGROUND_REMOVE); stopSelf() }; return }
            idle = 0
            // (With the screen off the phone would sleep in the middle of it. Not while it waits for the charger or to cool down.)
            if (Cool.resting) wake?.let { if (it.isHeld) it.release() } else wake?.acquire(60_000L)
            getSystemService(NotificationManager::class.java).notify(ID, build(t))
            // (With the screen off nobody reads it.)
            main.postDelayed(this, if (getSystemService(PowerManager::class.java)?.isInteractive != false) 1_000 else 10_000)
        }
    }
    private class Task(val title: String, val text: String, val part: Float)

    private fun tasks(): List<Task> = listOfNotNull(
        Soundtracks.progress.value?.takeIf { !it.ended }?.let { Task(it.title, tr("{1} of {2}", minOf(it.done + 1, it.total), it.total) + "  ·  " + it.now, (it.done + it.part) / it.total) },
        SongFiles.progress.value?.takeIf { !it.ended }?.let { Task(tr("Exporting songs"), tr("{1} of {2}", it.done + 1, it.total) + "  ·  " + it.now, (it.done + it.part) / it.total) },
        Scraper.progress.value?.takeIf { !it.ended }?.let { Task(tr("Scraping"), tr("{1} of {2}", (it.done + 1).coerceAtMost(it.total), it.total) + "  ·  " + it.now, it.done / it.total.toFloat()) },
        (DataMove.state.value as? DataMove.State.Work)?.let { Task(it.title, it.text, it.part) },
        SoundKeep.progress.value?.takeIf { !it.ended }?.let { Task(tr("Keeping music"), tr("{1} of {2}", it.done + 1, it.total) + "  ·  " + it.now, (it.done + it.part) / it.total) },
        Splits.progress.value?.takeIf { !it.ended }?.let { Task(it.title, it.now, if (it.total > 0) (it.done + it.part) / it.total else -1f) },
    )

    override fun onBind(intent: Intent?): IBinder? = null
    override fun onCreate() {
        super.onCreate()
        getSystemService(NotificationManager::class.java).createNotificationChannel(NotificationChannel(CHANNEL, tr("Soundtrack jobs"), NotificationManager.IMPORTANCE_LOW).apply {
            description = tr("Looking for music in your games, saving songs, scraping"); setShowBadge(false) })
        wake = getSystemService(PowerManager::class.java).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "retrotracks:soundtrack-jobs").apply { setReferenceCounted(false) }
        // (The other kind of background work, "dataSync", ends after six hours a day.)
        startForeground(ID, build(tasks()), if (android.os.Build.VERSION.SDK_INT >= 34) ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE else ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC)
        main.postDelayed(look, 500)
    }
    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int { if (intent?.action == "stop") stopAll(); return START_NOT_STICKY }
    override fun onTimeout(startId: Int, fgsType: Int) { stopAll(); stopForeground(STOP_FOREGROUND_REMOVE); stopSelf() }
    override fun onDestroy() { main.removeCallbacks(look); wake?.let { if (it.isHeld) it.release() }; super.onDestroy() }
    private fun stopAll() { Soundtracks.stop(); SongFiles.stop(); Scraper.stop(); SoundKeep.stop(); Splits.stop(); DataMove.stop() }

    private fun build(t: List<Task>): Notification {
        val b = Notification.Builder(this, CHANNEL).setSmallIcon(R.drawable.ic_song_note).setOngoing(true).setOnlyAlertOnce(true)
            .setCategory(Notification.CATEGORY_PROGRESS).apply { if (android.os.Build.VERSION.SDK_INT >= 31) setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE) }
            .setContentIntent(PendingIntent.getActivity(this, 8, Intent(this, MainActivity::class.java).putExtra("open", "soundtracks").addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP),
                PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT))
            .addAction(Notification.Action.Builder(null, tr("Stop"), PendingIntent.getService(this, 3, Intent(this, MusicJobService::class.java).setAction("stop"),
                PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT)).build())
        val first = t.firstOrNull() ?: return b.setContentTitle(tr("Starting…")).setProgress(0, 0, true).build()
        return b.setContentTitle(first.title).setContentText(first.text).setProgress(1000, (first.part * 1000).toInt().coerceIn(0, 1000), first.part < 0).build()
    }

    companion object {
        private const val CHANNEL = "soundtrack-jobs"
        private const val ID = 4411
        fun start(context: Context) { runCatching { context.startForegroundService(Intent(context, MusicJobService::class.java)) } }
    }
}

/** A soundtrack's picture: the game's box art, or the cover that came with a ready-made soundtrack. */
object SoundtrackArt {
    private val found = java.util.concurrent.ConcurrentHashMap<Long, String>()

    /** The picture's file, or null. Not for the main thread. */
    fun file(context: Context, a: Soundtrack): File? {
        found[a.id]?.let { return it.ifEmpty { null }?.let(::File) }
        val art = BoxArt.file(context, a.system, a.game.ifEmpty { a.path })
            ?: File(a.path).takeIf { it.isDirectory }?.walkTopDown()?.maxDepth(2)
                ?.filter { it.isFile && it.extension.lowercase() in setOf("jpg", "jpeg", "png", "webp") }
                ?.sortedBy { f -> if (Regex("cover|folder|front|album", RegexOption.IGNORE_CASE).containsMatchIn(f.name)) 0 else 1 }?.firstOrNull()
            ?: SoundKeep.cover(context, a) ?: inSong(context, a)
        found[a.id] = art?.path.orEmpty()
        return art
    }
    fun forget() { found.clear(); late?.let { late = null; it() } }
    /** What to do when covers may have come: the player waits for one. */
    @Volatile internal var late: (() -> Unit)? = null

    /** The cover inside the soundtrack's first song file. */
    private fun inSong(context: Context, a: Soundtrack): File? {
        if (a.own) return null
        val out = File(context.cacheDir, "soundtracks/cover-${a.id}.img")
        if (out.isFile) return out.takeIf { it.length() > 0 }
        val first = Soundtracks.db(context).songs(a.id).firstOrNull() ?: return null
        val bytes = runCatching { Soundtracks.open(context, a, first.part)?.use { it.cover(first.file) } }.getOrNull()
        out.parentFile?.mkdirs()
        out.writeBytes(bytes ?: ByteArray(0))
        return out.takeIf { bytes != null }
    }

    fun bitmap(context: Context, a: Soundtrack, most: Int): Bitmap? = file(context, a)?.let { f ->
        runCatching {
            val o = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeFile(f.path, o)
            var k = 1
            while (maxOf(o.outWidth, o.outHeight) / (k * 2) >= most) k *= 2
            BitmapFactory.decodeFile(f.path, BitmapFactory.Options().apply { inSampleSize = k })
        }.getOrNull()
    }
}
