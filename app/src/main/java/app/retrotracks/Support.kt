package app.retrotracks

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.provider.DocumentsContract
import androidx.core.content.FileProvider
import app.retrotracks.music.MusicNative
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

// Small things the rest leans on: texts, where files are kept, keys, and the log.

private val PLACE = Regex("""\{(\d)\}""")

/** Every text on the screen comes through here ({1}, {2}... are filled in), so the app can be translated one day. */
fun tr(text: String, vararg args: Any?): String =
    if (args.isEmpty()) text else PLACE.replace(text) { m -> args.getOrNull(m.groupValues[1].toInt() - 1)?.toString() ?: m.value }

fun trPlural(n: Number, one: String, other: String, vararg args: Any?): String = tr(if (n.toLong() == 1L) one else other, *args)

/** Where the app keeps what is the user's: the Soundtracks folder and the music kept without its games. */
class Prefs(context: Context) {
    val dataDir = DataFolder.get(context)

    companion object {
        /** A folder picked in Android's own picker, as a plain path; null when it is no folder of this device. */
        fun treeUriToPath(uri: Uri): String? {
            val id = runCatching { DocumentsContract.getTreeDocumentId(uri) }.getOrNull() ?: return null
            val volume = id.substringBefore(':')
            val rest = id.substringAfter(':', "")
            val base = when {
                volume.equals("primary", ignoreCase = true) -> Environment.getExternalStorageDirectory().path
                volume.equals("home", ignoreCase = true) -> Environment.getExternalStorageDirectory().path + "/Documents"
                else -> "/storage/$volume"
            }
            val path = if (rest.isEmpty()) base else "$base/$rest"
            return path.takeIf { File(it).isDirectory }
        }
    }
}

/**
 * Keys and system files some consoles' games need. The app comes with none: they are the user's own, imported on the
 * Keys page or put into "keys" in the app's folder under these names. The app never sends them anywhere.
 */
object Keys {
    fun dir(context: Context) = File(DataFolder.get(context), "keys")
    /** Where they were up to 0.7 ([HomeFiles] takes them from there). */
    fun before(context: Context) = File(context.filesDir, "keys")
    private fun file(context: Context, name: String) = File(dir(context), name).let { f -> if (f.isFile) f else File(before(context), name).takeIf { it.isFile } ?: f }
    /** prod.keys, for Nintendo Switch games. */
    fun switch(context: Context) = file(context, "prod.keys")
    /** disksys.rom, for Famicom Disk System games. */
    fun famicomDisk(context: Context) = file(context, "disksys.rom")
    /** colecovision.rom, for ColecoVision games. */
    fun coleco(context: Context) = file(context, "colecovision.rom")
    /** What the Commodore 64 has inside, for its games. */
    fun c64(context: Context, name: String) = file(context, name)
    /** 5200.rom, for Atari 5200 games. */
    fun atari5200(context: Context) = file(context, "5200.rom")
    /** ATARIXL.ROM and ATARIOSB.ROM, for the Atari 8-bit computers' games. */
    fun atariComputer(context: Context, name: String) = file(context, name)
    /** What the VIC-20 has inside, for its games. */
    fun vic20(context: Context, name: String) = file(context, name)
    /** tos.img, for Atari ST games. */
    fun atariSt(context: Context) = file(context, "tos.img")
    /** kick34005.A500 (Kickstart 1.3), for the Amiga games that have to be played. */
    fun amiga(context: Context) = file(context, "kick34005.A500")
    /** harmonix.keys, for Rock Band and other Harmonix games. */
    fun harmonix(context: Context) = file(context, "harmonix.keys")
    /** Any file holding the Wii's common key (the reader looks for it by its checksum). */
    fun wii(context: Context) = file(context, "wii.bin")

    private val DOLPHINS = listOf("org.dolphinemu.dolphinemu", "org.dolphinemu.dolphinemu.debug")
    /** Dolphin is installed on this device: a Wii emulator brings the Wii's common key with it. */
    fun hasDolphin(context: Context) = DOLPHINS.any { runCatching { context.packageManager.getApplicationInfo(it, 0) }.isSuccess }

    /** Makes the Wii's common key known to the reader: from the user's own file, else from the Dolphin installed here. */
    fun loadWii(context: Context): Boolean {
        wii(context).takeIf { it.isFile }?.let { if (MusicNative.wiiKeyFrom(it.path)) return true }
        for (name in DOLPHINS) {
            val app = runCatching { context.packageManager.getApplicationInfo(name, 0) }.getOrNull() ?: continue
            val file = File(app.nativeLibraryDir, LIBRARY)
            if (file.canRead() && MusicNative.wiiKeyFrom(file.path)) return true
            // Not unpacked by Android: it is read out of the app's own package.
            val copy = File(context.cacheDir, "dolphin-library.tmp")
            for (apk in listOf(app.sourceDir) + app.splitSourceDirs.orEmpty()) runCatching {
                java.util.zip.ZipFile(apk).use { zip ->
                    val e = Build.SUPPORTED_ABIS.firstNotNullOfOrNull { zip.getEntry("lib/$it/$LIBRARY") } ?: return@use
                    zip.getInputStream(e).use { from -> copy.outputStream().use { from.copyTo(it) } }
                    if (MusicNative.wiiKeyFrom(copy.path)) { copy.delete(); return true }
                }
            }
            copy.delete()
        }
        return false
    }
    private const val LIBRARY = "libmain.so"

    /** Takes the file at [from] in as [to]; false when it is too big to be a key file or [good] says no. */
    fun take(context: Context, from: Uri, to: File, most: Int = 4 shl 20, good: (ByteArray) -> Boolean): Boolean = runCatching {
        val bytes = context.contentResolver.openInputStream(from)?.use { it.readNBytesUpTo(most + 1) } ?: return false
        if (bytes.isEmpty() || bytes.size > most || !good(bytes)) return false
        if (to.isFile) SongFiles.aside(to)  // (put there a moment ago)
        to.writeBytesSafe(bytes)
        true
    }.getOrDefault(false)

    private fun java.io.InputStream.readNBytesUpTo(most: Int): ByteArray {
        val out = java.io.ByteArrayOutputStream()
        val block = ByteArray(1 shl 16)
        while (out.size() < most) { val n = read(block, 0, minOf(block.size, most - out.size())); if (n < 0) break; out.write(block, 0, n) }
        return out.toByteArray()
    }
}

object JobKinds {
    const val SOUNDTRACKS = "soundtracks"
    const val SONGFILES = "songfiles"
}

/**
 * The log: what the long jobs (scanning, exporting, keeping) did with each game or song, for finding out what went wrong
 * (Settings → Share the log). It holds file names, and nothing is ever sent by itself. Half-written files are noted here
 * too, so the ones a crash left behind are deleted at the next start.
 */
object Jobs {
    private const val MOST = 3L shl 20
    private val time = SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US)
    private val writer = java.util.concurrent.Executors.newSingleThreadExecutor { r -> Thread(r, "log").apply { isDaemon = true } }
    @Volatile private var app: Context? = null
    private val temps = LinkedHashSet<String>()

    /** (In a folder of its own: only that folder can be handed to another app.) */
    fun file(context: Context) = File(context.filesDir, "log/log.txt").also { it.parentFile?.mkdirs() }

    fun note(context: Context, line: String) {
        val c = context.applicationContext
        app = c
        val at = Date()
        android.util.Log.i("RetroTracks", line)
        writer.execute {
            runCatching {
                val f = file(c)
                if (f.length() > MOST) { val keep = f.readLines().takeLast(12_000); f.writeText(keep.joinToString("\n", postfix = "\n")) }
                f.appendText(time.format(at) + "  " + line + "\n")
            }
        }
    }

    class Handle internal constructor(private val context: Context, private val title: String, private val names: Map<String, String>) {
        private val began = System.currentTimeMillis()
        private val since = HashMap<String, Long>()
        private var bad = 0
        fun start(key: String) { since[key] = System.currentTimeMillis() }
        private fun took(key: String) = since[key]?.let { " (%.1f s)".format(Locale.US, (System.currentTimeMillis() - it) / 1000.0) }.orEmpty()
        fun done(key: String, note: String? = null) = note(context, "  ${names[key] ?: key}: ${note ?: "done"}${took(key)}")
        fun failed(key: String, why: String?) { bad++; note(context, "  ${names[key] ?: key}: FAILED ${why.orEmpty()}${took(key)}") }
        fun end(stopped: Boolean) = note(context, "$title: ${if (stopped) "stopped" else "finished"} after ${(System.currentTimeMillis() - began) / 1000} s${if (bad > 0) ", $bad failed" else ""}")
    }

    @Suppress("UNUSED_PARAMETER")
    fun begin(context: Context, kind: String, title: String, params: JSONObject, items: List<Pair<String, String>>): Handle {
        note(context, "$title: ${items.size}")
        return Handle(context.applicationContext, title, items.toMap())
    }

    // ---- half-written files ------------------------------------------------------------------------------------------

    private fun tempsFile(c: Context) = File(c.filesDir, "half-written.json")
    private fun saveTemps() { app?.let { c -> runCatching { tempsFile(c).writeText(JSONArray(temps.toList()).toString()) } } }
    fun temp(f: File) = synchronized(temps) { temps += f.path; saveTemps() }
    fun tempDone(f: File) = synchronized(temps) { temps -= f.path; saveTemps() }

    /** At the start of the app: what the last run left half written goes, and the log says what runs here. */
    fun begin(context: Context) {
        app = context.applicationContext
        runCatching { File(context.filesDir, "log.txt").takeIf { it.isFile }?.renameTo(file(context)) }
        runCatching {
            val f = tempsFile(context)
            if (f.isFile) { val a = JSONArray(f.readText()); for (i in 0 until a.length()) File(a.getString(i)).takeIf { it.isFile }?.delete(); f.delete() }
        }
        note(context, "Retro Tracks ${BuildConfig.VERSION_NAME} on Android ${Build.VERSION.RELEASE} (${Build.MANUFACTURER} ${Build.MODEL}, ${Build.SUPPORTED_ABIS.firstOrNull()})")
    }

    /** Crashes are written to the log before the app goes. */
    fun watchCrashes(context: Context) {
        val before = Thread.getDefaultUncaughtExceptionHandler()
        val c = context.applicationContext
        Thread.setDefaultUncaughtExceptionHandler { t, e ->
            runCatching { file(c).appendText(time.format(Date()) + "  CRASH on ${t.name}: ${android.util.Log.getStackTraceString(e)}\n") }
            before?.uncaughtException(t, e)
        }
    }
}

/** Hands [f] to another app (the log, music finds). */
object GameMedia {
    fun uri(context: Context, f: File): Uri = FileProvider.getUriForFile(context, context.packageName + ".files", f)
}

fun shareText(context: Context, f: File) {
    val send = Intent(Intent.ACTION_SEND).setType("text/plain").putExtra(Intent.EXTRA_STREAM, GameMedia.uri(context, f)).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
    context.startActivity(Intent.createChooser(send, f.name).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
}
