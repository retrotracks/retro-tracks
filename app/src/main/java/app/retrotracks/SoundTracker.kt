package app.retrotracks

import android.content.ContentValues
import android.content.Context
import android.database.Cursor
import android.database.sqlite.SQLiteDatabase
import android.database.sqlite.SQLiteOpenHelper
import app.retrotracks.music.FoundTrack
import app.retrotracks.music.MusicNative
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledFuture
import java.util.concurrent.TimeUnit
import java.util.zip.DeflaterOutputStream
import java.util.zip.InflaterInputStream

/**
 * What was done on this phone, in a small database of its own beside the soundtracks (tracker.db): each game that was
 * scanned, when, by which version, whether the music database knew it and what came of it, with the finished song list of
 * those it did not know; own song names, favourites, playlists, hidden and moved songs, how often each was played.
 *
 * A game is known by its contents (its print), not by its place. So nothing of this is lost when the app or the music
 * database is updated, a game is taken away and comes back, is renamed, or the app is installed anew: a copy lies in the
 * app's own folder in the phone's storage.
 */
class TrackerDb(context: Context) : SQLiteOpenHelper(context.applicationContext, SoundTracker.FILE, null, 1) {
    // (One plain file, so that it can be copied.)
    init { setWriteAheadLoggingEnabled(false) }

    override fun onCreate(db: SQLiteDatabase) {
        // level: what the reader could do then. known: 3 the database had its songs, 2 where they lie, 1 another release of
        // the game, 0 nothing. origin: 0 in the database with music, 1 in it without, 2 not in it. lines: the finished song
        // list, line: where the songs lie, both only of games the database has no list of.
        db.execSQL("""CREATE TABLE games(print TEXT PRIMARY KEY, system TEXT NOT NULL, title TEXT NOT NULL, file TEXT NOT NULL, size INTEGER NOT NULL, date INTEGER NOT NULL,
            first INTEGER NOT NULL, last INTEGER NOT NULL, app TEXT NOT NULL, base INTEGER NOT NULL, level TEXT NOT NULL, known INTEGER NOT NULL, origin INTEGER NOT NULL,
            state INTEGER NOT NULL, why TEXT NOT NULL DEFAULT '', music INTEGER NOT NULL, jingles INTEGER NOT NULL, sounds INTEGER NOT NULL, before INTEGER NOT NULL DEFAULT -1,
            took REAL NOT NULL DEFAULT 0, lines BLOB, line TEXT NOT NULL DEFAULT '', shared INTEGER NOT NULL DEFAULT 0)""")
        // A song by its game (key: the game's print, or "=console/file"), and by title and length should it lie elsewhere in the game one day.
        db.execSQL("""CREATE TABLE marks(key TEXT NOT NULL, part TEXT NOT NULL, file TEXT NOT NULL, sub INTEGER NOT NULL, cut_from REAL NOT NULL, cut_to REAL NOT NULL,
            title TEXT NOT NULL, seconds REAL NOT NULL, name TEXT, kind INTEGER, hidden INTEGER NOT NULL, fav INTEGER NOT NULL, plays INTEGER NOT NULL, played INTEGER NOT NULL,
            shared INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(key, part, file, sub, cut_from, cut_to)) WITHOUT ROWID""")
        db.execSQL("CREATE TABLE lists(name TEXT PRIMARY KEY, made INTEGER NOT NULL)")
        db.execSQL("""CREATE TABLE listed(key TEXT NOT NULL, part TEXT NOT NULL, file TEXT NOT NULL, sub INTEGER NOT NULL, cut_from REAL NOT NULL, cut_to REAL NOT NULL,
            list TEXT NOT NULL, place INTEGER NOT NULL, title TEXT NOT NULL, seconds REAL NOT NULL, PRIMARY KEY(key, part, file, sub, cut_from, cut_to, list)) WITHOUT ROWID""")
    }

    override fun onUpgrade(db: SQLiteDatabase, from: Int, to: Int) {}

    // (A copy from a newer app, taken in by an older one: what that added has a value of its own.)
    override fun onDowngrade(db: SQLiteDatabase, from: Int, to: Int) {}
}

/** A song that was marked: where it lies, and what was done with it. */
class SongMark(val key: String, val part: String, val file: String, val sub: Int, val from: Double, val to: Double, val title: String, val seconds: Double,
               val name: String?, val kind: Int?, val hidden: Boolean, val fav: Long, val plays: Int, val played: Long) {
    /** The song itself, whatever is said of it. */
    val place get() = "$key\t$part\t$file\t$sub\t$from\t$to"
}

/** A song's place in a playlist. */
class ListMark(val list: String, val at: Int, val song: SongMark)

object SoundTracker {
    const val FILE = "tracker.db"
    private const val TAG = "SoundTracker"

    @Volatile private var opened: TrackerDb? = null
    private var app: Context? = null
    private val hand = Executors.newSingleThreadScheduledExecutor { r -> Thread(r, "tracker").apply { isDaemon = true; priority = Thread.MIN_PRIORITY } }

    /** The copy anyone can see, and that stays when the app is taken off the phone. */
    fun copyFile(context: Context) = File(Prefs(context).dataDir, FILE)

    @Synchronized private fun db(context: Context): SQLiteDatabase {
        val app = context.applicationContext.also { app = it }
        val helper = opened ?: open(app).also { opened = it }
        return helper.writableDatabase
    }

    private fun open(app: Context): TrackerDb {
        val mine = app.getDatabasePath(FILE)
        val copy = copyFile(app)
        if (!mine.exists() && !waits(app) && runCatching { copy.isFile && copy.canRead() }.getOrDefault(false)) {
            mine.parentFile?.mkdirs()
            runCatching { copy.copyTo(mine, true) }.onFailure { mine.delete() }
            // (Only a whole tracker is taken: anything else is left where it is, and a new one begun.)
            val whole = runCatching {
                SQLiteDatabase.openDatabase(mine.path, null, SQLiteDatabase.OPEN_READWRITE) { }.use { db ->
                    db.rawQuery("PRAGMA quick_check(1)", null).use { it.moveToFirst() && it.getString(0) == "ok" } && plain(db)
                }
            }.getOrDefault(false)
            if (whole) prefs(app).edit().putBoolean("tracker_back", true).apply()
            else if (mine.exists()) { android.util.Log.w(TAG, "the copy is no tracker: a new one is begun"); SQLiteDatabase.deleteDatabase(mine) }
        }
        return TrackerDb(app)
    }

    /** It holds the four tables and nothing that would do something by itself. */
    private fun plain(db: SQLiteDatabase) = db.rawQuery("SELECT type, name FROM sqlite_master WHERE name NOT LIKE 'sqlite_%' AND name != 'android_metadata'", null)
        .use { c -> buildSet { while (c.moveToNext()) add(c.getString(0) + " " + c.getString(1)) } } == setOf("table games", "table marks", "table lists", "table listed")

    private fun prefs(c: Context) = Soundtracks.prefs(c)

    /** At the first start: where the copy lies is still to be chosen. Until then none is read or written. */
    private fun waits(c: Context) = prefs(c).getBoolean("tracker_waits", false)
    fun wait(context: Context, on: Boolean) {
        prefs(context).edit().apply { if (on) putBoolean("tracker_waits", true) else remove("tracker_waits") }.commit()
        if (!on) begin(context)
    }

    /**
     * The app's folder is another one from now on. What a copy lying there says is added to what is known here; that copy itself
     * stays, as "tracker.db.old", beside the new one. Not for the screen's thread.
     */
    fun moved(context: Context): Unit = synchronized(this) {
        prefs(context).edit().remove("tracker_joined").remove("tracker_back").putBoolean("tracker_new", true).commit()
        remember(context)
        copyFile(context).let { if (it.isFile) SongFiles.aside(it) }
        prefs(context).edit().putBoolean("tracker_new", true).commit()
        publish(context)
    }
    private fun version(c: Context) = runCatching { c.packageManager.getPackageInfo(c.packageName, 0).versionName }.getOrNull().orEmpty()

    // ---- games ----------------------------------------------------------------------------------------------------------

    /** What came of looking through one game (one disc of it). [lines]: its finished song list, when the database has none. */
    class Look(val print: String, val album: Soundtrack, val path: String, val known: Int, val origin: Int, val why: String, val tracks: List<FoundTrack>,
               val lines: List<String>?, val line: String, val seconds: Double, val level: String)

    private val waiting = LinkedHashMap<String, Look>()
    private var wrote = 0L

    fun looked(context: Context, l: Look) = synchronized(this) {
        if (l.print.length != 16) return@synchronized
        waiting[l.print] = l
        // (Thousands of games can go by in a minute: they are written down together.)
        if (android.os.SystemClock.elapsedRealtime() - wrote > 3000 || waiting.size > 400) flush(context)
    }

    /** Writes down what [looked] still holds. */
    fun flush(context: Context): Unit = synchronized(this) {
        if (waiting.isEmpty()) return@synchronized
        val db = db(context)
        val version = version(context); val base = SoundBase.info(context).version
        db.beginTransaction()
        try {
            for (l in waiting.values) {
                val f = File(l.path)
                val now = System.currentTimeMillis()
                val was = db.rawQuery("SELECT first, music, origin, state, shared FROM games WHERE print = ?", arrayOf(l.print)).use { if (it.moveToFirst()) listOf(it.getLong(0), it.getLong(1), it.getLong(2), it.getLong(3), it.getLong(4)) else null }
                val music = l.tracks.count { it.music && !it.jingle }
                val v = ContentValues().apply {
                    put("system", l.album.system); put("title", l.album.title); put("file", f.name); put("size", f.length()); put("date", f.lastModified())
                    put("last", now); put("app", version); put("base", base); put("level", l.level); put("known", l.known)
                    // (What the game was when it was first scanned here stays: that is what this phone found out.)
                    put("origin", if (was != null) minOf(was[2].toInt(), l.origin) else l.origin)
                    put("state", if (l.why.isNotEmpty()) 3 else if (l.tracks.isEmpty()) 2 else 1); put("why", l.why); put("took", l.seconds)
                }
                // A look that failed takes nothing away from what an earlier one found.
                val failed = l.why.isNotEmpty() && was != null && was[3] != 3L
                if (!failed) v.apply {
                    put("music", music); put("jingles", l.tracks.count { it.jingle }); put("sounds", l.tracks.count { !it.music }); if (was != null) put("before", was[1])
                    if (l.lines != null) put("lines", packed(l.lines)) else putNull("lines")
                    put("line", l.line)
                    if (was != null && was[4] != 0L && was[1] != music.toLong()) put("shared", 0)
                    if (was != null && l.line.isEmpty() && l.known < 3) v.remove("line")  // (known from the first time)
                } else for (k in listOf("state", "why")) v.remove(k)
                if (was == null) db.insertWithOnConflict("games", null, v.apply { put("print", l.print); put("first", now) }, SQLiteDatabase.CONFLICT_REPLACE)
                else db.update("games", v, "print = ?", arrayOf(l.print))
                if (l.why.isEmpty() && files(context).isNotEmpty()) fileKey(l.path).let { k -> if (files(context).remove(k) != null) db.delete("games", "print = ?", arrayOf(k)) }
            }
            db.setTransactionSuccessful()
        } finally { db.endTransaction() }
        waiting.clear()
        wrote = android.os.SystemClock.elapsedRealtime()
        prefs(context).edit().putBoolean("tracker_new", true).apply()
    }

    private fun packed(lines: List<String>): ByteArray = ByteArrayOutputStream().also { out -> DeflaterOutputStream(out).use { it.write(lines.joinToString("\n").toByteArray()) } }.toByteArray()
    private fun unpacked(b: ByteArray): List<String> = InflaterInputStream(ByteArrayInputStream(b)).use { it.readBytes().toString(Charsets.UTF_8) }.split('\n').filter { it.isNotEmpty() }

    /** What an earlier scan here says of a game: its song list (empty: it has no music), or [why] it could not be read. */
    class Before(val lines: List<String>, val why: String = "")

    /**
     * What an earlier scan here found in the game with this [print], or null when it has to be looked through: never scanned
     * here, or by a reader that knew less. A game that gave no music (it has none, took too long, could not be read) is
     * looked through again only by a newer app or with a newer database than the last time. [known]: what the database says of it now.
     */
    fun before(context: Context, print: String, known: Int, level: String): Before? = synchronized(this) {
        waiting[print]?.let { l -> return@synchronized if (l.level != level) null else if (l.why.isNotEmpty()) Before(emptyList(), l.why) else l.lines?.let { Before(it) } }
        runCatching {
            db(context).rawQuery("SELECT state, known, lines, app, base, why, music + jingles, system FROM games WHERE print = ? AND level = ?", arrayOf(print, level)).use { c ->
                if (!c.moveToFirst()) return@use null
                val lines = if (c.isNull(2)) null else unpacked(c.getBlob(2))
                if (c.getInt(0) == 1 && c.getInt(6) > 0) return@use lines?.let { Before(it) }
                if (known > c.getInt(1) || updated(context, c.getString(3), c.getInt(4)) || Soundtracks.keysNew(context, c.getString(7))) return@use null
                when (c.getInt(0)) { 3 -> Before(emptyList(), c.getString(5)); 2 -> Before(emptyList()); else -> lines?.let { Before(it) } }
            }
        }.getOrNull()
    }

    /** Is the app or its database newer than the ones a game was last scanned with? */
    private fun updated(context: Context, app: String, base: Int) = SoundBase.info(context).version > base || newer(version(context), app)

    /** Is version [a] newer than [b]? "0.10" is newer than "0.9", "0.7" than "0.7-preview2", and any than none at all. */
    internal fun newer(a: String, b: String): Boolean {
        fun numbers(t: String) = Regex("\\d+").findAll(t).map { it.value.toLongOrNull() ?: 0L }.toList()
        fun compare(x: List<Long>, y: List<Long>): Int {
            for (i in 0 until maxOf(x.size, y.size)) (x.getOrNull(i) ?: 0L).compareTo(y.getOrNull(i) ?: 0L).let { if (it != 0) return it }
            return 0
        }
        if (a.isEmpty() || b.isEmpty()) return a.isNotEmpty()
        compare(numbers(a.substringBefore('-')), numbers(b.substringBefore('-'))).let { if (it != 0) return it > 0 }
        val x = a.substringAfter('-', ""); val y = b.substringAfter('-', "")
        return if (x.isEmpty() || y.isEmpty()) x.isEmpty() && y.isNotEmpty() else compare(numbers(x), numbers(y)) > 0
    }

    // Files that failed before their game could be told by its contents (the app closed twice over them, or they never came
    // to an end while they were opened): known by name and size. In the table like the others, under a print no game can have.
    private fun fileKey(path: String): String = File(path).let { f ->
        "x" + java.security.MessageDigest.getInstance("SHA-1").digest("${f.name}|${f.length()}".toByteArray()).joinToString("") { "%02x".format(it) }.take(15)
    }
    private class Failed(val why: String, val app: String, val base: Int, val level: String)
    private var failed: HashMap<String, Failed>? = null
    private fun files(context: Context): HashMap<String, Failed> = failed ?: HashMap<String, Failed>().also { m ->
        db(context).rawQuery("SELECT print, why, app, base, level FROM games WHERE print LIKE 'x%'", null).use { c ->
            while (c.moveToNext()) m[c.getString(0)] = Failed(c.getString(1), c.getString(2), c.getInt(3), c.getString(4))
        }
        failed = m
    }

    fun fileFailed(context: Context, album: Soundtrack, path: String, why: String, level: String): Unit = synchronized(this) {
        val f = File(path)
        if (!f.exists()) return@synchronized
        val key = fileKey(path); val now = System.currentTimeMillis()
        val new = Failed(why, version(context), SoundBase.info(context).version, level)
        val known = files(context)
        db(context).insertWithOnConflict("games", null, ContentValues().apply {
            put("print", key); put("system", album.system); put("title", album.title); put("file", f.name); put("size", f.length()); put("date", f.lastModified())
            put("first", now); put("last", now); put("app", new.app); put("base", new.base); put("level", level); put("known", 0); put("origin", 0)
            put("state", 3); put("why", why); put("music", 0); put("jingles", 0); put("sounds", 0)
        }, SQLiteDatabase.CONFLICT_REPLACE)
        known[key] = new
        prefs(context).edit().putBoolean("tracker_new", true).apply()
    }

    /** Why the file at [path] could not even be opened the last time; null: it is to be tried (again). */
    fun fileBefore(context: Context, path: String, level: String): String? = synchronized(this) {
        val known = runCatching { files(context) }.getOrNull()
        if (known.isNullOrEmpty()) null
        else known[fileKey(path)]?.takeIf { it.level == level && !updated(context, it.app, it.base) }?.why
    }

    /** What the page says of it: games scanned, those the database did not know, and of these the ones with music. */
    class Counts(val games: Int, val new: Int, val music: Int, val songs: Int, val waiting: Int)
    fun counts(context: Context): Counts = synchronized(this) {
        flush(context)
        val db = db(context)
        val here = Soundtracks.db(context).keys()
        val away = db.rawQuery("SELECT DISTINCT key FROM marks UNION SELECT DISTINCT key FROM listed", null).use { c -> var n = 0; while (c.moveToNext()) if (c.getString(0) !in here) n++; n }
        db.rawQuery("SELECT COUNT(*), SUM(origin > 0), SUM(origin > 0 AND music > 0), SUM(CASE WHEN origin > 0 THEN music ELSE 0 END) FROM games", null)
            .use { it.moveToFirst(); Counts(it.getInt(0), it.getInt(1), it.getInt(2), it.getInt(3), away) }
    }

    // ---- songs --------------------------------------------------------------------------------------------------------------

    /** Something was marked, played or put in a list: written down a little later, together with what follows. */
    fun soon(seconds: Long = 6) {
        val c = app ?: return
        if (waits(c)) return
        synchronized(soonLock) {
            next?.let { if (!it.isDone && it.getDelay(TimeUnit.SECONDS) <= seconds) return else it.cancel(false) }
            next = hand.schedule({ runCatching { remember(c); publish(c) }.onFailure { android.util.Log.w(TAG, "marks: $it") } }, seconds, TimeUnit.SECONDS)
        }
    }
    private val soonLock = Any()
    private var next: ScheduledFuture<*>? = null

    /** The app is in use: from now on what changes is written down, and a copy from before a new install is taken back. */
    fun begin(context: Context) { app = context.applicationContext; soon(20) }

    private fun Cursor.mark() = SongMark(getString(0), getString(1), getString(2), getInt(3), getDouble(4), getDouble(5), getString(6), getDouble(7),
        if (isNull(8)) null else getString(8), if (isNull(9)) null else getInt(9), getInt(10) == 1, getLong(11), getInt(12), getLong(13))
    private const val MARK = "key, part, file, sub, cut_from, cut_to, title, seconds, name, kind, hidden, fav, plays, played"

    /** Takes the marks and playlists as they are now. Those of songs that are not here at the moment stay as they were. */
    fun remember(context: Context): Unit = synchronized(this) {
        if (waits(context)) return@synchronized
        flush(context)
        join(context)
        fill(context)
        runCatching { inbox(context) }.onFailure { android.util.Log.w(TAG, "the playlist to listen to: $it") }
        val store = Soundtracks.db(context)
        val marks = store.marks()
        val lists = store.listMarks()
        val names = store.lists().associate { it.name to it.id }
        val db = db(context)
        val now = marks.associateBy { it.place }
        val inLists = lists.associateBy { it.list + "\n" + it.song.place }
        val had = db.rawQuery("SELECT $MARK FROM marks", null).use { c -> buildMap { while (c.moveToNext()) c.mark().let { put(it.place, it) } } }
        val hadLists = db.rawQuery("SELECT key, part, file, sub, cut_from, cut_to, title, seconds, list, place FROM listed", null).use { c ->
            buildMap { while (c.moveToNext()) ListMark(c.getString(8), c.getInt(9), SongMark(c.getString(0), c.getString(1), c.getString(2), c.getInt(3), c.getDouble(4), c.getDouble(5), c.getString(6), c.getDouble(7), null, null, false, 0, 0, 0)).let { put(it.list + "\n" + it.song.place, it) } }
        }
        fun same(a: SongMark, b: SongMark) = a.name == b.name && a.kind == b.kind && a.hidden == b.hidden && a.fav == b.fav && a.plays == b.plays && a.played == b.played && a.title == b.title
        val write = marks.filter { m -> had[m.place]?.let { same(it, m) } != true }
        val drop = had.values.filter { it.place !in now && store.here(it) }
        val writeLists = lists.filter { l -> hadLists[l.list + "\n" + l.song.place]?.at != l.at }
        val dropLists = hadLists.values.filter { l -> (l.list + "\n" + l.song.place) !in inLists && (l.list !in names || store.here(l.song)) }
        val hadNames = db.rawQuery("SELECT name FROM lists", null).use { c -> buildSet { while (c.moveToNext()) add(c.getString(0)) } }
        if (write.isEmpty() && drop.isEmpty() && writeLists.isEmpty() && dropLists.isEmpty() && hadNames == names.keys) return@synchronized
        db.beginTransaction()
        try {
            fun ContentValues.at(m: SongMark) = apply { put("key", m.key); put("part", m.part); put("file", m.file); put("sub", m.sub); put("cut_from", m.from); put("cut_to", m.to); put("title", m.title); put("seconds", m.seconds) }
            fun args(m: SongMark) = arrayOf(m.key, m.part, m.file, "${m.sub}", "${m.from}", "${m.to}")
            val where = "key = ? AND part = ? AND file = ? AND sub = ? AND cut_from = CAST(? AS REAL) AND cut_to = CAST(? AS REAL)"
            for (m in write) {
                val was = had[m.place]
                val v = ContentValues().at(m).apply { put("name", m.name); put("kind", m.kind); put("hidden", if (m.hidden) 1 else 0); put("fav", m.fav); put("plays", m.plays); put("played", m.played) }
                // (A name or a move that was shared and changed since is new again.)
                if (was != null) db.update("marks", v.apply { if (was.name != m.name || was.kind != m.kind) put("shared", 0) }, where, args(m))
                else db.insertWithOnConflict("marks", null, v, SQLiteDatabase.CONFLICT_REPLACE)
            }
            for (m in drop) db.delete("marks", where, args(m))
            for (l in writeLists) db.insertWithOnConflict("listed", null, ContentValues().at(l.song).apply { put("list", l.list); put("place", l.at) }, SQLiteDatabase.CONFLICT_REPLACE)
            for (l in dropLists) db.delete("listed", "$where AND list = ?", args(l.song) + l.list)
            for (n in hadNames - names.keys) db.delete("lists", "name = ?", arrayOf(n))
            for (n in names.keys - hadNames) db.insertWithOnConflict("lists", null, ContentValues().apply { put("name", n); put("made", System.currentTimeMillis()) }, SQLiteDatabase.CONFLICT_IGNORE)
            db.setTransactionSuccessful()
        } finally { db.endTransaction() }
        prefs(context).edit().putBoolean("tracker_new", true).apply()
    }

    /** A playlist was deleted. */
    fun deleted(context: Context, name: String): Unit = synchronized(this) {
        val db = db(context)
        db.delete("listed", "list = ?", arrayOf(name)); db.delete("lists", "name = ?", arrayOf(name))
    }

    /** A playlist has another name now: also for the songs in it that are not here at the moment. */
    fun renamed(context: Context, from: String, to: String): Unit = synchronized(this) {
        val db = db(context)
        db.execSQL("UPDATE OR REPLACE listed SET list = ? WHERE list = ?", arrayOf<Any>(to, from))
        db.execSQL("UPDATE OR REPLACE lists SET name = ? WHERE name = ?", arrayOf<Any>(to, from))
    }

    /**
     * The same file goes by another print now (a game known by its checksum since an update, whatever head its file has): what was
     * said of its songs goes along.
     */
    fun sameGame(context: Context, was: String, now: String, path: String): Unit = synchronized(this) {
        if (was.length != 16 || now.length != 16 || was == now) return@synchronized
        flush(context)
        val db = db(context)
        val f = File(path)
        val same = db.rawQuery("SELECT size, date FROM games WHERE print = ?", arrayOf(was)).use { it.moveToFirst() && it.getLong(0) == f.length() && it.getLong(1) == f.lastModified() }
        if (!same) return@synchronized  // (another file under the old name: its marks stay with the game they were made for)
        remember(context)
        db.beginTransaction()
        try {
            for (t in listOf("marks", "listed")) db.execSQL("UPDATE OR IGNORE $t SET key = ? WHERE key = ?", arrayOf<Any>(now, was))
            db.delete("games", "print = ?", arrayOf(was))
            db.setTransactionSuccessful()
        } finally { db.endTransaction() }
    }

    /**
     * Songs come into the library and get back what was said of them ([give]) in one go. [remember] must not look in between:
     * it would find them there without their marks, and take those for taken away.
     */
    fun <T> together(write: () -> T): T = synchronized(this) { write() }

    /** After a game was scanned: its songs get back what was said of them before, also those that lie elsewhere in it now. */
    fun give(context: Context, album: Soundtrack, print: String): Unit = synchronized(this) {
        val db = db(context)
        val key = Soundtracks.keyOf(print, album.system, album.path)
        val others = others(context, db, album).filter { it.first != key }
        // (Where both say something of a song, the other one is the later: it was in use until now.)
        for ((other, part) in others) for (t in listOf("marks", "listed")) db.execSQL("UPDATE OR REPLACE $t SET key = ? WHERE key = ? AND part = ?", arrayOf<Any>(key, other, part))
        if (others.isNotEmpty()) prefs(context).edit().putBoolean("tracker_new", true).apply()
        val marks = db.rawQuery("SELECT $MARK FROM marks WHERE key = ?", arrayOf(key)).use { c -> buildList { while (c.moveToNext()) add(c.mark()) } }
        val lists = db.rawQuery("SELECT key, part, file, sub, cut_from, cut_to, title, seconds, list, place FROM listed WHERE key = ? ORDER BY list, place", arrayOf(key)).use { c ->
            buildList { while (c.moveToNext()) add(ListMark(c.getString(8), c.getInt(9), SongMark(key, c.getString(1), c.getString(2), c.getInt(3), c.getDouble(4), c.getDouble(5), c.getString(6), c.getDouble(7), null, null, false, 0, 0, 0))) }
        }
        if (marks.isEmpty() && lists.isEmpty()) return@synchronized
        val moved = Soundtracks.db(context).takeBack(album.id, marks, lists)
        // (Their old places are of no use any more: the new ones are written down with the next round.)
        if (moved.isEmpty()) return@synchronized
        db.beginTransaction()
        try {
            for (m in moved) for (t in listOf("marks", "listed")) db.delete(t, "key = ? AND part = ? AND file = ? AND sub = ? AND cut_from = CAST(? AS REAL) AND cut_to = CAST(? AS REAL)", arrayOf(m.key, m.part, m.file, "${m.sub}", "${m.from}", "${m.to}"))
            db.setTransactionSuccessful()
        } finally { db.endTransaction() }
    }

    /**
     * A game and its kept music go by different keys, and only one of them is in the library: under which other keys (and for
     * which disc) something may have been said of the songs of [album].
     */
    private fun others(context: Context, db: SQLiteDatabase, album: Soundtrack): List<Pair<String, String>> {
        if (!album.own) return emptyList()
        if (!SoundKeep.alone(album)) {
            val from = "=${album.system}/"; val to = "=${album.system}0"  // (the character after "/")
            val kept = db.rawQuery("SELECT key FROM marks WHERE key > ? AND key < ? UNION SELECT key FROM listed WHERE key > ? AND key < ?", arrayOf(from, to, from, to))
                .use { c -> buildSet { while (c.moveToNext()) add(c.getString(0)) } }
            if (kept.isEmpty()) return emptyList()
            return Soundtracks.db(context).songs(album.id).map { it.part }.distinct().map { Soundtracks.keyOf("", album.system, SoundKeep.file(context, album, it).path) to it }.filter { it.first in kept }
        }
        val (file, part) = SoundKeep.keptFrom(album) ?: return emptyList()
        // (By the name of its file; a game of several discs by its title: the disc's name must be the same as well.)
        val prints = db.rawQuery("SELECT print FROM games WHERE system = ? AND ${if (part.isEmpty()) "file" else "title"} = ? ORDER BY last DESC", arrayOf(album.system, if (part.isEmpty()) file else album.title))
            .use { c -> buildList { while (c.moveToNext()) add(c.getString(0)) } }
        if (prints.isEmpty()) return emptyList()
        val here = Soundtracks.db(context).keys()
        fun said(print: String) = listOf("marks", "listed").any { t -> db.rawQuery("SELECT 1 FROM $t WHERE key = ? AND part = ? LIMIT 1", arrayOf(print, part)).use { it.moveToFirst() } }
        return prints.filter { it !in here && said(it) }.take(1).map { it to part }
    }

    /** Lets go of the marks of games that are not here. */
    fun forgetAway(context: Context): Unit = synchronized(this) {
        remember(context)
        val here = Soundtracks.db(context).keys()
        Soundtracks.db(context).dropAway()  // (else they would be written down again)
        val db = db(context)
        val away = db.rawQuery("SELECT key FROM marks UNION SELECT key FROM listed", null).use { c -> buildList { while (c.moveToNext()) add(c.getString(0)) } }.filter { it !in here }
        db.beginTransaction()
        try { for (k in away) { db.delete("marks", "key = ?", arrayOf(k)); db.delete("listed", "key = ?", arrayOf(k)) }; db.setTransactionSuccessful() } finally { db.endTransaction() }
        prefs(context).edit().putBoolean("tracker_new", true).apply()
        publish(context)
        Soundtracks.changed()
    }

    // ---- the copy ----------------------------------------------------------------------------------------------------------

    /** Once after a new install: the playlists of before are made again, and an older copy that could not be read at first is added. */
    private fun join(context: Context) {
        val p = prefs(context)
        val db = db(context)
        val copy = copyFile(context)
        if (!p.getBoolean("tracker_joined", false) && Soundtracks.mayRead(context, copy.parentFile ?: copy)) {
            if (copy.isFile && !p.getBoolean("tracker_back", false)) runCatching {
                val tmp = File(context.cacheDir, "tracker-before.db")
                copy.copyTo(tmp, true)
                try {
                    val whole = SQLiteDatabase.openDatabase(tmp.path, null, SQLiteDatabase.OPEN_READWRITE) { }.use { o -> o.rawQuery("PRAGMA quick_check(1)", null).use { it.moveToFirst() && it.getString(0) == "ok" } && plain(o) }
                    if (whole) {
                        db.execSQL("ATTACH DATABASE ? AS was", arrayOf<Any>(tmp.path))
                        // (Written by another version of the app: what both know goes over.)
                        val keys = db.rawQuery("SELECT key FROM was.marks UNION SELECT key FROM was.listed", null).use { c -> buildSet { while (c.moveToNext()) add(c.getString(0)) } }
                        fun columns(of: String) = db.rawQuery("PRAGMA $of", null).use { c -> buildList { while (c.moveToNext()) add(c.getString(1)) } }
                        try {
                            for (t in listOf("games", "marks", "lists", "listed")) {
                                val both = (columns("main.table_info($t)") intersect columns("was.table_info($t)").toSet()).joinToString()
                                if (both.isNotEmpty()) db.execSQL("INSERT OR IGNORE INTO main.$t ($both) SELECT $both FROM was.$t")
                            }
                        } finally { db.execSQL("DETACH DATABASE was") }
                        failed = null
                        // (Games that are here already, when the folder was changed: their songs get now what was said of them there.)
                        val store = Soundtracks.db(context)
                        val here = store.signed().filter { it.state == 1 }.map { it.id to it.print } + store.albums().filter { it.state == 1 && (!it.own || SoundKeep.alone(it)) }.map { it.id to "" }
                        for ((id, print) in here) store.album(id)?.let { if (SoundKeep.alone(it) || Soundtracks.keyOf(print, it.system, it.path) in keys) give(context, it, print) }
                        p.edit().putBoolean("tracker_back", true).commit()
                    } else throw java.io.IOException("not whole")
                } finally { SQLiteDatabase.deleteDatabase(tmp) }
            }.onFailure {
                // (Kept beside the new one, which would be written over it.)
                android.util.Log.w(TAG, "the copy from before: $it")
                SongFiles.aside(copy)
            }
            p.edit().putBoolean("tracker_joined", true).commit()
        }
        // The soundtracks' own database is new again (the phone throws a damaged one away): as after a new install.
        if (!p.getBoolean("tracker_back", false) && Soundtracks.db(context).let { it.lists().isEmpty() && it.signed().isEmpty() } &&
            db.rawQuery("SELECT 1 FROM lists LIMIT 1", null).use { it.moveToFirst() }) p.edit().putBoolean("tracker_back", true).commit()
        if (p.getBoolean("tracker_back", false)) {
            val store = Soundtracks.db(context)
            val there = store.lists().map { it.name }.toSet()
            db.rawQuery("SELECT name FROM lists", null).use { c -> while (c.moveToNext()) c.getString(0).let { if (it !in there) store.createList(it) } }
            p.edit().remove("tracker_back").commit()
            Soundtracks.version.value++
        }
    }

    /**
     * The test app only: a playlist to listen to, laid beside the copy by hand (tools/retrotracks/testlist.py). A line a song: the playlist,
     * the game's print, the song's file and number, its title and seconds. Songs of games that are not scanned yet come in with the scan.
     */
    private fun inbox(context: Context) {
        if (!context.packageName.endsWith(".test")) return
        val file = File(copyFile(context).parentFile, "playlists.txt")
        val stamp = "${file.length()}/${file.lastModified()}"
        val p = prefs(context)
        if (!file.isFile || p.getString("tracker_inbox", "") == stamp) return
        val rows = file.readLines().map { it.split('\t') }.filter { it.size == 6 }
        val store = Soundtracks.db(context)
        val signed = store.signed().filter { it.state == 1 }.associateBy { it.print }
        for ((name, songs) in rows.groupBy { it[0] }) {
            if (store.lists().none { it.name == name }) store.createList(name)
            val marks = songs.mapIndexed { i, s -> ListMark(name, songs.size - 1 - i, SongMark(s[1], "", s[2], s[3].toInt(), 0.0, 0.0, s[4], s[5].toDouble(), null, null, false, 0, 0, 0)) }
            for (m in marks) db(context).insertWithOnConflict("listed", null, ContentValues().apply {
                put("key", m.song.key); put("part", ""); put("file", m.song.file); put("sub", m.song.sub); put("cut_from", 0.0); put("cut_to", 0.0)
                put("title", m.song.title); put("seconds", m.song.seconds); put("list", name); put("place", m.at)
            }, SQLiteDatabase.CONFLICT_IGNORE)
            for ((print, of) in marks.groupBy { it.song.key }) signed[print]?.let { store.takeBack(it.id, emptyList(), of, true) }
        }
        p.edit().putString("tracker_inbox", stamp).commit()
        Soundtracks.version.value++
    }

    /** Once: the games scanned before there was a tracker are written down in it, with the songs they gave. */
    private fun fill(context: Context) {
        val p = prefs(context)
        if (p.getBoolean("tracker_filled", false) || Soundtracks.running) return
        val store = Soundtracks.db(context)
        SoundFinds.load(context)
        val db = db(context)
        val stamps = store.stamps()
        val had = db.rawQuery("SELECT print FROM games", null).use { c -> buildSet { while (c.moveToNext()) add(c.getString(0)) } }
        val games = store.signed().filter { it.state in 1..2 && it.print.length == 16 && it.print !in had && !it.path.endsWith(".m3u", true) }.distinctBy { it.print }
        val signs = MusicNative.signs(games.map { it.print }.toTypedArray())
        val now = System.currentTimeMillis()
        var n = 0
        for (part in games.indices.chunked(300)) {
            db.beginTransaction()
            try {
                for (i in part) {
                    val g = games[i]
                    val level = Soundtracks.reads(g.path)
                    if (stamps[g.path]?.endsWith(level) != true) continue
                    val songs = store.asFound(g.id)
                    if (songs.any { it.part.isNotEmpty() }) continue
                    val mine = SoundFinds.isMine(g.print)
                    val known = if (signs[i] != 0) 3 else if (mine || g.release > 0) 2 else 0
                    val f = File(g.path)
                    db.insertWithOnConflict("games", null, ContentValues().apply {
                        put("print", g.print); put("system", g.system); put("title", g.title); put("file", f.name); put("size", f.length()); put("date", f.lastModified())
                        put("first", now); put("last", now); put("app", ""); put("base", 0); put("level", level); put("known", if (g.state == 2) 0 else known)
                        put("origin", if (mine || known == 0) 2 else 0); put("state", g.state); put("music", songs.count { it.kind == MUSIC }); put("jingles", songs.count { it.kind == JINGLE })
                        put("sounds", songs.count { it.kind == SOUND }); if (known < 3) put("lines", packed(songs.map(::line)))
                    }, SQLiteDatabase.CONFLICT_IGNORE)
                    n++
                }
                db.setTransactionSuccessful()
            } finally { db.endTransaction() }
        }
        p.edit().putBoolean("tracker_filled", true).putBoolean("tracker_new", true).apply()
        if (n > 0) android.util.Log.i(TAG, "$n games scanned before are in the tracker now")
    }

    /** A song as the reader writes it ([FoundTrack.of] reads it); what the library doesn't keep of it is left at nothing. */
    private fun line(s: Song): String {
        fun safe(t: String) = if (t.none { it == '%' || it.isISOControl() }) t else t.toByteArray().joinToString("") { b -> val v = b.toInt() and 255; if (v in 32..126 && v != 37) v.toChar().toString() else "%%%02X".format(v) }
        return listOf("${s.sub}", if (!s.music) "0" else if (s.jingle) "2" else "1", "%.3f".format(java.util.Locale.US, s.seconds), if (s.loops) "1" else "0", "0", "0", "%.4f".format(java.util.Locale.US, s.gain),
            "0", "0", "${s.number}", s.file, safe(s.title), safe(s.artist), if (s.sect.isEmpty()) "" else safe("§" + s.sect), "").joinToString("\t")
    }

    /** Writes the copy anew when there is something new. */
    fun publish(context: Context): Unit = synchronized(this) {
        val p = prefs(context)
        val copy = copyFile(context)
        if (!p.getBoolean("tracker_joined", false) || (!p.getBoolean("tracker_new", false) && copy.isFile)) return@synchronized
        flush(context)
        val mine = db(context).path?.let(::File) ?: return@synchronized
        val dir = copy.parentFile ?: return@synchronized
        if (!Soundtracks.mayRead(context, dir)) return@synchronized
        dir.mkdirs()
        val next = File(copy.path + ".new")
        runCatching {
            // (Nobody writes meanwhile: every writer holds this object's lock.)
            mine.copyTo(next, true)
            if (!next.renameTo(copy)) { copy.delete(); if (!next.renameTo(copy)) throw java.io.IOException("could not be put in its place") }
            p.edit().putBoolean("tracker_new", false).apply()
        }.onFailure { next.delete(); android.util.Log.w(TAG, "copy: $it") }
    }

    // ---- sharing (SoundShare) ----------------------------------------------------------------------------------------------

    /** A game found here that the database did not know, and was not sent yet. */
    data class New(val print: String, val system: String, val level: String, val app: String, val base: Int, val state: Int, val took: Double, val line: String, val lines: List<String>)

    fun unshared(context: Context, most: Int): List<New> = synchronized(this) {
        flush(context)
        db(context).rawQuery("SELECT print, system, level, app, base, state, took, line, lines FROM games WHERE shared = 0 AND origin > 0 AND state IN (1, 2) AND known < 3 ORDER BY music DESC, last LIMIT ?", arrayOf("$most")).use { c ->
            buildList { while (c.moveToNext()) add(New(c.getString(0), c.getString(1), c.getString(2), c.getString(3), c.getInt(4), c.getInt(5), c.getDouble(6), c.getString(7), if (c.isNull(8)) emptyList() else runCatching { unpacked(c.getBlob(8)) }.getOrDefault(emptyList()))) }
        }
    }

    /** Own names and moved songs of games known by their print, not sent yet. */
    fun unsharedMarks(context: Context, most: Int): List<SongMark> = synchronized(this) {
        db(context).rawQuery("SELECT $MARK FROM marks WHERE shared = 0 AND length(key) = 16 AND key NOT LIKE '=%' AND cut_to = 0 AND file != '' AND (name IS NOT NULL OR kind IS NOT NULL) LIMIT ?", arrayOf("$most"))
            .use { c -> buildList { while (c.moveToNext()) add(c.mark()) } }
    }

    fun shared(context: Context, games: List<New>, marks: List<SongMark>): Unit = synchronized(this) {
        val db = db(context)
        val now = System.currentTimeMillis()
        db.beginTransaction()
        try {
            for (g in games) db.execSQL("UPDATE games SET shared = ? WHERE print = ?", arrayOf<Any>(now, g.print))
            for (m in marks) db.execSQL("UPDATE marks SET shared = ? WHERE key = ? AND part = ? AND file = ? AND sub = ? AND cut_from = ? AND cut_to = ?", arrayOf<Any>(now, m.key, m.part, m.file, m.sub, m.from, m.to))
            db.setTransactionSuccessful()
        } finally { db.endTransaction() }
        prefs(context).edit().putBoolean("tracker_new", true).apply()
    }
}
