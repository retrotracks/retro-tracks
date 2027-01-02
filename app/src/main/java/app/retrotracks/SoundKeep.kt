package app.retrotracks

import android.content.Context
import android.graphics.Bitmap
import app.retrotracks.music.OpenAlbum
import kotlinx.coroutines.flow.MutableStateFlow
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import kotlin.concurrent.thread

/**
 * A game's music without the game: just those bytes that its songs are played from, in one small file in the Soundtracks
 * folder ("Kept music"). [Soundtracks.open] plays from there when the game's own file is gone, so its songs, favourites
 * and playlists stay as they are. The file also says which game it is and what its songs are called: a library that has
 * never seen the game reads it too.
 */
object SoundKeep {
    private const val END = ".rsmusic"

    class Progress(val done: Int, val total: Int, val now: String, val part: Float, val failed: Int, val bytes: Long, val ended: Boolean, val why: String = "")

    val progress = MutableStateFlow<Progress?>(null)
    @Volatile private var stop = false
    fun stop() { if (running) stop = true }
    val running get() = progress.value?.ended == false

    fun folder(context: Context) = File(Soundtracks.folder(context), "Kept music")
    /** A file of kept music whose game this library never had (or has forgotten). */
    fun alone(a: Soundtrack) = a.path.endsWith(END)

    /** Which file, and which disc of it, the kept music [a] was taken from. (Not for the screen's thread.) */
    fun keptFrom(a: Soundtrack): Pair<String, String>? = runCatching { JSONObject(OpenAlbum.open(a.path)!!.use { it.about() }!!).let { it.optString("file") to it.optString("part") } }.getOrNull()

    private val ending = Regex("""\.[A-Za-z0-9]{2,5}$""")
    private fun bare(path: String) = SongFiles.fileName(File(path).name.replace(ending, ""))
    private fun base(context: Context, a: Soundtrack) = File(folder(context), SongFiles.fileName(a.system.ifEmpty { "other" })).path + "/" + bare(a.path)

    /** Where the music of [part] (a disc; empty for a game of one file) is kept, whether it is there or not. */
    fun file(context: Context, a: Soundtrack, part: String): File =
        if (alone(a)) File(a.path) else File(base(context, a) + (if (part.isEmpty()) "" else " - " + bare(part)) + END)
    private fun picture(context: Context, a: Soundtrack) = File((if (alone(a)) a.path.removeSuffix(END) else base(context, a)) + ".jpg")

    private fun files(context: Context, a: Soundtrack): List<File> =
        Soundtracks.db(context).songs(a.id).map { it.part }.distinct().map { file(context, a, it) }.distinct().filter { it.isFile }
    /** How much storage its kept music takes; 0 when none is kept. (Not for the screen's thread.) */
    fun bytes(context: Context, a: Soundtrack): Long = files(context, a).sumOf { it.length() }
    fun cover(context: Context, a: Soundtrack): File? = if (a.own) picture(context, a).takeIf { it.isFile } else null

    /** A song as kept files name it: disc, file and subsong (the speed chosen for guessed songs left out). */
    fun key(s: Song) = "${s.part}\t${plain(s.file)}\t${s.sub}"
    private val guessedRate = Regex("""~([a-z]+)\d{4,5}(x\d+i[^/]*g\.genh)$""")
    private fun plain(file: String) = file.replace(guessedRate, "~$1$2")
    private val keysOf = java.util.concurrent.ConcurrentHashMap<String, Pair<String, Set<String>>>()

    /** The songs kept of [a], by [key]: empty when none is. (Not for the screen's thread.) */
    fun keptSongs(context: Context, a: Soundtrack): Set<String> = files(context, a).flatMapTo(HashSet()) { keptIn(it) }
    private fun keptIn(f: File): Set<String> {
        val stamp = "${f.length()}-${f.lastModified()}"
        return keysOf[f.path]?.takeIf { it.first == stamp }?.second ?: runCatching {
            val o = JSONObject(OpenAlbum.open(f.path)?.use { it.about() } ?: return@runCatching emptySet<String>())
            val part = o.optString("part")
            val list = o.getJSONArray("songs")
            (0 until list.length()).map { list.getJSONArray(it) }.map { "$part\t${plain(it.getString(0))}\t${it.getInt(1)}" }.toSet()
        }.getOrDefault(emptySet()).also { keysOf[f.path] = stamp to it }
    }

    /** Is all of [a]'s music kept (some songs can be kept on their own)? (Not for the screen's thread.) */
    fun complete(context: Context, a: Soundtrack): Boolean {
        val kept = keptSongs(context, a)
        return kept.isNotEmpty() && Soundtracks.db(context).songs(a.id).filter { it.music || it.cut }.all { key(it) in kept }
    }

    /** Every file with its kept music, its picture, and ones an update put aside. (Not for the screen's thread.) */
    fun all(context: Context, a: Soundtrack): List<File> {
        val f = files(context, a)
        return f + f.flatMap { k -> k.parentFile?.listFiles { o -> o.name.startsWith(k.name + ".old") }.orEmpty().toList() } + listOf(picture(context, a)).filter { it.isFile }
    }
    /** What is kept in a console's folder, by game: the discs of one, its picture, and files an update put aside. */
    fun sorted(dir: File): Map<String, List<File>> {
        val l = dir.listFiles { f -> f.isFile && (f.name.endsWith(END) || f.name.contains("$END.old") || f.name.endsWith(".jpg")) }.orEmpty().sortedBy { it.name }
        fun name(f: File) = if (f.name.endsWith(".jpg")) f.name.removeSuffix(".jpg") else f.name.substringBeforeLast(END)
        // (A game of several discs has one picture, named without the disc.)
        val games = l.filter { it.name.endsWith(".jpg") }.map(::name)
        return l.groupBy { f -> name(f).let { n -> games.filter { n == it || n.startsWith("$it - ") }.maxByOrNull { it.length } ?: n } }.filter { (_, g) -> g.any { !it.name.endsWith(".jpg") } }
    }

    /** Games whose music can be kept: what they play lies in their own file, and that is there. */
    fun can(a: Soundtrack) = a.own && a.state == 1 && a.tunes > 0 && !alone(a) && File(a.path).exists()

    /**
     * Keeps the music of [a] now: all of it, or ([add]) those songs as well as the ones kept already; an empty [add] keeps
     * the same songs again (at a new speed). How many bytes it takes, null when [step] (0 to 1) stopped it; throws with
     * the reason in plain words.
     */
    fun keep(context: Context, a: Soundtrack, add: List<Song>? = null, /** Every song has to sound the same without the game (it is about to be deleted). */ all: Boolean = false, step: (Float) -> Boolean): Long? {
        var short = 0
        val every = Soundtracks.db(context).songs(a.id)
        val songs = if (add == null) every.filter { it.music || it.cut } else {
            val want = keptSongs(context, a) + add.map { key(it) }
            every.filter { key(it) in want }
        }
        if (add == null && songs.none { it.music }) error(tr("It has no music"))
        if (songs.isEmpty()) error(tr("Those songs aren't in it any more"))
        val root = folder(context).apply { mkdirs() }
        File(root, ".nomedia").let { if (!it.exists()) runCatching { it.createNewFile() } }
        // Only the discs that get new songs are written again.
        val changed = if (add.isNullOrEmpty()) null else add.map { it.part }.toSet()
        val parts = songs.groupBy { it.part }.toList().filter { changed == null || it.first in changed }
        var bytes = 0L
        for ((i, p) in parts.withIndex()) {
            val (part, list) = p
            val out = file(context, a, part).apply { parentFile?.mkdirs() }
            if (root.usableSpace < 300L shl 20) error(tr("The storage is almost full"))
            // (Each track once, however many pieces it was cut into.)
            val whole = list.sortedBy { it.cut }.distinctBy { it.file to it.sub }
            val half = File(out.path + ".part")
            // (Kept once, and not found in the game by this version of the app: the file with it stays, beside the new one.)
            val now = whole.map { key(it) }.toSet()
            val aside = if (out.isFile && keptIn(out).any { it !in now }) SongFiles.aside(out) else null
            Jobs.temp(half)
            try {
                val n = Soundtracks.open(context, a, part)?.use { open ->
                    open.keep(whole.map { Triple(Soundtracks.playFile(it), it.sub, it.seconds) }, about(a, part, whole, list.filter { it.cut }), out.path) { t ->
                        !stop && step((i + t / 1000f) / parts.size)
                    }
                } ?: error(tr("The game's file can't be opened"))
                if (n == -1) return null
                if (n < 0) error(tr("The file could not be written"))
                if (n < whole.size) { android.util.Log.w("SoundKeep", "${a.path}: $n of ${whole.size} songs sound the same without the game"); short = maxOf(short, whole.size - n) }
            } finally { half.delete(); Jobs.tempDone(half); if (aside != null && !out.isFile) aside.renameTo(out) }
            bytes += out.length()
        }
        if (all && short > 0) error(trPlural(short, "{1} song can't play without the game", "{1} songs can't play without the game", short))
        runCatching {
            SoundtrackArt.bitmap(context, a, 800)?.let { b -> picture(context, a).outputStream().use { b.compress(Bitmap.CompressFormat.JPEG, 88, it) } }
        }
        return bytes
    }

    private fun about(a: Soundtrack, part: String, whole: List<Song>, pieces: List<Song>) = JSONObject().put("v", 1).put("system", a.system)
        .put("title", a.title).put("file", File(a.path).name).put("part", part)
        .put("songs", JSONArray().apply {
            for (s in whole) put(JSONArray(listOf(Soundtracks.playFile(s), s.sub, s.title, s.kind, s.seconds, if (s.loops) 1 else 0, s.gain.toDouble(), s.number, s.artist, s.sect)))
        })
        .put("pieces", JSONArray().apply {
            for (s in pieces) put(JSONArray(listOf(whole.indexOfFirst { it.file == s.file && it.sub == s.sub }, s.from, s.to, s.title, s.kind)))
        }).toString()

    /**
     * Keeps the music of [albums] in the background, one after the other: all of it, or only [songs] of theirs (added to
     * what is kept already); [again]: the same songs once more. False when other music is being kept still.
     */
    fun start(context: Context, albums: List<Soundtrack>, songs: List<Song>? = null, again: Boolean = false): Boolean {
        if (albums.isEmpty() || running) return false
        val app = context.applicationContext
        stop = false
        val title = if (songs != null) trPlural(songs.size, "Keep {1} song", "Keep {1} songs", songs.size)
            else trPlural(albums.size, "Keep the music of {1} game", "Keep the music of {1} games", albums.size)
        val job = Jobs.begin(app, JobKinds.SOUNDTRACKS, title,
            JSONObject().put("what", "keep").put("again", again).apply { if (songs != null) put("songs", JSONArray(songs.map { it.id })) },
            albums.map { "${it.id}" to it.title })
        progress.value = Progress(0, albums.size, albums.first().title, 0f, 0, 0, false)
        MusicJobService.start(app)
        thread(name = "keep-music") {
            android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_BACKGROUND)
            var failed = 0; var done = 0; var bytes = 0L; var why = ""
            for ((i, a) in albums.withIndex()) {
                if (stop) break
                job.start("${a.id}")
                progress.value = Progress(i, albums.size, a.title, 0f, failed, bytes, false)
                runCatching {
                    Cool.rest(app) { !stop }
                    keep(app, a, if (again) emptyList() else songs?.filter { it.album == a.id }) { p -> progress.value = Progress(i, albums.size, a.title, p, failed, bytes, false); !stop }
                }.onSuccess { if (it != null) { done++; bytes += it; job.done("${a.id}") } }
                    .onFailure { failed++; why = it.message.orEmpty(); android.util.Log.w("SoundKeep", "${a.path}: $it"); job.failed("${a.id}", it.message) }
            }
            job.end(stop)
            val stopped = stop
            progress.value = Progress(done, albums.size, "", 1f, failed, bytes, true, why)
            stop = false
            // Done: said in a short message that goes by itself; only games that could not be kept leave a line.
            if (!stopped && failed == 0) {
                val said = if (done == 0) tr("No music was kept")
                    else if (songs != null && !again) trPlural(songs.size, "{1} song is kept ({2}): it plays without the game", "{1} songs are kept ({2}): they play without the game", songs.size, bytesText(bytes))
                    else trPlural(done, "The music of {1} game is kept ({2}): it plays without the game", "The music of {1} games is kept ({2}): it plays without the games", done, bytesText(bytes))
                android.os.Handler(android.os.Looper.getMainLooper()).post { toast(app, said) }
            }
            Soundtracks.changed()
        }
        return true
    }

    /**
     * The game [a] itself is here and has its songs: the entry its kept music had until now goes. What was said of those songs
     * stays in the tracker, which gives it to the game's own ([SoundTracker.give], to be called next, both within "together").
     */
    fun goesTo(context: Context, a: Soundtrack, parts: List<String>) {
        if (alone(a)) return
        val db = Soundtracks.db(context)
        for (part in parts) db.albumAt(file(context, a, part).path)?.takeIf { alone(it) }?.let { db.remove(it.id) }
    }

    /**
     * Kept music that no soundtrack here knows (a new phone, or the library was made again) comes back with its songs'
     * names; entries of kept music whose game is here after all, or whose file is gone, go.
     */
    fun readBack(context: Context, games: List<Game>) {
        // (On a card that is out: that says nothing about what is kept.)
        val dirs = folder(context).listFiles() ?: if (folder(context).exists() || !Soundtracks.folder(context).canRead()) return else emptyArray()
        if (!Soundtracks.mayRead(context, folder(context))) return
        val db = Soundtracks.db(context)
        val known = db.albums().filter { it.own }
        val mine = (known.filter { !alone(it) }.map { base(context, it) } +
            games.map { File(folder(context), SongFiles.fileName(it.system)).path + "/" + bare(it.path) }).groupBy { it.substringBeforeLast('/') }
        val there = HashSet<String>()
        // (Once: kept music that came back before its songs got their favourites, names and playlists again.)
        val late = !Soundtracks.prefs(context).getBoolean("kept_given", false)
        for (dir in dirs) for (f in dir.listFiles().orEmpty()) {
            if (!f.name.endsWith(END)) continue
            if (mine[f.parent].orEmpty().any { f.path == it + END || f.path.startsWith("$it - ") }) continue
            there += f.path
            val had = known.firstOrNull { it.path == f.path }
            if (had != null) { if (late && had.state == 1) runCatching { SoundTracker.give(context, had, "") }; continue }
            runCatching { SoundTracker.together {
                val o = JSONObject(OpenAlbum.open(f.path)?.use { it.about() } ?: return@together)
                val list = o.getJSONArray("songs")
                val songs = (0 until list.length()).map { list.getJSONArray(it) }.map { s ->
                    Song(0, 0, o.optString("part"), s.getString(0), s.getInt(1), s.getString(2), s.getInt(3) != SOUND, s.getDouble(4), s.getInt(5) == 1, s.getDouble(6).toFloat(), s.getInt(7), s.getString(8), false,
                        jingle = s.getInt(3) == JINGLE, sect = s.optString(9))
                }
                val id = db.ensure(o.getString("system"), "", true, f.path, o.getString("title"))
                db.found(id, "${f.length()}-${f.lastModified()}", "", songs)
                val cuts = o.optJSONArray("pieces") ?: JSONArray()
                val now = db.songs(id)
                (0 until cuts.length()).map { cuts.getJSONArray(it) }.groupBy { it.getInt(0) }.forEach { (at, l) ->
                    val w = songs.getOrNull(at)?.let { s -> now.firstOrNull { it.file == s.file && it.sub == s.sub } } ?: return@forEach
                    db.split(w, l.map { Triple(it.getDouble(1), it.getDouble(2), it.getInt(4) != SOUND) })
                    for (piece in db.piecesOf(w)) l.firstOrNull { kotlin.math.abs(it.getDouble(1) - piece.from) < 0.05 }?.let { db.rename(piece.id, it.getString(3)) }
                }
                db.album(id)?.let { SoundTracker.give(context, it, "") }
                Soundtracks.changed()
            } }.onFailure { android.util.Log.w("SoundKeep", "${f.path}: $it") }
        }
        for (a in known) if (alone(a) && a.path !in there) {
            if (!File(a.path).exists()) { db.remove(a.id); Soundtracks.changed(); continue }
            // (Its game was looked through already: its songs take over. Until then the kept ones stay.)
            val games = known.filter { !alone(it) && it.system == a.system && it.state == 1 && it.tunes > 0 && a.path.startsWith(base(context, it)) }
            if (games.isEmpty()) continue
            val part = keptFrom(a)?.second ?: continue
            games.firstOrNull { file(context, it, part).path == a.path }?.let { g ->
                SoundTracker.together { goesTo(context, g, listOf(part)); SoundTracker.give(context, g, db.printOf(g.id)) }
                Soundtracks.changed()
            }
        }
        if (late) Soundtracks.prefs(context).edit().putBoolean("kept_given", true).apply()
    }
}
