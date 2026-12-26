package app.retrotracks

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.ConnectivityManager
import android.net.NetworkCapabilities
import android.net.Uri
import kotlinx.coroutines.flow.MutableStateFlow
import org.json.JSONObject
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.util.concurrent.LinkedBlockingDeque
import kotlin.concurrent.thread

/**
 * Box art from the libretro collection (the one RetroArch uses), for games in the user's own
 * folders. One request at a time with a pause in between, what is on the screen first, only on Wi-Fi unless allowed
 * otherwise, and each picture once: they are kept, smaller, in the app's own folder. A switch in the settings turns it off.
 */
object BoxArt {
    private const val AGENT = "RetroTracks/${BuildConfig.VERSION_NAME} (Android; box art)"
    private const val PICTURES = "https://thumbnails.libretro.com/"
    private const val KEPT = "https://raw.githubusercontent.com/libretro-thumbnails/"
    private const val NAMES = "https://api.github.com/repos/libretro-thumbnails/"
    private const val MONTH = 30L * 24 * 3600 * 1000
    private const val PAUSE = 350L
    private const val SIDE = 640

    /** Goes up when a picture arrives: covers look again. */
    val version = MutableStateFlow(0)
    /** How many pictures are still to be looked for (0: at rest). */
    val waiting = MutableStateFlow(0)

    private fun prefs(c: Context) = Soundtracks.prefs(c)
    fun on(c: Context) = prefs(c).getBoolean("art_on", true)
    fun setOn(c: Context, on: Boolean) { prefs(c).edit().putBoolean("art_on", on).apply(); if (!on) forgetQueue() }
    fun anyNetwork(c: Context) = prefs(c).getBoolean("art_mobile", false)
    fun setAnyNetwork(c: Context, on: Boolean) = prefs(c).edit().putBoolean("art_mobile", on).apply()

    private fun dir(c: Context) = File(c.filesDir, "art")
    private fun folder(c: Context, system: String) = File(dir(c), system.ifEmpty { "other" })
    internal fun key(path: String) = SongFiles.fileName(File(path).nameWithoutExtension).take(120)
    private fun picture(c: Context, system: String, path: String) = File(folder(c, system), key(path) + ".webp")
    /** Looked for and not there (asked again after a month). */
    private fun none(c: Context, system: String, path: String) = File(folder(c, system), key(path) + ".none")

    /** Not to be had anywhere, said the scraper. */
    internal fun nothing(c: Context, system: String, path: String) = File(folder(c, system), key(path) + ".noart")
    /** What is kept for a console: file names, and when each was written. */
    internal fun kept(c: Context, system: String): Map<String, Long> = folder(c, system).listFiles().orEmpty().associate { it.name to it.lastModified() }

    private fun own(c: Context, system: String, path: String) = picture(c, system, path).takeIf { it.isFile && it.length() > 0 }
    fun have(c: Context, system: String, path: String) = own(c, system, path) != null || MediaFolder.file(c, system, path, MediaFolder.COVERS) != null
    /** Keeps [bytes] (any picture) as the game's box art. */
    fun put(c: Context, system: String, path: String, bytes: ByteArray): Boolean {
        save(small(bytes) ?: return false, picture(c, system, path))
        SoundtrackArt.forget(); version.value++
        return true
    }
    /** Looks for the game's picture in the libretro collection now. Not for the main thread. */
    fun fromCollection(c: Context, g: Game): Boolean {
        save(find(c, g.system, g.path) ?: return false, picture(c, g.system, g.path))
        SoundtrackArt.forget(); version.value++
        return true
    }

    /** The picture kept for the game at [path]; when there is none yet, it is looked for. */
    fun file(c: Context, system: String, path: String): File? {
        (own(c, system, path) ?: MediaFolder.file(c, system, path, MediaFolder.COVERS))?.let { return it }
        want(c, system, path)
        return null
    }

    /** A picture of the user's own ([from] null: away with it, the collection's is fetched again). */
    fun setOwn(c: Context, system: String, path: String, from: Uri?): Boolean {
        val f = picture(c, system, path)
        none(c, system, path).delete()
        if (from == null) f.delete()
        else {
            val b = runCatching { c.contentResolver.openInputStream(from)?.use { it.readBytes() } }.getOrNull()?.let(::small) ?: return false
            save(b, f)
        }
        SoundtrackArt.forget(); version.value++
        return true
    }

    // ---- fetching ---------------------------------------------------------------------------------------------------

    private class Want(val system: String, val path: String)
    private val queue = LinkedBlockingDeque<Want>()
    private val asked = HashSet<String>()
    private var worker: Thread? = null

    private fun forgetQueue() = synchronized(asked) { queue.clear(); asked.clear(); waiting.value = 0 }

    /** The newest wish goes first: that is what is on the screen. */
    private fun want(c: Context, system: String, path: String) {
        if (!on(c) || path.isEmpty()) return
        val no = none(c, system, path)
        if (no.isFile && System.currentTimeMillis() - no.lastModified() < MONTH) return
        synchronized(asked) {
            if (!asked.add(path)) return
            queue.addFirst(Want(system, path)); waiting.value = queue.size
            if (worker == null) worker = thread(name = "box-art", isDaemon = true, priority = Thread.MIN_PRIORITY + 1) { work(c.applicationContext) }
        }
    }

    /** On a network that may be used: Wi-Fi, or any when "Scrape on mobile data" is on. */
    fun allowed(c: Context): Boolean {
        val m = c.getSystemService(ConnectivityManager::class.java)
        val n = m.getNetworkCapabilities(m.activeNetwork ?: return false) ?: return false
        return n.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET) && (anyNetwork(c) || n.hasCapability(NetworkCapabilities.NET_CAPABILITY_NOT_METERED))
    }

    private fun work(c: Context) {
        var wrong = 0
        while (true) {
            val w = queue.poll(20, java.util.concurrent.TimeUnit.SECONDS)
            if (w == null) { synchronized(asked) { if (queue.isEmpty()) { worker = null; waiting.value = 0; return } }; continue }
            waiting.value = queue.size
            // No network, or the site is down: what is waiting is forgotten, and asked for again when it is next seen.
            if (!allowed(c) || wrong >= 4) {
                Jobs.note(c, if (wrong >= 4) "Box art: the site doesn't answer, tried again later" else "Box art: waits for Wi-Fi")
                synchronized(asked) { asked.clear(); queue.clear(); worker = null; waiting.value = 0 }
                return
            }
            runCatching { find(c, w.system, w.path) }
                .onSuccess { b ->
                    wrong = 0
                    if (b != null) { save(b, picture(c, w.system, w.path)); SoundtrackArt.forget(); version.value++ }
                    else Jobs.note(c, "No box art for ${File(w.path).name}")
                    if (b == null) none(c, w.system, w.path).apply { parentFile?.mkdirs(); writeText("") }
                }
                .onFailure { wrong++; Jobs.note(c, "Box art for ${File(w.path).name}: $it") }
            synchronized(asked) { asked.remove(w.path) }
        }
    }

    private fun find(c: Context, system: String, path: String): Bitmap? {
        val game = Library.get(c).db.gameByPath(path) ?: Game(system, path, File(path).nameWithoutExtension, LibraryDb.cleanTitle(File(path).nameWithoutExtension))
        for (database in Catalogue.of(c, system)?.databases.orEmpty()) {
            val name = pick(names(c, database) ?: continue, game) ?: continue
            var bytes = picture(database, name) ?: error("$name is listed but not there")
            // Some pictures are only a pointer to another of the same game.
            if (bytes.size < 400) bytes.decodeToString().trim().takeIf { it.endsWith(".png") }?.let { other ->
                bytes = picture(database, other.substringAfterLast('/').dropLast(4)) ?: continue
            }
            return small(bytes) ?: continue
        }
        return null
    }

    /** How often the first server had not what the list says is there: it is empty at times, and then left alone until the next start. */
    private var empty = 0

    /** A picture by its name, from the collection's own server or, when that fails, from where the collection is kept. */
    private fun picture(database: String, name: String): ByteArray? {
        val file = "/Named_Boxarts/" + Uri.encode(name) + ".png"
        if (empty < 3) runCatching { get(PICTURES + Uri.encode(database) + file) }.getOrNull()?.let { empty = 0; return it }
        empty++
        return get(KEPT + database.replace(' ', '_') + "/master" + file)
    }

    private var last = 0L
    /** One answer of a site; null: not there. */
    @Synchronized private fun get(url: String): ByteArray? {
        val wait = last + PAUSE - System.currentTimeMillis()
        if (wait > 0) Thread.sleep(wait)
        val c = URL(url).openConnection() as HttpURLConnection
        c.connectTimeout = 15_000; c.readTimeout = 60_000
        c.setRequestProperty("User-Agent", AGENT)
        try {
            return when (val code = c.responseCode) {
                200 -> c.inputStream.use { it.readBytes() }
                404 -> null
                else -> error("the site answered $code")
            }
        } finally { c.disconnect(); last = System.currentTimeMillis() }
    }

    private fun small(bytes: ByteArray): Bitmap? {
        val o = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeByteArray(bytes, 0, bytes.size, o)
        val big = maxOf(o.outWidth, o.outHeight)
        if (big <= 0) return null
        val b = BitmapFactory.decodeByteArray(bytes, 0, bytes.size, BitmapFactory.Options().apply { inSampleSize = Integer.highestOneBit((big / SIDE).coerceAtLeast(1)) }) ?: return null
        val now = maxOf(b.width, b.height)
        return if (now <= SIDE) b else Bitmap.createScaledBitmap(b, b.width * SIDE / now, b.height * SIDE / now, true)
    }

    private fun save(b: Bitmap, to: File) {
        to.parentFile?.mkdirs()
        @Suppress("DEPRECATION") val kind = if (android.os.Build.VERSION.SDK_INT >= 30) Bitmap.CompressFormat.WEBP_LOSSY else Bitmap.CompressFormat.WEBP
        SafeWrite.write(to) { b.compress(kind, 86, it) }
    }

    // ---- which picture is this game's -------------------------------------------------------------------------------

    private class Names(val all: List<String>) { val plain: List<String> = all.map { Soundtracks.plain(LibraryDb.cleanTitle(it)) } }
    private val lists = java.util.concurrent.ConcurrentHashMap<String, Names>()

    /** The names of one console's pictures, read once a month. */
    @Synchronized private fun names(c: Context, database: String): Names? = lists[database] ?: run {
        val file = File(dir(c), "names/${SongFiles.fileName(database)}.txt")
        if (!file.isFile || System.currentTimeMillis() - file.lastModified() > MONTH) {
            val tree = get(NAMES + database.replace(' ', '_') + "/git/trees/master:Named_Boxarts")?.decodeToString()?.let { JSONObject(it).optJSONArray("tree") }
            val all = (0 until (tree?.length() ?: 0)).map { tree!!.getJSONObject(it).optString("path") }.filter { it.endsWith(".png", true) }.map { it.dropLast(4) }
            file.parentFile?.mkdirs()
            file.writeTextSafe(all.joinToString("\n"))
        }
        file.readLines().filter { it.isNotBlank() }.takeIf { it.isNotEmpty() }?.let { Names(it) }?.also { lists[database] = it }
    }

    /** A game's name as these lists spell it. */
    private fun listed(name: String) = name.replace(Regex("""[&*/:`<>?\\|"]"""), "_")
    private val REGIONS = listOf("(USA", "(World", "(Europe", "(Japan")

    /** The picture that is [game]'s: its file's very name, else the closest title (the same figures in both). */
    private fun pick(names: Names, game: Game): String? {
        names.all.firstOrNull { it == listed(game.name) }?.let { return it }
        val want = Soundtracks.plain(game.displayTitle)
        val words = want.split(' ').toSet()
        var best = -1; var most = 0.72f; var rank = 99
        for ((i, p) in names.plain.withIndex()) {
            val v = if (p == want || p.replace(" ", "") == want.replace(" ", "")) 1f else {
                val q = p.split(' ').toSet()
                if (q.filter { it.all(Char::isDigit) }.toSet() != words.filter { it.all(Char::isDigit) }.toSet()) 0f
                else { val both = q.intersect(words).size; both.toFloat() / (q.size + words.size - both) * 0.95f }
            }
            if (v < most) continue
            val r = REGIONS.indexOfFirst { names.all[i].contains(it) }.let { if (it < 0) REGIONS.size else it }
            if (v > most || r < rank) { best = i; most = v; rank = r }
        }
        return names.all.getOrNull(best)
    }
}
