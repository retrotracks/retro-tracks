package app.retrotracks

import android.content.Context
import android.content.Intent
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.security.MessageDigest

/**
 * New versions of the app and of its music database (Settings → Check for updates). Asked for when that page is opened, and
 * when the app is (a switch in the settings, user 31 Dec); nothing is said of this phone. Each file has to have the checksum the list gives; the app is installed by Android itself,
 * which takes only one signed by the same hand.
 */
object NewVersions {
    /** Where the list of the newest versions lies; empty: this app has none, and its database comes with the app. */
    private const val LIST = "https://github.com/retrotracks/retro-tracks/releases/latest/download/updates.json"
    fun address(c: Context) = Soundtracks.prefs(c).getString("updates_address", null) ?: LIST

    class Part(val version: Int, val name: String, val url: String, val size: Long, val sum: String, val ways: Int, val counts: List<Int>, val news: List<Pair<String, List<String>>>)
    class Found(val app: Part?, val base: Part?)
    /** What is being fetched: "app" or "base", and how far it is. */
    class Work(val what: String, val part: Float)
    val work = MutableStateFlow<Work?>(null)

    fun installed(c: Context): Pair<Int, String> = runCatching { c.packageManager.getPackageInfo(c.packageName, 0) }.getOrNull().let { (it?.longVersionCode?.toInt() ?: 0) to it?.versionName.orEmpty() }

    private fun open(url: String): HttpURLConnection {
        val c = URL(url).openConnection() as HttpURLConnection
        c.connectTimeout = 15_000; c.readTimeout = 30_000
        c.setRequestProperty("User-Agent", "Retro Tracks")
        if (c.responseCode != 200) { c.disconnect(); throw java.io.IOException("HTTP ${c.responseCode}") }
        return c
    }

    private fun part(o: JSONObject?, list: String): Part? {
        if (o == null) return null
        // (A file's address may be given from the list's own.)
        val url = URL(URL(list), o.getString("url"))
        if (url.protocol != URL(list).protocol) return null
        val news = o.optJSONArray("news") ?: JSONArray()
        return Part(o.getInt("version"), o.optString("name"), url.toString(), o.optLong("size"), o.getString("sha256").lowercase(), o.optInt("ways"),
            listOf("music", "songs", "names").map { o.optInt(it) },
            (0 until minOf(news.length(), 30)).mapNotNull { news.optJSONObject(it) }.map { n ->
                n.optString("name").take(40) to (n.optJSONArray("lines") ?: JSONArray()).let { l -> (0 until minOf(l.length(), 12)).map { l.optString(it).take(120) } } })
    }

    /** Whether the app looks for a new version when it is opened. */
    fun asks(c: Context) = Soundtracks.prefs(c).getBoolean("updates_ask", true)
    fun setAsks(c: Context, on: Boolean) { Soundtracks.prefs(c).edit().putBoolean("updates_ask", on).apply(); if (!on) offer.value = null }
    /** What is new and was not skipped, to be asked about ([UpdateOffer]). */
    val offer = MutableStateFlow<Found?>(null)
    private var lookedAt = 0L

    /** At the app's start, and when it comes back after half a day. Not for the main thread. */
    fun lookAtStart(c: Context) {
        val t = android.os.SystemClock.elapsedRealtime()
        if (!asks(c) || address(c).isEmpty() || work.value != null || lookedAt != 0L && t - lookedAt < 12 * 3600_000L) return
        val found = runCatching { look(c) }.onFailure { android.util.Log.i("Updates", "at the start: $it") }.getOrNull() ?: return
        lookedAt = t
        val p = Soundtracks.prefs(c)
        val app = found.app?.takeIf { it.version > installed(c).first && it.version > p.getInt("skip_app", 0) }
        val here = SoundBase.info(c)
        // (A database for a reader that knows more comes with the app: not asked about by itself.)
        val base = found.base?.takeIf { it.version > here.version && it.version > p.getInt("skip_base", 0) && (it.ways <= here.ways || app != null) }
        if (app != null || base != null) offer.value = Found(app, base)
    }

    /** Not asked about these again; the next version is a new question. */
    fun skip(c: Context, f: Found) {
        Soundtracks.prefs(c).edit().apply { f.app?.let { putInt("skip_app", it.version) }; f.base?.let { putInt("skip_base", it.version) } }.apply()
        offer.value = null
    }

    /** The app file of an update, once that version (or a newer one) runs. */
    fun tidy(context: Context) {
        val f = File(context.cacheDir, "update/update.apk")
        if (f.exists() && work.value == null && (context.packageManager.getPackageArchiveInfo(f.path, 0)?.let { @Suppress("DEPRECATION") it.versionCode } ?: 0) <= installed(context).first) f.delete()
    }

    /** Asks for the newest versions. */
    fun look(context: Context): Found {
        val list = address(context)
        val text = open(list).let { c -> try { c.inputStream.use { it.readNBytes(400_000) }.toString(Charsets.UTF_8) } finally { c.disconnect() } }
        val o = JSONObject(text)
        return Found(runCatching { part(o.optJSONObject("app"), list) }.getOrNull(), runCatching { part(o.optJSONObject("database"), list) }.getOrNull())
    }

    private fun sum(f: File): String {
        val sum = MessageDigest.getInstance("SHA-256")
        f.inputStream().use { from -> val b = ByteArray(1 shl 16); while (true) { val n = from.read(b); if (n < 0) break; sum.update(b, 0, n) } }
        return sum.digest().joinToString("") { "%02x".format(it) }
    }

    private fun fetch(p: Part, what: String, to: File) {
        to.parentFile?.mkdirs()
        val c = open(p.url)
        try {
            val sum = MessageDigest.getInstance("SHA-256")
            var got = 0L
            c.inputStream.use { from -> to.outputStream().use { out ->
                val b = ByteArray(1 shl 16)
                while (true) {
                    val n = from.read(b); if (n < 0) break
                    out.write(b, 0, n); sum.update(b, 0, n); got += n
                    if (got > maxOf(p.size, 1L)) throw java.io.IOException("larger than it should be")
                    work.value = Work(what, got.toFloat() / p.size.coerceAtLeast(1))
                }
            } }
            if (got != p.size || sum.digest().joinToString("") { "%02x".format(it) } != p.sum) throw java.io.IOException("it is not whole")
        } catch (e: Exception) { to.delete(); throw e } finally { c.disconnect() }
    }

    /** Fetches and does it, on a thread of its own: the page may be left meanwhile. [done] hears what to say. */
    fun start(context: Context, p: Part, what: String, done: (String?) -> Unit) {
        val app = context.applicationContext
        if (work.value != null) return
        work.value = Work(what, 0f)
        kotlin.concurrent.thread(name = "update") {
            val said = runCatching {
                val f = File(File(app.cacheDir, "update"), if (what == "app") "update.apk" else "database.bin")
                // (An app that was fetched but not installed yet is there already.)
                if (f.length() != p.size || sum(f) != p.sum) { f.parentFile?.deleteRecursively(); fetch(p, what, f) }
                if (what == "app") {
                    app.startActivity(Intent(Intent.ACTION_VIEW).setDataAndType(GameMedia.uri(app, f), "application/vnd.android.package-archive")
                        .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK))
                    null
                } else {
                    if (!SoundBase.take(app, f)) throw java.io.IOException("the reader did not take it")
                    f.delete()
                    Soundtracks.learnNames(app)
                    Soundtracks.changed()
                    tr("Database updated")
                }
            }.getOrElse { android.util.Log.w("Updates", "$what: $it"); tr("The update could not be fetched. Try again later.") }
            work.value = null
            android.os.Handler(android.os.Looper.getMainLooper()).post { done(said) }
        }
    }
}

/** When the app opens and something newer is there: Update goes to its page, Skip never asks about this version again, Back asks next time. */
@Composable
fun UpdateOffer(shell: Shell) {
    val c = shell.activity
    LaunchedEffect(shell.resumeTick) { delay(1200); withContext(Dispatchers.IO) { runCatching { NewVersions.lookAtStart(c) } } }
    val f = NewVersions.offer.collectAsState().value ?: return
    if (shell.screen == Screen.SoundUpdates) { LaunchedEffect(f) { NewVersions.offer.value = null }; return }
    ConfirmDialog(tr("Update available"), listOfNotNull(f.app?.let { tr("Retro Tracks") + " " + it.name }, f.base?.let { tr("Music database") + " " + SoundBase.shown(it.version) }).joinToString("\n"),
        tr("Update"), tr("Skip"), onYes = { NewVersions.offer.value = null; shell.open(Screen.SoundUpdates) }, onNo = { NewVersions.skip(c, f) }, onAway = { NewVersions.offer.value = null }, yesFirst = true)
}

/** "Rescan Updated Games (12)": on the page of the scans and on that of the updates. */
@Composable
fun RescanUpdated(shell: Shell, started: () -> Unit = {}) {
    val c = shell.activity
    val due by SoundUpdates.due.collectAsState()
    val v by Soundtracks.version.collectAsState()
    val looking = Soundtracks.progress.collectAsState().value?.ended == false
    LaunchedEffect(v, looking) { if (!looking) withContext(Dispatchers.IO) { runCatching { SoundUpdates.check(c) } } }
    val n = due ?: 0
    Column(Modifier.fillMaxWidth().padding(vertical = 8.dp), horizontalAlignment = Alignment.CenterHorizontally) {
        Button({
            // Not tied to the page, which may be left a moment later.
            kotlin.concurrent.thread(name = "scan-start") {
                val games = SoundUpdates.of(shell.db.everything())
                if (games.isNotEmpty()) Soundtracks.lookThrough(c, games, again = true)
            }
            started()
        }, Modifier.fillMaxWidth().focusRing(RoundedCornerShape(24.dp)), enabled = n > 0 && !looking) { Text(tr("Rescan Updated Games") + " ($n)") }
        Text(if (due == null) tr("Counting…") else if (n > 0) tr("Games whose music changed since you scanned them") else tr("Your games are up to date"),
            Modifier.padding(top = 4.dp), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}

/** Settings → Check for updates: the app, its music database, the games to scan again, and what changed. */
@Composable
fun SoundUpdatesScreen(shell: Shell) {
    val c = LocalContext.current
    val address = remember { NewVersions.address(c) }
    val mine = remember { NewVersions.installed(c) }
    val v by Soundtracks.version.collectAsState()
    val work by NewVersions.work.collectAsState()
    val base by produceState<SoundBase.Info?>(null, v, work == null) { value = withContext(Dispatchers.IO) { SoundBase.info(c) } }
    var found by remember { mutableStateOf<NewVersions.Found?>(null) }
    var failed by remember { mutableStateOf(false) }
    var round by remember { mutableStateOf(0) }
    LaunchedEffect(round) {
        if (address.isEmpty()) return@LaunchedEffect
        failed = false; found = null
        withContext(Dispatchers.IO) { runCatching { NewVersions.look(c) } }.onSuccess { found = it }.onFailure { android.util.Log.w("Updates", "$it"); failed = true }
    }
    var open by remember { mutableStateOf(false) }
    val app = found?.app?.takeIf { it.version > mine.first }
    val data = found?.base?.takeIf { it.version > (base?.version ?: Int.MAX_VALUE) }
    // A database made for a reader that knows more waits for the app.
    val able = data != null && data.ways <= (base?.ways ?: 0)
    fun said(s: String?) { if (s != null) toast(c, s) }

    Column(Modifier.fillMaxSize()) {
        TopBar(tr("Check for updates"), shell::back)
        SoundtrackJobs()
        WrapColumn(contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp)) {
            item(key = "state") {
                SettingRow(when {
                    address.isEmpty() -> tr("Updates come with the app")
                    failed -> tr("No answer")
                    found == null -> tr("Checking…")
                    app != null || data != null -> tr("Updates available")
                    else -> tr("Everything is up to date")
                }, if (address.isEmpty()) tr("There is no update page yet") else tr("Tap to check again")) { if (address.isNotEmpty() && work == null) round++ }
            }
            item(key = "app") {
                UpdatePart(tr("Retro Tracks"), mine.second, app?.let { tr("Update App to {1}", it.name) }, app?.size ?: 0, work?.takeIf { it.what == "app" }?.part, work == null) {
                    app?.let { NewVersions.start(c, it, "app", ::said) } }
            }
            item(key = "base") {
                UpdatePart(tr("Music database"), base?.let { SoundBase.shown(it.version) } ?: "…", data?.let { tr("Update Database to {1}", SoundBase.shown(it.version)) }, data?.size ?: 0,
                    work?.takeIf { it.what == "base" }?.part, work == null && able, tr("Update the app first").takeIf { data != null && !able }) {
                    data?.let { NewVersions.start(c, it, "base", ::said) } }
            }
            item(key = "rescan") { RescanUpdated(shell) }
            item(key = "news") {
                SettingRow(tr("What changed"), base?.let { tr("{1} games  ·  {2} songs  ·  {3} track names", figure(it.music), figure(it.songs), figure(it.names)) }, value = if (open) tr("Close") else tr("Show")) { open = !open }
            }
            if (open) item(key = "changes") {
                Column(Modifier.fillMaxWidth().padding(horizontal = 10.dp, vertical = 4.dp)) {
                    val b = base
                    if (data != null && b != null) {
                        Text(tr("Music database") + " " + SoundBase.shown(data.version), style = MaterialTheme.typography.titleSmall)
                        val more = listOf(b.music, b.songs, b.names).zip(data.counts).map { (a, z) -> z - a }
                        listOfNotNull(trPlural(more[0], "{1} game added", "{1} games added", figure(more[0])).takeIf { more[0] > 0 },
                            trPlural(more[1], "{1} song added", "{1} songs added", figure(more[1])).takeIf { more[1] > 0 },
                            trPlural(more[2], "{1} track name added", "{1} track names added", figure(more[2])).takeIf { more[2] > 0 })
                            .forEach { Text("•  $it", style = MaterialTheme.typography.bodyMedium) }
                        if (more.all { it <= 0 }) Text("•  " + tr("Corrections"), style = MaterialTheme.typography.bodyMedium)
                    }
                    // (The app's: of every version since this one, or the last one's when it is the newest.)
                    val news = found?.app?.let { a -> if (app != null) a.news.takeWhile { it.first != mine.second } else a.news.take(1) }.orEmpty()
                    for ((name, lines) in news) {
                        Text(tr("Retro Tracks") + " " + name, Modifier.padding(top = 8.dp), style = MaterialTheme.typography.titleSmall)
                        lines.forEach { Text("•  $it", style = MaterialTheme.typography.bodyMedium) }
                    }
                    if (data == null && news.isEmpty()) Text(tr("Nothing new"), style = MaterialTheme.typography.bodyMedium)
                }
            }
        }
    }
}

private fun figure(n: Int) = "%,d".format(n)

/** The app or the database: which one is here, and the button for the newer one. */
@Composable
private fun UpdatePart(name: String, here: String, button: String?, size: Long, part: Float?, able: Boolean, why: String? = null, run: () -> Unit) {
    Column(Modifier.fillMaxWidth().padding(vertical = 8.dp), horizontalAlignment = Alignment.CenterHorizontally) {
        if (button != null) Button(run, Modifier.fillMaxWidth().focusRing(RoundedCornerShape(24.dp)), enabled = able && part == null) { Text(button) }
        Text(listOfNotNull(name, tr("now {1}", here), why ?: if (button != null) bytesText(size) else null).joinToString("  ·  "), Modifier.padding(top = 4.dp),
            style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        if (part != null) LinearProgressIndicator({ part.coerceIn(0f, 1f) }, Modifier.fillMaxWidth().padding(top = 4.dp))
    }
}
