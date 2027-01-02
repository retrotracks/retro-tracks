package app.retrotracks

import android.content.Context
import android.os.Handler
import android.os.Looper
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.Base64
import kotlinx.coroutines.flow.MutableStateFlow
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.security.KeyStore
import java.util.concurrent.atomic.AtomicInteger
import java.util.zip.CRC32
import java.util.zip.ZipFile
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec
import kotlin.concurrent.thread

/** The short gameplay videos ScreenScraper has: one for each game, shown on Now playing. */
object GameVideos {
    /** Where a clip is written to, in the app's folder ([HomeFiles]). */
    fun to(c: Context, system: String, path: String) = HomeFiles.own(c, system, BoxArt.key(path), HomeFiles.VIDEOS)
    /** The game's video, when it was scraped. */
    fun file(c: Context, system: String, path: String): File? = HomeFiles.find(c, system, BoxArt.key(path), HomeFiles.VIDEOS) ?: MediaFolder.file(c, system, path, MediaFolder.VIDEOS)
    /** Looked for, and the site has none. */
    internal fun none(c: Context, system: String, path: String) = File(BoxArt.marks(c, system), BoxArt.key(path) + ".novideo")
}

/**
 * ScreenScraper (screenscraper.fr): box art and, when asked for, videos of the user's own games. Started on the Scrape
 * page, console by console; a free account of the user's own gets more a day. On Wi-Fi unless mobile data is allowed, and
 * only what isn't here yet, unless everything is asked for again.
 */
object Scraper {
    private const val API = "https://api.screenscraper.fr/api2"
    private const val AGENT = "RetroTracks/${BuildConfig.VERSION_NAME} (Android)"
    private const val QUARTER = 90L * 24 * 3600 * 1000

    /** What ScreenScraper calls our consoles. */
    private val SYSTEMS = mapOf("nes" to 3, "fds" to 106, "snes" to 4, "gb" to 9, "gbc" to 10, "gba" to 12, "vb" to 11, "n64" to 14, "n64dd" to 122, "nds" to 15, "n3ds" to 17,
        "gc" to 13, "wii" to 16, "wiiu" to 18, "switch" to 225, "psx" to 57, "ps2" to 58, "ps3" to 59, "psp" to 61, "psvita" to 62, "xbox" to 32, "xbox360" to 33,
        "sg1000" to 109, "sms" to 2, "gg" to 21, "genesis" to 1, "segacd" to 20, "32x" to 19, "saturn" to 22, "dreamcast" to 23, "pcecd" to 114, "neocd" to 70, "3do" to 29,
        "cdi" to 133, "cd32" to 130, "cdtv" to 129, "c64" to 66, "amiga" to 64, "a2600" to 26, "a5200" to 40, "a7800" to 41, "lynx" to 28, "jaguar" to 27, "atari800" to 43, "atarist" to 42, "vic20" to 73, "arduboy" to 263)
    fun covers(system: String) = system in SYSTEMS

    // The app's own key for the site, put in when it is built (see build.gradle.kts). Without it there is no Scrape page.
    private val key: Pair<String, String>? by lazy {
        val b = BuildConfig.SCREENSCRAPER.chunked(2).mapNotNull { it.toIntOrNull(16) }.mapIndexed { i, v -> (v xor ((0x5A + i * 7) and 0xFF)).toByte() }.toByteArray()
        b.decodeToString().split('\n').takeIf { it.size == 2 && it[0].isNotEmpty() && it[1].isNotEmpty() }?.let { it[0] to it[1] }
    }
    val available get() = key != null

    /** What went wrong, in plain words; [stop]: no other game would get an answer either. */
    class Problem(message: String, val stop: Boolean = false) : Exception(message)

    // ---- the account ------------------------------------------------------------------------------------------------

    /** What the site says of the user's account. */
    class Account(val user: String, val used: Int, val most: Int, val threads: Int)

    /** Goes up when someone signs in or out, or the site counted another request. */
    val accountVersion = MutableStateFlow(0)
    private fun prefs(c: Context) = c.getSharedPreferences("scraper", Context.MODE_PRIVATE)
    fun account(c: Context): Account? = prefs(c).let { p ->
        p.getString("user", null)?.let { Account(it, p.getInt("used", 0), p.getInt("most", 0), p.getInt("threads", 1).coerceIn(1, 4)) }
    }

    /** Asks the site whether [user] and [password] are right, and keeps them. Not for the main thread. */
    fun signIn(c: Context, user: String, password: String): Account {
        val o = ask("ssuserInfos.php", login(user.trim(), password))?.optJSONObject("response")?.optJSONObject("ssuser")
            ?: throw Problem(tr("ScreenScraper doesn't know this name and password"))
        prefs(c).edit().putString("user", user.trim()).putString("secret", Locker.close(password)).apply()
        count(c, o)
        return account(c)!!
    }

    fun signOut(c: Context) { prefs(c).edit().remove("user").remove("secret").remove("used").remove("most").remove("threads").apply(); accountVersion.value++ }

    private fun count(c: Context, o: JSONObject) {
        prefs(c).edit().putInt("used", o.optString("requeststoday").toIntOrNull() ?: 0).putInt("most", o.optString("maxrequestsperday").toIntOrNull() ?: 0)
            .putInt("threads", o.optString("maxthreads").toIntOrNull() ?: 1).apply()
        accountVersion.value++
    }

    /** The password is kept locked with a key that never leaves this phone. */
    private object Locker {
        private const val NAME = "screenscraper"
        private fun key(): SecretKey {
            val store = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
            (store.getKey(NAME, null) as? SecretKey)?.let { return it }
            return KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore").apply {
                init(KeyGenParameterSpec.Builder(NAME, KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT)
                    .setBlockModes(KeyProperties.BLOCK_MODE_GCM).setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE).build())
            }.generateKey()
        }
        fun close(text: String): String {
            val cipher = Cipher.getInstance("AES/GCM/NoPadding").apply { init(Cipher.ENCRYPT_MODE, key()) }
            return Base64.encodeToString(cipher.iv, Base64.NO_WRAP) + ":" + Base64.encodeToString(cipher.doFinal(text.toByteArray()), Base64.NO_WRAP)
        }
        fun open(locked: String): String? = runCatching {
            val (iv, text) = locked.split(':').map { Base64.decode(it, Base64.NO_WRAP) }
            Cipher.getInstance("AES/GCM/NoPadding").apply { init(Cipher.DECRYPT_MODE, key(), GCMParameterSpec(128, iv)) }.doFinal(text).decodeToString()
        }.getOrNull()
    }

    // ---- asking -----------------------------------------------------------------------------------------------------

    private fun q(s: String) = URLEncoder.encode(s, "UTF-8")
    private fun login(user: String, password: String) = "&ssid=${q(user)}&sspassword=${q(password)}"
    private fun mine(c: Context): String {
        val p = prefs(c)
        return login(p.getString("user", null) ?: return "", p.getString("secret", null)?.let(Locker::open) ?: return "")
    }
    /** No key and no password in what is shown or logged. */
    private fun clean(s: String) = s.replace(Regex("""((?:dev|ss)(?:id|password))=[^&\s"]*"""), "$1=…").replace(Regex("<[^>]+>"), " ").trim().take(160)

    /** An answer of the site; null: it doesn't have that. */
    private fun ask(page: String, query: String): JSONObject? {
        val (id, word) = key ?: throw Problem(tr("This build can't use ScreenScraper"), stop = true)
        for (turn in 0..3) {
            val c = URL("$API/$page?devid=${q(id)}&devpassword=${q(word)}&softname=RetroTracks&output=json$query").openConnection() as HttpURLConnection
            try {
                c.connectTimeout = 20_000; c.readTimeout = 45_000
                c.setRequestProperty("User-Agent", AGENT)
                val code = c.responseCode
                if (code < 400) {
                    val text = c.inputStream.use { it.readBytes().decodeToString() }
                    return runCatching { JSONObject(text) }.getOrElse { throw Problem(tr("ScreenScraper answered: {1}", clean(text))) }
                }
                val said = clean(c.errorStream?.use { it.readBytes().decodeToString() }.orEmpty())
                when (code) {
                    404 -> return null
                    // (Too much at once: a moment later it goes on.)
                    429 -> if (turn == 3) throw Problem(tr("ScreenScraper is busy. Try again later."), stop = true) else { Thread.sleep(8_000L * (turn + 1)); continue }
                    430, 431 -> throw Problem(tr("Today's requests are used up. ScreenScraper counts anew tomorrow."), stop = true)
                    401, 423 -> throw Problem(tr("ScreenScraper is only open to its members right now. Sign in, or try again later."), stop = true)
                    403 -> throw Problem(if (query.contains("&ssid=")) tr("ScreenScraper refused the sign-in") else tr("ScreenScraper refused: {1}", said), stop = true)
                    400 -> return null
                    else -> throw Problem(tr("ScreenScraper answered {1}", "$code $said"))
                }
            } catch (e: java.io.IOException) {
                throw Problem(tr("ScreenScraper can't be reached"))
            } finally { c.disconnect() }
        }
        return null
    }

    private fun download(url: String): ByteArray? {
        val c = URL(url).openConnection() as HttpURLConnection
        try {
            c.connectTimeout = 20_000; c.readTimeout = 120_000
            c.setRequestProperty("User-Agent", AGENT)
            if (c.responseCode != 200 || c.contentType.orEmpty().startsWith("text/")) return null  // (NOMEDIA, and error pages)
            return c.inputStream.use { it.readBytes() }.takeIf { it.size > 200 }
        } catch (e: java.io.IOException) {
            throw Problem(tr("ScreenScraper can't be reached"))
        } finally { c.disconnect() }
    }

    private fun norm(t: String) = t.lowercase().replace(Regex("""\(.*?\)|\[.*?]"""), "").replace("&", "and").replace(Regex("[^a-z0-9]"), "")

    /** What the site knows a file by: its name, size and check sum (of what is in the zip, for a zipped cartridge). */
    private fun fingerprint(f: File): Triple<String, Long, String?> {
        if (f.isDirectory) return Triple(f.name, 0L, null)
        if (f.extension.equals("zip", true)) runCatching {
            ZipFile(f).use { z -> z.entries().toList().filter { !it.isDirectory }.maxByOrNull { it.size }?.let { e ->
                return Triple(e.name.substringAfterLast('/'), e.size, "%08X".format(e.crc).takeIf { e.crc > 0 }) } }
        }
        val crc = if (f.length() > 64L shl 20) null else runCatching {
            val sum = CRC32(); val block = ByteArray(1 shl 16)
            f.inputStream().use { i -> while (true) { val n = i.read(block); if (n < 0) break; sum.update(block, 0, n) } }
            "%08X".format(sum.value)
        }.getOrNull()
        return Triple(f.name, f.length(), crc)
    }

    /** The game as the site has it: by its file, else by its title (only a game of exactly that name). */
    private fun find(c: Context, g: Game): JSONObject? {
        val system = SYSTEMS[g.system] ?: return null
        val (name, size, crc) = fingerprint(File(g.path))
        val a = ask("jeuInfos.php", mine(c) + "&systemeid=$system&romtype=rom&romnom=${q(name)}&romtaille=$size" + (crc?.let { "&crc=$it" } ?: ""))?.optJSONObject("response")
        a?.optJSONObject("ssuser")?.let { count(c, it) }
        a?.optJSONObject("jeu")?.let { return it }
        for (title in listOf(g.displayTitle, g.name).map { it.trim() }.distinctBy(::norm)) {
            val want = norm(title).ifEmpty { continue }
            val all = ask("jeuRecherche.php", mine(c) + "&systemeid=$system&recherche=${q(title)}")?.optJSONObject("response")?.optJSONArray("jeux") ?: continue
            for (j in all.objects()) if (j.optJSONArray("noms").objects().any { norm(it.optString("text")) == want }) return j
        }
        return null
    }

    private fun JSONArray?.objects(): List<JSONObject> = this?.let { a -> (0 until a.length()).mapNotNull { a.optJSONObject(it) } }.orEmpty()

    private val REGIONS = listOf("(USA" to "us", "(World" to "wor", "(Europe" to "eu", "(Japan" to "jp")
    /** The first of [types] the game has: of the region its file's name says, else any. */
    private fun media(jeu: JSONObject, g: Game, vararg types: String): String? {
        val all = jeu.optJSONArray("medias").objects()
        val regions = listOfNotNull(REGIONS.firstOrNull { it.first in g.name }?.second) + listOf("us", "wor", "eu", "ss", "jp")
        for (t in types) {
            val l = all.filter { it.optString("type") == t && it.optString("url").isNotEmpty() }
            (regions.firstNotNullOfOrNull { r -> l.firstOrNull { it.optString("region") == r } } ?: l.firstOrNull())?.let { return it.getString("url") }
        }
        return null
    }

    // ---- the job ----------------------------------------------------------------------------------------------------

    class Progress(val done: Int, val total: Int, val now: String, val got: Int, /** Games the site has nothing for. */ val none: Int, val ended: Boolean, /** Why it ended early. */ val why: String = "")
    val progress = MutableStateFlow<Progress?>(null)
    val running get() = progress.value?.ended == false
    @Volatile private var stopped = false
    fun stop() { stopped = true }

    private fun fresh(at: Long?) = at != null && System.currentTimeMillis() - at < QUARTER

    /** The games among [games] that have no box art, or with [videos] no video, and weren't looked up in vain lately. */
    fun missing(c: Context, games: List<Game>, videos: Boolean): List<Game> = games.groupBy { it.system }.flatMap { (system, l) ->
        if (!covers(system)) return@flatMap emptyList()
        val vain = BoxArt.vain(c, system)
        val art = HomeFiles.names(c, system, HomeFiles.COVERS)
        val films = if (videos) HomeFiles.names(c, system, HomeFiles.VIDEOS) else emptySet()
        l.filter { g ->
            val k = BoxArt.key(g.path)
            (k !in art && !fresh(vain["$k.noart"]) && MediaFolder.file(c, system, g.path, MediaFolder.COVERS) == null) ||
                (videos && k !in films && !fresh(vain["$k.novideo"]) && MediaFolder.file(c, system, g.path, MediaFolder.VIDEOS) == null)
        }
    }

    /** Scrapes [games] in the background: what is missing, or with [again] everything anew. False when it is at it already. */
    @Synchronized fun start(c: Context, games: List<Game>, videos: Boolean, again: Boolean): Boolean {
        if (running || DataMove.running || games.isEmpty()) return false
        val app = c.applicationContext
        stopped = false
        progress.value = Progress(0, games.size, games.first().displayTitle, 0, 0, false)
        MusicJobService.start(app)
        thread(name = "scrape", priority = Thread.MIN_PRIORITY + 1) {
            val next = AtomicInteger(); val done = AtomicInteger(); val got = AtomicInteger(); val none = AtomicInteger(); val failed = AtomicInteger()
            val why = java.util.concurrent.atomic.AtomicReference("")
            fun say(now: String, ended: Boolean = false) { progress.value = Progress(done.get(), games.size, now, got.get(), none.get(), ended, why.get()) }
            Jobs.note(app, "Scraping ${games.size} games" + (if (videos) " with videos" else "") + (if (again) ", all anew" else ""))
            val workers = (1..(account(app)?.threads ?: 1).coerceAtMost(games.size)).map { n ->
                thread(name = "scrape-$n", priority = Thread.MIN_PRIORITY + 1) {
                    while (!stopped) {
                        val g = games.getOrNull(next.getAndIncrement()) ?: break
                        if (!waitForNet(app) { say(it) }) { why.compareAndSet("", if (stopped) "" else tr("No Wi-Fi")); stopped = true; break }
                        say(g.displayTitle)
                        try { if (one(app, g, videos, again)) got.incrementAndGet() else none.incrementAndGet() }
                        catch (e: Problem) {
                            Jobs.note(app, "Scraping ${g.name}: ${e.message}")
                            if (e.stop || failed.incrementAndGet() >= 8) { why.compareAndSet("", e.message.orEmpty()); stopped = true }
                        } catch (e: Exception) { Jobs.note(app, "Scraping ${g.name}: ${e.javaClass.simpleName}"); none.incrementAndGet() }
                        done.incrementAndGet()
                        say(g.displayTitle)
                    }
                }
            }
            workers.forEach { it.join() }
            Jobs.note(app, "Scraping ended: ${got.get()} found, ${none.get()} not found" + why.get().let { if (it.isEmpty()) "" else ", $it" })
            say("", ended = true)
            Handler(Looper.getMainLooper()).post {
                toast(app, why.get().ifEmpty { tr("Scraped: {1} found, {2} not found", got.get(), none.get()) })
            }
        }
        return true
    }

    /** Waits for a network it may use, for half an hour at most. */
    private fun waitForNet(c: Context, say: (String) -> Unit): Boolean {
        val until = System.currentTimeMillis() + 30 * 60_000
        while (!BoxArt.allowed(c)) {
            if (stopped || System.currentTimeMillis() > until) return false
            say(tr("Waiting for Wi-Fi…")); Thread.sleep(3_000)
        }
        return !stopped
    }

    /** One game; whether anything was found for it. */
    private fun one(c: Context, g: Game, videos: Boolean, again: Boolean): Boolean {
        val art = again || !BoxArt.have(c, g.system, g.path)
        val film = videos && (again || GameVideos.file(c, g.system, g.path) == null)
        if (!art && !film) return true
        val jeu = find(c, g)
        var any = false
        if (art) {
            // (As small as the app keeps it. What the site doesn't have, the libretro collection may.)
            val bytes = jeu?.let { media(it, g, "box-2D") }?.let { download("$it&maxwidth=800&maxheight=800&outputformat=jpg") ?: download(it) }
            // (Into the other app's media folder when one was picked, unless it has one already: then into this app's own.)
            val shared = bytes != null && MediaFolder.add(c, g.system, g.path, MediaFolder.COVERS, bytes)
            if (shared) { SoundtrackArt.forget(); BoxArt.version.value++ }
            val ok = shared || (bytes != null && BoxArt.put(c, g.system, g.path, bytes)) || (BoxArt.on(c) && runCatching { BoxArt.fromCollection(c, g) }.getOrDefault(false))
            BoxArt.nothing(c, g.system, g.path).let { if (ok) it.delete() else { it.parentFile?.mkdirs(); it.writeText(""); it.setLastModified(System.currentTimeMillis()) } }
            any = ok
        }
        if (film) {
            val bytes = jeu?.let { media(it, g, "video-normalized", "video") }?.let(::download)
            if (bytes != null) {
                if (!MediaFolder.add(c, g.system, g.path, MediaFolder.VIDEOS, bytes)) {
                    if (!HomeFiles.ready(c)) throw Problem(tr("The Retro Tracks folder isn't there right now"), stop = true)
                    SafeWrite.write(HomeFiles.place(c, GameVideos.to(c, g.system, g.path))) { it.write(bytes) }
                }
                any = true
            }
            GameVideos.none(c, g.system, g.path).let { if (bytes != null) it.delete() else { it.parentFile?.mkdirs(); it.writeText(""); it.setLastModified(System.currentTimeMillis()) } }
        }
        return any
    }
}
