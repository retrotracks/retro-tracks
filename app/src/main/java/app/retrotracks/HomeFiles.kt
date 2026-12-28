package app.retrotracks

import android.content.Context
import android.os.StatFs
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.MainScope
import kotlinx.coroutines.launch
import java.io.File
import java.util.concurrent.ConcurrentHashMap
import kotlin.concurrent.thread

/**
 * What else lies in the app's folder ([DataFolder]), where the user can get at it and a new install finds it again: box art
 * and videos in "media", the user's own console files in "keys", and the settings ([SettingsFile]).
 *
 * "media" is laid out as ES-DE lays out its "downloaded_media": a folder for each console, in it "covers" and "videos", with
 * files named after the games'. Beside them, "my covers" and "my videos" are the user's: what lies there is shown first, and
 * the app never replaces it. (What another program put into "covers" and "videos" is shown as well.) Up to version 0.7 all this was in places only the app could open; [bring] takes it from there.
 */
object HomeFiles {
    const val COVERS = MediaFolder.COVERS
    const val VIDEOS = MediaFolder.VIDEOS
    private const val MINE = "my "
    private val ENDINGS = mapOf(COVERS to setOf("webp", "png", "jpg", "jpeg"), VIDEOS to setOf("mp4", "mkv", "webm", "m4v"))
    private fun ending(kind: String) = if (kind == COVERS) "webp" else "mp4"

    fun media(c: Context) = File(DataFolder.get(c), "media")
    private fun console(system: String) = system.ifEmpty { "other" }
    private fun dir(c: Context, system: String, kind: String) = File(File(media(c), console(system)), kind)

    /** The folder is there (or can be made), may be written to, and isn't being moved. */
    fun ready(c: Context) = mayRead() && !DataMove.running && DataFolder.get(c).let { it.isDirectory || it.parentFile?.isDirectory == true }

    // ---- where a game's picture and video are ---------------------------------------------------------------------------

    /** The app's own: what it downloaded. */
    fun own(c: Context, system: String, key: String, kind: String) = File(dir(c, system, kind), key + "." + ending(kind))
    /** One the user chose in the app. */
    fun chosen(c: Context, system: String, key: String, kind: String) = File(dir(c, system, MINE + kind), key + "." + ending(kind))

    /** The one there is of a game: the user's, else the app's. Not for the screen's thread. */
    fun find(c: Context, system: String, key: String, kind: String): File? = mine(c, system, key, kind)
        ?: own(c, system, key, kind).takeIf { it.isFile && it.length() > 0 }
        ?: listed(c, system, kind, kind, key)
        ?: (if (old) before(c, system, key, kind)?.takeIf { it.isFile && it.length() > 0 } else null)

    // (What the user put there, read again after half a minute: they do that behind the app's back.)
    private class Listed(val files: Map<String, File>, val at: Long)
    private val lists = ConcurrentHashMap<String, Listed>()
    fun mine(c: Context, system: String, key: String, kind: String): File? = listed(c, system, MINE + kind, kind, key)
    private fun listed(c: Context, system: String, sub: String, kind: String, key: String): File? {
        val now = android.os.SystemClock.elapsedRealtime()
        val dir = dir(c, system, sub)
        val l = lists[dir.path]?.takeIf { now - it.at < 30_000 } ?: Listed(dir.list().orEmpty().filter { !it.startsWith(".") && it.substringAfterLast('.', "").lowercase() in ENDINGS.getValue(kind) }
            .associate { it.substringBeforeLast('.').lowercase() to File(dir, it) }, now).also { lists[dir.path] = it }
        return l.files[key.lowercase()]?.takeIf { it.isFile && it.length() > 0 }
    }
    fun forget() = lists.clear()

    private var seen = 0L
    /** The app is in front again: pictures put into the folder in the meantime show at once. */
    fun look(context: Context) {
        if (!begun) return
        val c = context.applicationContext
        thread(name = "home-look", isDaemon = true) {
            runCatching {
                var n = 1L
                for (s in media(c).listFiles { f -> f.isDirectory }.orEmpty().sorted()) for (k in listOf(COVERS, VIDEOS)) for (d in listOf(k, MINE + k)) n = n * 31 + File(s, d).lastModified()
                if (seen != 0L && n != seen) shown()
                seen = n
            }
        }
    }

    /** What a file is written to: with the folders to it, which no gallery shows. */
    fun place(c: Context, f: File): File {
        f.parentFile?.mkdirs()
        File(media(c), ".nomedia").let { if (!it.exists()) runCatching { it.createNewFile() } }
        return f
    }

    /** The names (without their endings) of the games of a console that have one. */
    fun names(c: Context, system: String, kind: String): Set<String> = HashSet<String>().apply {
        for (d in listOfNotNull(dir(c, system, kind), dir(c, system, MINE + kind), before(c, system, "x", kind)?.parentFile.takeIf { old }))
            for (n in d.list().orEmpty()) if (!n.startsWith(".") && n.substringAfterLast('.', "").lowercase() in ENDINGS.getValue(kind)) add(n.substringBeforeLast('.'))
    }

    /** One picture or video, for the page where they are looked through. [mine]: put there or chosen by the user. */
    class Medium(val system: String, val kind: String, val file: File, val mine: Boolean)
    fun all(c: Context, kind: String): List<Medium> {
        fun of(root: File, sub: String?, mine: Boolean) = root.listFiles { f -> f.isDirectory && f.name != "names" }.orEmpty().flatMap { s ->
            (if (sub == null) s else File(s, sub)).listFiles { f -> f.isFile && !f.name.startsWith(".") && f.extension.lowercase() in ENDINGS.getValue(kind) && f.length() > 0 }.orEmpty().map { Medium(s.name, kind, it, mine) }
        }
        return of(media(c), kind, false) + of(media(c), MINE + kind, true) + (if (old) of(roots(c).getValue(kind), null, false) else emptyList())
    }

    // ---- from before 0.8 ------------------------------------------------------------------------------------------------

    /** Something may still lie where it was kept up to 0.7. */
    @Volatile private var old = true
    private fun roots(c: Context) = mapOf(COVERS to File(c.filesDir, "art"), VIDEOS to (c.getExternalFilesDir(null)?.let { File(it, "videos") } ?: File(c.filesDir, "videos")))
    private fun before(c: Context, system: String, key: String, kind: String): File? = File(File(roots(c).getValue(kind), console(system)), key + "." + ending(kind))

    @Volatile var bringing = false
        private set

    private var begun = false
    /** At the start, once the folder was chosen: what is still kept as before comes into the folder, and the settings are written there. */
    fun begin(context: Context) {
        val c = context.applicationContext
        SettingsFile.watch(c)
        if (!begun) {
            begun = true
            // (The speeds of a former install wait for their games: those are there after a scan.)
            MainScope().launch(Dispatchers.IO) { Soundtracks.progress.collect { if (it == null || it.ended) runCatching { SettingsFile.speeds(c) } } }
        }
        thread(name = "home-files", isDaemon = true, priority = Thread.MIN_PRIORITY + 1) {
            runCatching { keys(c) }.onFailure { Jobs.note(c, "The key files stay where they were: $it") }
            SettingsFile.save(c)
            runCatching { bring(c) }.onFailure { Jobs.note(c, "Box art and videos: $it") }
        }
    }

    private fun keys(c: Context) {
        if (!ready(c)) return
        for (f in Keys.before(c).listFiles { f -> f.isFile && !f.name.startsWith(".") }.orEmpty()) {
            val to = File(Keys.dir(c), f.name)
            if (!to.exists()) { SafeWrite.copy(f, to); if (!SongFiles.same(f, to)) to.delete() }
            if (SongFiles.same(f, to)) f.delete()
        }
    }

    /** One file after the other: copied, compared, and only then taken from its old place. Goes on at the next start when it is cut short. */
    private fun bring(c: Context) {
        synchronized(this) { if (bringing) return; bringing = true }
        try {
            var n = 0; var bytes = 0L; var full = false
            for ((kind, root) in roots(c)) for (console in root.listFiles { f -> f.isDirectory && f.name != "names" }.orEmpty()) {
                for (f in console.listFiles().orEmpty()) {
                    // (The marks "looked for, not there" of videos go to those of box art, which stay in the app.)
                    if (kind == VIDEOS && f.extension == "novideo") { File(BoxArt.marks(c, console.name).apply { mkdirs() }, f.name).writeText(""); f.delete(); continue }
                    if (f.extension != ending(kind) || f.name.startsWith(".")) continue
                    if (f.length() == 0L) { f.delete(); continue }
                    if (!ready(c)) return
                    val to = own(c, console.name, f.nameWithoutExtension, kind)
                    if (!to.exists()) {
                        if (StatFs(media(c).let { m -> generateSequence(m) { it.parentFile }.first { it.exists() } }.path).availableBytes < f.length() + (64L shl 20)) { full = true; break }
                        place(c, to)
                        if (!f.renameTo(to)) { SafeWrite.copy(f, to); if (!SongFiles.same(f, to)) { to.delete(); error("a copy is not like its original: $to") } }
                        n++; bytes += to.length()
                    }
                    // (Another one there is newer: it was downloaded since.)
                    f.delete()
                    if (n % 100 == 0) shown()
                }
                if (kind == VIDEOS) console.delete()
            }
            roots(c).getValue(VIDEOS).delete()
            if (!full) old = false
            if (n > 0 || full) { shown(); Jobs.note(c, "Box art and videos: $n files, ${bytesText(bytes)}, are in the Retro Tracks folder now" + if (full) "; the rest stays where it was: the storage is full" else "") }
        } finally { bringing = false }
    }

    /** What shows pictures looks again. */
    fun shown() { forget(); SoundtrackArt.forget(); BoxArt.version.value++ }
}
