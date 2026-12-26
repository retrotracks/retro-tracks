package app.retrotracks

import android.content.Context
import java.io.File
import java.util.concurrent.ConcurrentHashMap

/**
 * A media folder of another app that scrapes with ScreenScraper, if the user points at one: ES-DE's "downloaded_media", or
 * one laid out like it (a folder for each console, in it "covers" and "videos", files named after the games'). What is
 * there is used and needn't be scraped again; what the Scrape page fetches is added. Nothing there is ever replaced or
 * deleted: a picture chosen here, or scraped again, is kept in this app's own folder and shown instead.
 */
object MediaFolder {
    const val COVERS = "covers"
    const val VIDEOS = "videos"
    private val ENDINGS = mapOf(COVERS to setOf("png", "jpg", "jpeg", "webp"), VIDEOS to setOf("mp4", "mkv", "webm", "avi", "m4v"))

    /** The folder the user picked; null: this app's own is used. */
    fun picked(c: Context): String? = Soundtracks.prefs(c).getString("media_folder", null)
    fun pick(c: Context, path: String?) {
        Soundtracks.prefs(c).edit().putString("media_folder", path).apply()
        forget()
        SoundtrackArt.forget(); BoxArt.version.value++
    }

    /** Where the consoles' folders are: in the one that was picked, or in its "downloaded_media" or "media". Null: none picked, or it is not there now. */
    fun root(c: Context): File? {
        val dir = File(picked(c) ?: return null)
        return listOf("downloaded_media", "ES-DE/downloaded_media", "media").map { File(dir, it) }.firstOrNull { it.isDirectory } ?: dir.takeIf { it.isDirectory }
    }

    // What is there, read once for each console: "covers/zelda" to the file.
    private class Listed(val files: Map<String, File>, val at: Long)
    private val lists = ConcurrentHashMap<String, Listed>()
    fun forget() = lists.clear()

    private fun consoles(c: Context, root: File, system: String) = root.listFiles { f -> f.isDirectory }.orEmpty()
        .filter { it.name.equals(system, true) || Catalogue.ofFolder(c, it.name)?.id == system }

    private fun listed(c: Context, system: String): Map<String, File> {
        val now = android.os.SystemClock.elapsedRealtime()
        lists[system]?.takeIf { now - it.at < 10 * 60_000 }?.let { return it.files }
        synchronized(this) {
            lists[system]?.takeIf { now - it.at < 10 * 60_000 }?.let { return it.files }
            val files = HashMap<String, File>()
            val root = root(c)
            if (root != null) for (dir in consoles(c, root, system)) for ((kind, endings) in ENDINGS)
                File(dir, kind).walkTopDown().maxDepth(5).onFail { _, _ -> }.filter { it.isFile && it.extension.lowercase() in endings && it.length() > 0 }
                    .forEach { files.putIfAbsent(kind + "/" + it.nameWithoutExtension.lowercase(), it) }
            lists[system] = Listed(files, now)
            return files
        }
    }

    /** The picture ([COVERS]) or the clip ([VIDEOS]) there is of the game at [path]. Not for the main thread. */
    fun file(c: Context, system: String, path: String, kind: String): File? =
        if (picked(c) == null) null else listed(c, system)[kind + "/" + File(path).nameWithoutExtension.lowercase()]

    /** How many pictures and clips it has for the games of the library. */
    fun counts(c: Context, games: List<Game>): Pair<Int, Int> =
        games.count { file(c, it.system, it.path, COVERS) != null } to games.count { file(c, it.system, it.path, VIDEOS) != null }

    /** Adds what was scraped for the game at [path]; false when there is no such folder, it can't be written to, or it has one already. */
    fun add(c: Context, system: String, path: String, kind: String, bytes: ByteArray): Boolean {
        val root = root(c) ?: return false
        if (file(c, system, path, kind) != null) return false
        val ending = when {
            kind == VIDEOS -> "mp4"
            bytes.size > 8 && bytes[0] == 0x89.toByte() && bytes[1] == 'P'.code.toByte() -> "png"
            bytes.size > 8 && bytes[0] == 0xFF.toByte() && bytes[1] == 0xD8.toByte() -> "jpg"
            else -> return false
        }
        return runCatching {
            // (The console's folder as that app calls it, or as it would call it.)
            val dir = consoles(c, root, system).firstOrNull() ?: File(root, if (root.name == "media") system else Catalogue.of(c, system)?.folders?.firstOrNull() ?: system)
            // (ES-DE names a game in a folder of its console's with that folder.)
            val inside = Library.get(c).db.folders().map { it.dir.path }.filter { path.startsWith("$it/") }.maxByOrNull { it.length }?.let { File(path).parent.orEmpty().removePrefix(it).trim('/') }.orEmpty()
            val to = File(File(dir, kind).let { if (inside.isEmpty()) it else File(it, inside) }, File(path).nameWithoutExtension + "." + ending)
            if (to.exists()) return false
            SafeWrite.write(to) { it.write(bytes) }
            synchronized(this) { lists[system]?.let { l -> lists[system] = Listed(l.files + (kind + "/" + to.nameWithoutExtension.lowercase() to to), l.at) } }
            true
        }.getOrElse { Jobs.note(c, "Media folder: ${it.message}"); false }
    }
}
