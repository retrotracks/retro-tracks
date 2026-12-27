package app.retrotracks

import android.content.Context
import android.net.ConnectivityManager
import android.net.NetworkCapabilities
import kotlinx.coroutines.flow.MutableStateFlow
import java.io.ByteArrayOutputStream
import java.net.HttpURLConnection
import java.net.URL
import java.util.UUID
import java.util.zip.GZIPOutputStream

/**
 * "Share my scans": what this phone found out about games the music database did not know goes to the makers of the
 * database, so that the next one knows them. Off until it is turned on.
 *
 * What is sent: a game's print and serial number, where its music lies and the list of its songs as the game names them;
 * songs moved between music and sounds; song names typed here. A number made up when it is turned on tells apart who
 * sent what, so that finds count that several phones made. No file names (but a release's own, "Title (USA)"), no
 * folders, no play counts, playlists or favourites, nothing about the phone or its owner.
 */
object SoundShare {
    /** Where it goes (a Cloudflare Worker that puts parcels away until they are fetched). */
    private const val DROP = "https://retro-tracks-share.retrotracks.workers.dev/share"
    private const val GAMES = 150          // in one parcel
    private const val MOST = 120_000       // bytes of one parcel, packed (the drop-off has 10 ms to put one away)
    private const val BIG = 350_000        // but one game alone may be as large as this

    fun address(c: Context) = Soundtracks.prefs(c).getString("share_address", null) ?: DROP
    fun on(c: Context) = Soundtracks.prefs(c).getBoolean("share", false)
    fun set(c: Context, on: Boolean) {
        Soundtracks.prefs(c).edit().putBoolean("share", on).putBoolean("share_asked", true).apply { if (on && Soundtracks.prefs(c).getString("share_id", null) == null) putString("share_id", UUID.randomUUID().toString().replace("-", "")) }.apply()
        if (on) soon(c)
    }

    /** Goes up when something was sent. */
    val sent = MutableStateFlow(0)
    @Volatile private var busy = false

    /** Sends what is new, on a thread of its own, when that was asked for and there is a network that costs nothing. */
    fun soon(context: Context) {
        val app = context.applicationContext
        if (!on(app) || address(app).isEmpty() || busy || Soundtracks.running || !free(app)) return
        busy = true
        kotlin.concurrent.thread(name = "share", isDaemon = true) {
            try {
                // (A few parcels at a time: the rest goes the next time.)
                for (n in 0 until 20) if (!on(app) || Soundtracks.running || !parcel(app)) break
            } catch (e: Exception) { android.util.Log.w("SoundShare", "not sent: $e") } finally { busy = false }
        }
    }

    private fun free(c: Context): Boolean {
        val m = c.getSystemService(ConnectivityManager::class.java) ?: return false
        val n = m.getNetworkCapabilities(m.activeNetwork ?: return false) ?: return false
        return n.hasCapability(NetworkCapabilities.NET_CAPABILITY_VALIDATED) && n.hasCapability(NetworkCapabilities.NET_CAPABILITY_NOT_METERED)
    }

    private val release = Regex("""^[^()]+( \([^()]{2,40}\))+$""")
    private fun clean(s: String, most: Int) = s.map { if (it.isISOControl()) ' ' else it }.joinToString("").trim().take(most)

    /** A name that can be a song's: no address, no code, not a whole letter. */
    fun fits(name: String): Boolean = name.length in 2..80 && name.none { it.isISOControl() || it in "<>{}[]\\|`$^~=;@" } && !Regex("""(?i)https?:|www\.|://""").containsMatchIn(name) && name.any { it.isLetterOrDigit() }

    /**
     * The words of a parcel, a line each: "RTS1", who, app, database; for each game "G", its print, console, what the reader
     * could do, 1 with music or 2 without, the seconds it took, whether the list is whole; "L" and its line of the
     * database; "T" and a song's line for each; "M" and a moved song's; "N": print, seconds, title, the name typed.
     */
    fun words(who: String, version: String, base: Int, games: List<SoundTracker.New>, marks: List<SongMark>): String = buildString {
        append("RTS1\t").append(who).append('\t').append(clean(version, 30)).append('\t').append(base).append('\n')
        for (g in games) {
            // (Written down before there was a tracker: its list says less of each song than the reader did.)
            val whole = g.app.isNotEmpty()
            append("G\t${g.print}\t${g.system}\t${g.level}\t${g.state}\t${"%.0f".format(java.util.Locale.US, g.took)}\t${if (whole) 1 else 0}\n")
            if (g.line.isNotEmpty()) {
                val v = g.line.split('\t').toMutableList()
                while (v.size < 16) v.add("")
                // What the user calls the game stays here: only a release's own name goes along.
                if (!release.matches(v[14])) v[14] = ""
                v[3] = v[14].substringBefore(" (")
                append("L\t").append(v.take(16).joinToString("\t")).append('\n')
            }
            for (l in g.lines) if (l.none { it != '\t' && it.isISOControl() }) append("T\t").append(l).append('\n')
        }
        for (m in marks) {
            if (m.kind != null) append("M\t${m.key}\t${when (m.kind) { MUSIC -> "m"; JINGLE -> "j"; else -> "s" }}\t${"%.1f".format(java.util.Locale.US, m.seconds)}\t${clean(m.title, 300)}\t${clean(m.file, 300)}\t${m.sub}\n")
            if (m.name != null && fits(m.name)) append("N\t${m.key}\t${"%.1f".format(java.util.Locale.US, m.seconds)}\t${clean(m.title, 300)}\t${clean(m.name, 80)}\n")
        }
    }

    /** One parcel; false when there is nothing (more) to send. */
    private fun parcel(app: Context): Boolean {
        val p = Soundtracks.prefs(app)
        val who = p.getString("share_id", null) ?: return false
        var games = SoundTracker.unshared(app, GAMES)
        val marks = SoundTracker.unsharedMarks(app, 500)
        if (games.isEmpty() && marks.isEmpty()) return false
        // (Found by an app that had no tracker yet: the line lies with the finds.)
        if (games.any { it.state == 1 && it.line.isEmpty() }) SoundFinds.lines(app).let { l -> games = games.map { g -> if (g.state == 1 && g.line.isEmpty()) g.copy(line = l[g.print].orEmpty()) else g } }
        // (Still none: its songs' names say nothing without the places they lie in. It goes along once it has been scanned again.)
        games.filter { it.state == 1 && it.line.isEmpty() }.takeIf { it.isNotEmpty() }?.let { lost ->
            SoundTracker.shared(app, lost, emptyList()); games = games - lost.toSet()
            if (games.isEmpty() && marks.isEmpty()) return true
        }
        val version = NewVersions.installed(app).second; val base = SoundBase.info(app).version
        var body: ByteArray
        while (true) {
            body = ByteArrayOutputStream().also { out -> GZIPOutputStream(out).use { it.write(words(who, version, base, games, marks).toByteArray()) } }.toByteArray()
            if (body.size <= MOST || games.size <= 1) break
            games = games.take(games.size / 2)
        }
        if (body.size > BIG) { SoundTracker.shared(app, games, emptyList()); return true }  // (one game with more songs than fit)
        val c = URL(address(app)).openConnection() as HttpURLConnection
        try {
            c.requestMethod = "POST"; c.doOutput = true; c.connectTimeout = 15_000; c.readTimeout = 30_000
            c.setRequestProperty("Content-Type", "application/gzip"); c.setRequestProperty("User-Agent", "Retro Tracks")
            c.setFixedLengthStreamingMode(body.size)
            c.outputStream.use { it.write(body) }
            if (c.responseCode != 204) throw java.io.IOException("HTTP ${c.responseCode}")
        } finally { c.disconnect() }
        SoundTracker.shared(app, games, marks)
        p.edit().putInt("shared_games", p.getInt("shared_games", 0) + games.size).apply()
        sent.value++
        return true
    }
}
