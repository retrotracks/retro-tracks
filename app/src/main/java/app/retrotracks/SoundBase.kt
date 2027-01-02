package app.retrotracks

import android.content.Context
import app.retrotracks.music.FoundTrack
import app.retrotracks.music.MusicNative
import kotlinx.coroutines.flow.MutableStateFlow
import java.io.File

/** The music database in use: the one the app was built with, or a newer one that was fetched since (see [NewVersions]). */
object SoundBase {
    /** [version]: its day and a figure, 202612261 is the first of 26 December 2026. [ways]: what a database may ask of this app's reader. */
    class Info(val version: Int, val games: Int, val music: Int, val songs: Int, val names: Int, val ways: Int)

    private fun file(context: Context) = File(context.filesDir, "music-database.bin")
    @Volatile private var info: Info? = null

    /** What is in it. The first call looks whether a newer one was fetched. */
    fun info(context: Context): Info = info ?: synchronized(this) {
        info ?: run {
            val f = file(context)
            // (An app built with a newer one than that needs it no more.)
            if (f.isFile && !runCatching { MusicNative.useDatabase(f.path) }.getOrDefault(false)) f.delete()
            read().also { info = it }
        }
    }

    private fun read(): Info = runCatching { MusicNative.databaseInfo() }.getOrNull()?.takeIf { it.size >= 6 }?.let { Info(it[0], it[1], it[2], it[3], it[4], it[5]) } ?: Info(0, 0, 0, 0, 0, 0)

    /** Takes the database that was fetched to [from]; false when it is none, not newer, or asks for a newer app. */
    @Synchronized fun take(context: Context, from: File): Boolean {
        info(context)
        val to = file(context)
        val next = File(to.path + ".new")
        from.copyTo(next, true)
        // (Read before it is put in the place of the one in use: a broken file is never kept.)
        if (!runCatching { MusicNative.useDatabase(next.path) }.getOrDefault(false)) { next.delete(); return false }
        if (!next.renameTo(to)) { to.delete(); next.renameTo(to) }
        info = read()
        return true
    }

    /** 202612262: "2026-12-26 (2)". */
    fun shown(version: Int): String {
        if (version < 100_000_000) return "–"
        val d = version / 10; val n = version % 10
        return "%04d-%02d-%02d".format(java.util.Locale.US, d / 10000, d / 100 % 100, d % 100) + if (n > 1) " ($n)" else ""
    }
}

/**
 * Which games here are worth another scan since the app or its database was updated: those whose song list in the database
 * is another one now, and after them those that gave little or nothing to a reader that knew less, or were locked and
 * their keys are here now. Song names, lengths and what is a jingle change without a scan.
 */
object SoundUpdates {
    /** How many there are; null until they were counted. */
    val due = MutableStateFlow<Int?>(null)
    @Volatile private var paths: Set<String> = emptySet()

    /** The games to scan again, of [games]. */
    fun of(games: List<Game>): List<Game> = games.filter { it.path in paths && !it.missing && it.system in Soundtracks.OWN }

    private fun mark(app: Context) = runCatching { app.packageManager.getPackageInfo(app.packageName, 0).lastUpdateTime }.getOrDefault(0L).toString() + "/" + SoundBase.info(app).version

    /** After an update of the app or the database: holds every game's songs against the database's (once). */
    @Synchronized fun check(context: Context) {
        val app = context.applicationContext
        val p = Soundtracks.prefs(app)
        val now = mark(app)
        if (p.getString("updates_checked", "") != now && !Soundtracks.running) {
            compare(app)
            runCatching { NewVersions.tidy(app) }
            p.edit().putString("updates_checked", now).apply()
        }
        count(app)
    }

    /** Counts them anew (after a scan). */
    @Synchronized fun count(context: Context) {
        val app = context.applicationContext
        val db = Soundtracks.db(app)
        val p = Soundtracks.prefs(app)
        val keys = p.getString("keys_at_look", null)
        val there = db.newer().toSet() + Soundtracks.little(app) + (if (keys != null && keys != Soundtracks.keySign(app)) db.locked() else emptyList())
        paths = there
        // (Only those that are in the library.)
        val games = runCatching { Library.get(app).db.everything() }.getOrDefault(emptyList())
        if (games.isNotEmpty()) due.value = of(games).size  // (else the library isn't read yet)
    }

    private fun compare(app: Context) {
        val began = android.os.SystemClock.elapsedRealtime()
        runCatching { SoundTracker.remember(app) }
        val db = Soundtracks.db(app)
        // (Playlists that were left behind with a song's old entry, by an app before this one.)
        val behind = db.behind()
        for (a in behind) runCatching { SoundTracker.give(app, a, db.printOf(a.id)) }.onFailure { android.util.Log.w("SoundUpdates", "${a.path}: its playlists: $it") }
        if (behind.isNotEmpty()) runCatching { SoundTracker.remember(app); Soundtracks.changed() }
        val newer = ArrayList<Long>(); val older = ArrayList<Long>(); var quiet = 0
        for (part in db.signed().chunked(500)) {
            // One "print:sign" a disc; of a game scanned before these were written down only the first disc is known.
            val had = part.associateWith { a -> a.signs.split(' ').filter { ':' in it }.map { it.substringBefore(':') to (it.substringAfter(':').toIntOrNull() ?: 0) }.ifEmpty { listOf(a.print to 0) } }
            val all = had.values.flatten().map { it.first }.distinct()
            val now = MusicNative.signs(all.toTypedArray()).let { s -> all.indices.associate { all[it] to s[it] } }
            for ((a, discs) in had) {
                if (discs.any { (now[it.first] ?: 0) == 0 } || discs.all { now[it.first] == it.second }) continue
                val was = db.asFound(a.id)
                val parts = was.map { it.part }.distinct()
                if (discs.size > 1 || parts.size > 1 || (parts.isNotEmpty() && parts[0].isNotEmpty())) { if (a.signs.isNotEmpty()) newer += a.id; continue }
                val songs = MusicNative.answer(a.print)?.mapNotNull { FoundTrack.of(it) }?.map { Soundtracks.songOf(app, a.id, "", it) } ?: continue
                val signs = "${a.print}:${now[a.print]}"
                if (songs.map { it.file to it.sub }.toSet() == was.map { it.file to it.sub }.toSet()) {
                    // The same songs: what is said of them may be put right at once.
                    fun said(s: Song) = listOf(s.file, s.sub, s.title, s.sect, s.kind, s.loops, "%.1f".format(s.seconds), "%.2f".format(s.gain))
                    if (a.state == 1 && songs.isNotEmpty() && songs.map(::said).toSet() != was.map(::said).toSet()) { db.found(a.id, db.stamp(a.path).orEmpty(), "", songs); quiet++ }
                    db.setSigns(a.id, signs)
                    older += a.id
                } else newer += a.id
            }
        }
        db.setNewer(newer, true)
        db.setNewer(older, false)
        if (quiet > 0) { SoundGroups.stale(app); Soundtracks.changed() }
        android.util.Log.i("SoundUpdates", "${newer.size} games have other songs in the database now, $quiet were put right, in ${android.os.SystemClock.elapsedRealtime() - began} ms")
    }
}
