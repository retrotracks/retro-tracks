package app.retrotracks

import android.content.ContentValues
import android.content.Context
import android.database.Cursor
import android.database.sqlite.SQLiteDatabase
import android.database.sqlite.SQLiteOpenHelper
import app.retrotracks.music.MusicNative
import app.retrotracks.music.OpenAlbum
import kotlinx.coroutines.flow.MutableStateFlow
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.text.Normalizer
import kotlin.concurrent.thread
import java.util.concurrent.ConcurrentHashMap

/** The music of one game (or one folder of music): what was read from the game itself, or a ready-made soundtrack. */
class Soundtrack(
    val id: Long,
    val system: String,
    /** The library game's file; empty when the soundtrack's game isn't in the library. */
    val game: String,
    /** The music is in the game itself (false: a folder, zip or music file of its own). */
    val own: Boolean,
    val path: String,
    val title: String,
    /** Where it was downloaded from and who made it, when known. */
    val credit: String,
    /** 0 not looked at yet, 1 has music, 2 nothing found, 3 could not be read ([why]). */
    val state: Int,
    val why: String,
    val music: Int,
    val sounds: Int,
    val seconds: Double,
    /** Left out of the lists by the user (Start → Show hidden brings it back). */
    val hidden: Boolean = false,
    /** The soundtrack that shows this one's songs among its own (another copy, region or hack of the game); 0: it has its own. */
    val lead: Long = 0,
    /** How many other copies of the game are shown with it. */
    val others: Int = 0,
    val jingles: Int = 0,
) {
    /** Songs and jingles: everything with a tune. */
    val tunes get() = music + jingles
}

/** One piece of music or one sound. */
data class Song(
    val id: Long,
    val album: Long,
    /** The disc it is on, for a game of several discs (a file beside the .m3u); else empty. */
    val part: String,
    val file: String,
    val sub: Int,
    val title: String,
    val music: Boolean,
    val seconds: Double,
    val loops: Boolean,
    val gain: Float,
    val number: Int,
    val artist: String,
    val favorite: Boolean,
    /** Hidden by the user: left out of every list and of shuffle until shown again. */
    val hidden: Boolean = false,
    /** Its name was given here (by the user, or looked up), not found with the song. */
    val named: Boolean = false,
    /** A piece cut out of a longer track (a radio station, several songs in one stream): from where to where, in seconds; 0 and 0 for a whole track. */
    val from: Double = 0.0,
    val to: Double = 0.0,
    /** A short tune (a fanfare, "level clear"): on a tab of its own, and not among a game's songs. [music] is true for it, too. */
    val jingle: Boolean = false,
    /** How often it was listened to. */
    val plays: Int = 0,
    /** The game it is from, on a disc that holds several (a collection, the old games in Super Smash Bros. Brawl); else empty. */
    val sect: String = "",
) {
    val cut get() = to > 0
    val kind get() = if (!music) SOUND else if (jingle) JINGLE else MUSIC
}

/** What a piece is, as the database has it. */
const val SOUND = 0
const val MUSIC = 1
const val JINGLE = 2
/** Music that comes to an end this soon is a jingle, too (seconds). */
const val JINGLE_UNDER = 10

class SongList(val id: Long, val name: String, val count: Int, val seconds: Double)

/** Is a song of the same name as long as it was? (Measured better, it can be up to 1 % longer.) */
private fun asLong(a: Double, b: Double) = kotlin.math.abs(a - b) < maxOf(1.5, b * 0.015)

/**
 * Where in the game a song begins, or its number there, without how it is read: that part of its place changes when it is
 * put right ("x/@000289823904-10289152~b32000x2i2.genh", "rom.nes/@chip~...~m6..32154.8.vgm"; [number]: whether the song
 * repeats, the "m", doesn't count either). Null: its place says no more.
 */
private fun spot(file: String, number: Boolean = false): String? {
    val at = file.lastIndexOf('/') + 1
    val m = SPOT.matchEntire(file.substring(at)) ?: return null
    return file.substring(0, at) + (m.groups[1]?.value ?: ((if (number) "#" else m.groups[2]!!.value) + m.groups[3]!!.value))
}
private val SPOT = Regex("""@(\d+)-\d+~.*|@[a-z]+~.*~([a-z]+)(\d+)\.\..*""")
/** The music program of a cartridge's song ("rom.nes/@chip~..."): a game can have two, and both number their songs from 1. */
private fun program(file: String) = if (numbered(file)) file.substringBeforeLast('~') else null

/** Finds the song that lies where another one lay, when a game's songs were cut anew ("x/@<from>-<size>~..."; [of]: the songs as they are now). */
private class Lying<T>(of: Iterable<T>, place: (T) -> Triple<String, String, Int>) {
    private class At<T>(val from: Long, val to: Long, val song: T)
    private val songs = HashMap<String, ArrayList<At<T>>>()
    private fun <S> cut(part: String, file: String, sub: Int, song: S): Pair<String, At<S>>? {
        val m = RANGE.find(file) ?: return null
        val from = m.groupValues[1].toLongOrNull() ?: return null
        return "$part\t${file.substring(0, m.range.first)}\t$sub" to At(from, from + (m.groupValues[2].toLongOrNull() ?: return null), song)
    }
    init { for (s in of) place(s).let { (part, file, sub) -> cut(part, file, sub, s) }?.let { (k, a) -> songs.getOrPut(k) { ArrayList() } += a } }
    /** Nothing when two lie there alike. */
    fun where(part: String, file: String, sub: Int): T? {
        val (k, old) = cut(part, file, sub, Unit) ?: return null
        val size = (old.to - old.from).toDouble()
        val both = songs[k].orEmpty().mapNotNull { a -> (minOf(a.to, old.to) - maxOf(a.from, old.from)).takeIf { it > 0 }?.let { a to it } }.sortedByDescending { it.second }
        val (a, n) = both.firstOrNull() ?: return null
        if (n < size * 0.3 || n < size * 0.5 && n < (a.to - a.from) * 0.5 || both.size > 1 && both[1].second > n * 0.8) return null
        return a.song
    }
}
private val RANGE = Regex("""@(\d+)-(\d+)~[^/]*$""")
/** To the thousandth, as it is written in the lists: in a game with hundreds of songs many are nearly as long as another. */
private fun justAsLong(a: Double, b: Double) = kotlin.math.abs(a - b) < 0.002
/** A cartridge's song has a number: one as long as it is with another number is another song. */
private fun numbered(file: String) = spot(file)?.let { it != spot(file, true) } == true

/** The orders a list of songs can be in: the newest first, by name, by game, the most played first. */
const val SORT_NEW = 0
const val SORT_NAME = 1
const val SORT_GAME = 2
const val SORT_PLAYED = 3

/**
 * The games with music as the pages list them. With thousands of games counting their songs takes a moment, so what was read
 * last is kept: a page shows that at once when it opens, and reads anew only when something was written since.
 */
object SoundLists {
    private class Kept(val stamp: String, val lists: SoundtrackDb.Lists) { val by = lists.games.groupBy { it.system } }
    private val kept = arrayOfNulls<Kept>(2)

    private fun stamp(c: Context) = "${Soundtracks.version.value} ${Soundtracks.db(c).writes} ${Soundtracks.prefs(c).getBoolean("hide_hacks", false)}"

    /** What was read last, right away; null: nothing yet. */
    fun last(system: String?, hidden: Boolean): List<Soundtrack>? = kept[if (hidden) 1 else 0]?.let { k -> if (system == null) k.lists.games else k.by[system].orEmpty() }

    /** As it is now. Not for the screen's thread. */
    fun games(c: Context, system: String?, hidden: Boolean): List<Soundtrack> { read(c, hidden); return last(system, hidden)!! }
    fun albums(c: Context): List<Soundtrack> = read(c, false).lists.albums

    @Synchronized private fun read(c: Context, hidden: Boolean): Kept {
        val at = if (hidden) 1 else 0
        // (Asked before it is read: what is written meanwhile makes it old again.)
        val s = stamp(c)
        kept[at]?.takeIf { it.stamp == s }?.let { return it }
        val began = android.os.SystemClock.elapsedRealtime()
        return Kept(s, Soundtracks.db(c).lists(hidden)).also {
            kept[at] = it
            android.util.Log.i("Soundtracks", "lists: ${it.lists.games.size} games read in ${android.os.SystemClock.elapsedRealtime() - began} ms")
        }
    }

    // What else the pages wait for: each keeps what it was last time.
    /** How many games each console has. */
    @Volatile var owned: Map<String, Int>? = null
    private val bare = java.util.concurrent.ConcurrentHashMap<String, List<Pair<Game, String>>>()
    /** A console's games without music. */
    fun bare(system: String): List<Pair<Game, String>>? = bare[system]
    fun bare(system: String, l: List<Pair<Game, String>>) { bare[system] = l }
    /** The Tracks page's songs: many, so only while there is room for them. */
    private var songs: java.lang.ref.SoftReference<Pair<String, List<Song>>>? = null
    fun tracks(sort: Int, hidden: Boolean): List<Song>? = songs?.get()?.takeIf { it.first == "$sort $hidden" }?.second
    fun tracks(c: Context, sort: Int, hidden: Boolean): List<Song> = Soundtracks.db(c).tracks(sort, hidden).also { songs = java.lang.ref.SoftReference("$sort $hidden" to it) }
}

/** Soundtracks, favourites and playlists (a database of its own, beside the library's). */
class SoundtrackDb(private val context: Context) : SQLiteOpenHelper(context.applicationContext, "soundtracks.db", null, 3) {
    override fun onConfigure(db: SQLiteDatabase) { db.enableWriteAheadLogging() }

    /** Goes up whenever something is about to be written: what was read before may be old then ([SoundLists]). */
    @Volatile var writes = 0
        private set
    override fun getWritableDatabase(): SQLiteDatabase { writes++; return super.getWritableDatabase() }

    // Added without a new version number: an older Retro Tracks put back over this one can still open the database.
    override fun onOpen(db: SQLiteDatabase) {
        if (db.isReadOnly) return
        val there = db.rawQuery("PRAGMA table_info(albums)", null).use { c -> generateSequence { if (c.moveToNext()) c.getString(1) else null }.toSet() }
        if ("hidden" !in there) db.execSQL("ALTER TABLE albums ADD COLUMN hidden INTEGER NOT NULL DEFAULT 0")
        if ("print" !in there) db.execSQL("ALTER TABLE albums ADD COLUMN print TEXT NOT NULL DEFAULT ''")
        // (The real name the music database knows for a song.)
        val songs = db.rawQuery("PRAGMA table_info(songs)", null).use { c -> generateSequence { if (c.moveToNext()) c.getString(1) else null }.toSet() }
        if ("known" !in songs) db.execSQL("ALTER TABLE songs ADD COLUMN known TEXT")
        // (One soundtrack for each game, see SoundGroups. family: its game code, null until it was looked for;
        // release: 1 an official one, 2 a hack; relative: another release is known; called: its title there; lead: the
        // soundtrack that shows it, 0 its own; same: a repeat of a song shown before.)
        for ((name, kind) in listOf("family" to "TEXT", "release" to "INTEGER NOT NULL DEFAULT 0", "relative" to "INTEGER NOT NULL DEFAULT 0",
            "called" to "TEXT NOT NULL DEFAULT ''", "lead" to "INTEGER NOT NULL DEFAULT 0", "nth" to "INTEGER NOT NULL DEFAULT 0", "hack" to "INTEGER NOT NULL DEFAULT 0",
            // (Away: its folder is no longer among the games' folders, see [present].)
            "away" to "INTEGER NOT NULL DEFAULT 0"))
            if (name !in there) db.execSQL("ALTER TABLE albums ADD COLUMN $name $kind")
        if ("same" !in songs) db.execSQL("ALTER TABLE songs ADD COLUMN same INTEGER NOT NULL DEFAULT 0")
        // (Plays, played: how often, and when last; signs: what the database's song list of this game was like when it
        // was taken, see SoundUpdates; newer: it has another one now.)
        for (name in listOf("plays", "played")) if (name !in songs) db.execSQL("ALTER TABLE songs ADD COLUMN $name INTEGER NOT NULL DEFAULT 0")
        // (0.8.6. sect: the game a song is from, on a disc that holds several.)
        if ("sect" !in songs) db.execSQL("ALTER TABLE songs ADD COLUMN sect TEXT NOT NULL DEFAULT ''")
        if ("signs" !in there) db.execSQL("ALTER TABLE albums ADD COLUMN signs TEXT NOT NULL DEFAULT ''")
        if ("newer" !in there) db.execSQL("ALTER TABLE albums ADD COLUMN newer INTEGER NOT NULL DEFAULT 0")
        // (How many songs each game has, counted without reading the songs themselves.)
        db.execSQL("CREATE INDEX IF NOT EXISTS songs_sum ON songs(album, gone, hidden, same, kind, music, seconds)")
        // (Jingles are a kind of their own. What was found before is sorted by its length once; a rescan does it by ear.)
        val p = Soundtracks.prefs(context)
        if (!p.getBoolean("jingles_apart", false)) {
            db.execSQL("UPDATE songs SET music = $JINGLE WHERE music = $MUSIC AND loops = 0 AND seconds < $JINGLE_UNDER AND cut_to = 0")
            p.edit().putBoolean("jingles_apart", true).apply()
        }
    }

    override fun onCreate(db: SQLiteDatabase) {
        db.execSQL("""CREATE TABLE albums(id INTEGER PRIMARY KEY AUTOINCREMENT, system TEXT NOT NULL, game TEXT NOT NULL DEFAULT '',
            own INTEGER NOT NULL, path TEXT NOT NULL UNIQUE, title TEXT NOT NULL, credit TEXT NOT NULL DEFAULT '',
            state INTEGER NOT NULL DEFAULT 0, why TEXT NOT NULL DEFAULT '', stamp TEXT NOT NULL DEFAULT '')""")
        db.execSQL(songsTable("songs"))
        db.execSQL("CREATE INDEX songs_album ON songs(album)")
        db.execSQL("CREATE INDEX songs_fav ON songs(fav) WHERE fav > 0")
        db.execSQL("CREATE TABLE lists(id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL, made INTEGER NOT NULL)")
        db.execSQL("CREATE TABLE listed(list INTEGER NOT NULL, song INTEGER NOT NULL, place INTEGER NOT NULL, PRIMARY KEY(list, song))")
    }

    // (cut_from / cut_to: a piece cut out of a longer track, in seconds; both 0 for the track itself.)
    private fun songsTable(name: String) = """CREATE TABLE $name(id INTEGER PRIMARY KEY AUTOINCREMENT, album INTEGER NOT NULL, part TEXT NOT NULL DEFAULT '',
            file TEXT NOT NULL, sub INTEGER NOT NULL, title TEXT NOT NULL, name TEXT, music INTEGER NOT NULL, kind INTEGER,
            seconds REAL NOT NULL, loops INTEGER NOT NULL, gain REAL NOT NULL, number INTEGER NOT NULL, artist TEXT NOT NULL DEFAULT '',
            place INTEGER NOT NULL, fav INTEGER NOT NULL DEFAULT 0, gone INTEGER NOT NULL DEFAULT 0, hidden INTEGER NOT NULL DEFAULT 0,
            cut_from REAL NOT NULL DEFAULT 0, cut_to REAL NOT NULL DEFAULT 0,
            UNIQUE(album, part, file, sub, cut_from, cut_to))"""

    override fun onUpgrade(db: SQLiteDatabase, from: Int, to: Int) {
        if (from < 2) db.execSQL("ALTER TABLE songs ADD COLUMN hidden INTEGER NOT NULL DEFAULT 0")
        if (from < 3) {
            // Pieces of a track: the table is made anew, as the rule on what may be there twice changes.
            val columns = "id, album, part, file, sub, title, name, music, kind, seconds, loops, gain, number, artist, place, fav, gone, hidden"
            db.execSQL(songsTable("songs_new"))
            db.execSQL("INSERT INTO songs_new($columns) SELECT $columns FROM songs")
            db.execSQL("DROP TABLE songs")
            db.execSQL("ALTER TABLE songs_new RENAME TO songs")
            db.execSQL("CREATE INDEX songs_album ON songs(album)")
            db.execSQL("CREATE INDEX songs_fav ON songs(fav) WHERE fav > 0")
        }
    }

    // ---- soundtracks ------------------------------------------------------------------------------------------------

    private val albumColumns = """a.id, a.system, a.game, a.own, a.path, a.title, a.credit, a.state, a.why,
        (SELECT COUNT(*) FROM songs s WHERE s.album = a.id AND s.gone = 0 AND s.hidden = 0 AND COALESCE(s.kind, s.music) = 1),
        (SELECT COUNT(*) FROM songs s WHERE s.album = a.id AND s.gone = 0 AND s.hidden = 0 AND COALESCE(s.kind, s.music) = 0),
        (SELECT COALESCE(SUM(s.seconds), 0) FROM songs s WHERE s.album = a.id AND s.gone = 0 AND s.hidden = 0 AND COALESCE(s.kind, s.music) = 1), a.hidden, a.lead,
        (SELECT COUNT(*) FROM songs s WHERE s.album = a.id AND s.gone = 0 AND s.hidden = 0 AND COALESCE(s.kind, s.music) = 2)"""

    private fun Cursor.soundtrack() = Soundtrack(getLong(0), getString(1), getString(2), getInt(3) == 1, getString(4), getString(5),
        getString(6), getInt(7), getString(8), getInt(9), getInt(10), getDouble(11), getInt(12) == 1, getLong(13), jingles = getInt(14))

    private fun <T> Cursor.all(read: Cursor.() -> T): List<T> = use { c -> buildList { while (c.moveToNext()) add(c.read()) } }

    /** What a soundtrack holds: songs, sounds, the songs' seconds, jingles; and the same without what repeats another copy's. */
    private class Count(val music: Int, val sounds: Int, val seconds: Double, val jingles: Int, val ownMusic: Int, val ownSounds: Int, val ownSeconds: Double, val ownJingles: Int)

    // (All soundtracks at once: one walk through the index, where asking for each on its own took one per number.)
    private fun counts(): Map<Long, Count> = readableDatabase.rawQuery("""SELECT album, SUM(k = 1), SUM(k = 0), SUM(CASE WHEN k = 1 THEN seconds ELSE 0 END), SUM(k = 2),
        SUM(k = 1 AND same = 0), SUM(k = 0 AND same = 0), SUM(CASE WHEN k = 1 AND same = 0 THEN seconds ELSE 0 END), SUM(k = 2 AND same = 0)
        FROM (SELECT album, same, seconds, COALESCE(kind, music) AS k FROM songs WHERE gone = 0 AND hidden = 0) GROUP BY album""", null)
        .use { c -> HashMap<Long, Count>().apply { while (c.moveToNext()) put(c.getLong(0), Count(c.getInt(1), c.getInt(2), c.getDouble(3), c.getInt(4), c.getInt(5), c.getInt(6), c.getDouble(7), c.getInt(8))) } }

    fun albums(): List<Soundtrack> = albums(counts())
    private fun albums(n: Map<Long, Count>): List<Soundtrack> = readableDatabase.rawQuery("SELECT id, system, game, own, path, title, credit, state, why, hidden, lead FROM albums", null).all {
        val k = n[getLong(0)]
        Soundtrack(getLong(0), getString(1), getString(2), getInt(3) == 1, getString(4), getString(5), getString(6), getInt(7), getString(8),
            k?.music ?: 0, k?.sounds ?: 0, k?.seconds ?: 0.0, getInt(9) == 1, getLong(10), jingles = k?.jingles ?: 0)
    }
    fun album(id: Long): Soundtrack? = readableDatabase.rawQuery("SELECT $albumColumns FROM albums a WHERE a.id = ?", arrayOf("$id"))
        .all { soundtrack() }.firstOrNull()
    fun albumAt(path: String): Soundtrack? = readableDatabase.rawQuery("SELECT $albumColumns FROM albums a WHERE a.path = ?", arrayOf(path))
        .all { soundtrack() }.firstOrNull()
    /** Everything known for one game: its own music first. */
    fun albumsOf(game: String): List<Soundtrack> = readableDatabase.rawQuery(
        "SELECT $albumColumns FROM albums a WHERE a.game = ? ORDER BY a.own DESC, a.title COLLATE NOCASE", arrayOf(game)).all { soundtrack() }

    // ---- one soundtrack for each game (SoundGroups) ---------------------------------------------------------------------

    /** Leaves out what is not an official game, when that was asked for, and games of folders that were taken out. */
    private val official get() = if (Soundtracks.prefs(context).getBoolean("hide_hacks", false)) "(a.hack = 0 AND a.away = 0)" else "a.away = 0"

    /**
     * The games that have a soundtrack ([system]'s, or all): each once, with what all its copies have between them, by name.
     */
    fun games(system: String? = null, hidden: Boolean = false): List<Soundtrack> = lists(hidden).games.let { l -> if (system == null) l else l.filter { it.system == system } }

    /** Every soundtrack, and the games as they are listed. */
    class Lists(val albums: List<Soundtrack>, val games: List<Soundtrack>)

    fun lists(hidden: Boolean = false): Lists {
        class Sum(var music: Int = 0, var sounds: Int = 0, var seconds: Double = 0.0, var jingles: Int = 0)
        val counts = counts()
        val every = albums(counts)
        val hacks = readableDatabase.rawQuery("SELECT a.id FROM albums a WHERE NOT $official", null).all { getLong(0) }.toSet()
        val sums = HashMap<Long, Sum>()
        for (a in every) if ((hidden || !a.hidden) && a.id !in hacks) counts[a.id]?.let { k ->
            sums.getOrPut(if (a.lead == 0L) a.id else a.lead) { Sum() }.apply { music += k.ownMusic; sounds += k.ownSounds; seconds += k.ownSeconds; jingles += k.ownJingles }
        }
        val all = every.filter { it.state == 1 && it.tunes + it.sounds > 0 && (hidden || !it.hidden) && it.id !in hacks }
        // (A game's own music, or a ready-made soundtrack of it: the one with more.)
        val each = all.groupBy { it.game.ifEmpty { it.path } }.map { (_, l) -> l.maxByOrNull { it.tunes * 2 + if (it.own) 1 else 0 }!! }
        val others = each.filter { it.lead != 0L }.groupingBy { it.lead }.eachCount()
        val shown = each.map { it.id }.toSet()
        return Lists(every, each.filter { it.lead == 0L || it.lead !in shown }.map { a ->
            val sum = sums[a.id] ?: return@map a
            Soundtrack(a.id, a.system, a.game, a.own, a.path, a.title, a.credit, a.state, a.why, sum.music, sum.sounds, sum.seconds, a.hidden, a.lead, others[a.id] ?: 0, sum.jingles)
        }.sortedBy { it.title.lowercase() })
    }

    /** [album] and the other copies of its game, in their order; what "Hide ROM hacks" leaves out is not among them. */
    fun group(album: Long): List<Soundtrack> = readableDatabase.rawQuery("""SELECT $albumColumns FROM albums a
        WHERE a.id = ? OR (a.lead = ? AND $official AND a.state = 1) ORDER BY a.nth""", arrayOf("$album", "$album")).all { soundtrack() }

    /** The other copies of the games ([games]) and what they are called: the soundtrack that shows each, and its title. */
    fun copies(hidden: Boolean = false): List<Pair<Long, String>> = readableDatabase.rawQuery(
        "SELECT a.lead, a.title FROM albums a WHERE a.lead != 0 AND a.state = 1 AND $official AND (a.hidden = 0 OR ${if (hidden) 1 else 0} = 1)", null).all { getLong(0) to getString(1) }
    /** The games inside other games ([Song.sect]): the soundtrack that holds each, and its name. */
    fun inner(): List<Pair<Long, String>> = readableDatabase.rawQuery(
        "SELECT DISTINCT a.lead, s.album, s.sect FROM songs s JOIN albums a ON a.id = s.album WHERE s.sect != '' AND s.gone = 0 AND a.state = 1", null).all { (if (getLong(0) != 0L) getLong(0) else getLong(1)) to getString(2) }
    fun titles(): List<Pair<Long, String>> = readableDatabase.rawQuery("SELECT id, title FROM albums", null).all { getLong(0) to getString(1) }
    /** What every song and jingle in the lists is called, game after game: [each] gets its id, its soundtrack, its name and the game inside it is from ("": none). */
    fun names(hidden: Boolean, each: (Long, Long, String, String) -> Unit) = readableDatabase.rawQuery("""SELECT s.id, s.album, $nameSql, s.sect FROM songs s JOIN albums a ON a.id = s.album
        WHERE s.gone = 0 AND s.same = 0 AND $official AND ((s.hidden = 0 AND a.hidden = 0) OR ${if (hidden) 1 else 0} = 1) AND a.state = 1 AND COALESCE(s.kind, s.music) IN (1, 2)
        ORDER BY a.title COLLATE NOCASE, s.album, s.place, s.cut_from""", null).use { c -> while (c.moveToNext()) each(c.getLong(0), c.getLong(1), c.getString(2), c.getString(3)) }

    /** Files looked through whose game code is not known yet. */
    fun unidentified(): List<Pair<Long, String>> = readableDatabase.rawQuery(
        "SELECT id, path FROM albums WHERE own = 1 AND state = 1 AND family IS NULL", null).all { getLong(0) to getString(1) }

    fun setRelease(album: Long, said: List<String>, print: String? = null) {
        writableDatabase.update("albums", ContentValues().apply {
            print?.let { put("print", it) }
            put("family", said.getOrElse(1) { "" }); put("release", said.getOrElse(4) { "" }.toIntOrNull() ?: 0)
            put("relative", said.getOrElse(5) { "" }.toIntOrNull() ?: 0); put("called", said.getOrElse(6) { "" })
        }, "id = ?", arrayOf("$album"))
    }

    /** Notes what a newer database says of the games looked through before: some were not known then, some are known as hacks now. */
    fun knowAgain() {
        val all = readableDatabase.rawQuery("SELECT id, print, COALESCE(family, ''), release, relative, called FROM albums WHERE own = 1 AND state = 1 AND family IS NOT NULL AND print != ''", null)
            .all { listOf(getString(0), getString(1), getString(2), "${getInt(3)}\t${getInt(4)}\t${getString(5)}") }
        for (part in all.chunked(500)) {
            val now = String(app.retrotracks.music.MusicNative.releases(part.map { it[1] }.toTypedArray(), part.map { it[2] }.toTypedArray())).split('\n')
            if (now.size == part.size) several { for ((a, line) in part.zip(now)) if (line != a[3]) setRelease(a[0].toLong(), listOf("", a[2], "", "") + line.split('\t')) }
        }
    }

    // (Not the helper's own lock: the player and the pages would wait for the database all that while.)
    private val arranging = Any()
    /** Works out which soundtracks are of one game, and which of their songs are repeats. */
    fun arrange(): Unit = synchronized(arranging) {
        val r = readableDatabase
        val read = HashMap<Long, List<SoundGroups.Piece>>()
        fun pieces(id: Long) = read.getOrPut(id) {
            r.rawQuery("SELECT id, album, part, title, seconds, gain FROM songs WHERE album = ? AND gone = 0 AND cut_to = 0 ORDER BY place", arrayOf("$id"))
                .all { SoundGroups.Piece(getLong(0), getLong(1), getString(2), getString(3), getDouble(4), getFloat(5)) }
        }
        val entries = r.rawQuery("""SELECT a.id, a.system, a.game, a.own, a.path, a.title, COALESCE(a.family, ''), a.release, a.relative, a.called,
            (SELECT COUNT(*) FROM songs s WHERE s.album = a.id AND s.gone = 0),
            (SELECT COUNT(*) FROM songs s WHERE s.album = a.id AND s.gone = 0 AND (s.name IS NOT NULL OR s.known IS NOT NULL)), a.hidden, a.away FROM albums a WHERE a.state = 1""", null).all {
            (getInt(12) == 1) to SoundGroups.Entry(getLong(0), getString(1), getString(2), getInt(3) == 1, getString(4), getString(5), getString(6), getInt(7), getInt(8) == 1, getString(9), getInt(10), getInt(11),
                there = getInt(13) == 0 && File(getString(4)).exists())
        }.filter { (_, e) -> e.songs > 0 }
        // (Hidden games are grouped among themselves.) (Of a game's own music and a ready-made soundtrack of it, the pages show one; that one is grouped.)
        val places = entries.groupBy({ it.first }, { it.second }).values.map { all ->
            SoundGroups.places(all.groupBy { it.game.ifEmpty { it.path } }.map { (_, l) -> l.maxByOrNull { it.songs * 2 + if (it.own) 1 else 0 }!! }, ::pieces)
        }.fold(emptyMap<Long, SoundGroups.Place>()) { a, b -> a + b }
        val repeats = HashSet<Long>()
        val groups = places.entries.filter { it.value.lead != 0L }.groupBy({ it.value.lead }, { it.key to it.value.nth })
        for ((lead, l) in groups) {
            val order = listOf(lead) + l.sortedBy { it.second }.map { it.first }
            repeats += SoundGroups.repeats(order.map(::pieces))
        }
        val db = writableDatabase
        db.beginTransaction()
        try {
            db.execSQL("UPDATE albums SET lead = 0, nth = 0, hack = 0 WHERE lead != 0 OR nth != 0 OR hack != 0")
            for ((id, p) in places) if (p.lead != 0L || p.hack) db.execSQL("UPDATE albums SET lead = ?, nth = ?, hack = ? WHERE id = ?", arrayOf<Any>(p.lead, p.nth, if (p.hack) 1 else 0, id))
            db.execSQL("UPDATE songs SET same = 0 WHERE same != 0")
            for (part in repeats.chunked(500)) db.execSQL("UPDATE songs SET same = 1 WHERE id IN (${part.joinToString(",")})")
            // (The pieces of a track that is a repeat are repeats too.)
            db.execSQL("""UPDATE songs SET same = 1 WHERE cut_to > 0 AND EXISTS (SELECT 1 FROM songs p WHERE p.album = songs.album AND p.part = songs.part
                AND p.file = songs.file AND p.sub = songs.sub AND p.cut_to = 0 AND p.same = 1)""")
            db.setTransactionSuccessful()
        } finally { db.endTransaction() }
    }

    /** The games ([paths]) that are in the library now: soundtracks of others are left out of the lists until they are back. [keep]: those that play without their game. */
    fun present(paths: Set<String>, keep: (Soundtrack) -> Boolean) {
        val was = readableDatabase.rawQuery("SELECT id FROM albums WHERE away = 1", null).all { getLong(0) }.toSet()
        val now = albums().filter { it.own && !SoundKeep.alone(it) && it.path !in paths && !keep(it) }.map { it.id }.toSet()
        if (was == now) return
        several {
            for (id in was - now) writableDatabase.execSQL("UPDATE albums SET away = 0 WHERE id = ?", arrayOf<Any>(id))
            for (id in now - was) writableDatabase.execSQL("UPDATE albums SET away = 1 WHERE id = ?", arrayOf<Any>(id))
        }
        // (A hack whose game is gone has to show all of its music again.)
        SoundGroups.stale(context)
        Soundtracks.changed()
    }

    fun stamp(path: String): String? = readableDatabase.rawQuery("SELECT stamp FROM albums WHERE path = ? AND state > 0", arrayOf(path))
        .use { if (it.moveToFirst()) it.getString(0) else null }
    fun stamps(): Map<String, String> = readableDatabase.rawQuery("SELECT path, stamp FROM albums WHERE state > 0", null)
        .use { c -> buildMap { while (c.moveToNext()) put(c.getString(0), c.getString(1)) } }

    /** Which console each game was looked through as. */
    fun systems(): Map<String, String> = readableDatabase.rawQuery("SELECT path, system FROM albums WHERE own = 1 AND state > 0", null)
        .use { c -> buildMap { while (c.moveToNext()) put(c.getString(0), c.getString(1)) } }

    /** The soundtrack at [path], written down when it is new. */
    fun ensure(system: String, game: String, own: Boolean, path: String, title: String, credit: String? = null): Long {
        val db = writableDatabase
        db.rawQuery("SELECT id FROM albums WHERE path = ?", arrayOf(path)).use { c ->
            if (c.moveToFirst()) {
                val id = c.getLong(0)
                db.update("albums", ContentValues().apply {
                    put("system", system); put("game", game); put("title", title); credit?.let { put("credit", it) }
                }, "id = ?", arrayOf("$id"))
                return id
            }
        }
        return db.insertOrThrow("albums", null, ContentValues().apply {
            put("system", system); put("game", game); put("own", if (own) 1 else 0); put("path", path); put("title", title)
            put("credit", credit.orEmpty())
        })
    }

    /**
     * A game that moved, or was converted (.iso to .rvz), keeps its soundtrack: the entry of a file with the same name, but
     * for its ending, that is no longer there. Only when there is just one.
     */
    fun moved(system: String, path: String): Boolean {
        // (Unpacked games are all called alike: those go by their folder.)
        fun name(p: String) = File(p).let { f -> if (f.nameWithoutExtension.lowercase() in ALIKE) f.parentFile?.name ?: f.name else f.nameWithoutExtension }.lowercase()
        val wanted = name(path)
        val old = readableDatabase.rawQuery("SELECT id, path FROM albums WHERE system = ? AND own = 1", arrayOf(system))
            .all { getLong(0) to getString(1) }.filter { (_, p) -> p != path && name(p) == wanted && !File(p).exists() }.singleOrNull() ?: return false
        writableDatabase.update("albums", ContentValues().apply { put("path", path); put("game", path) }, "id = ?", arrayOf("${old.first}"))
        return true
    }
    private val ALIKE = setOf("default", "eboot", "game", "disc", "boot", "main")

    /**
     * What a look through [album] found ([songs] null: nothing to read, [why]). Favourites and names of songs found again
     * stay. Returns how many songs are new, have another place than before or are left behind with their old one: the
     * tracker is asked about them (see [takeBack]).
     */
    fun found(album: Long, stamp: String, why: String, songs: List<Song>?): Int {
        val db = writableDatabase
        var new = 0
        // It could not be read this time (it took too long, its keys are gone...): the songs known already stay as they are,
        // with their names, favourites and pieces. Only the look is noted.
        if (songs.isNullOrEmpty() && why.isNotEmpty() && db.rawQuery("SELECT 1 FROM songs WHERE album = ? AND gone = 0 LIMIT 1", arrayOf("$album")).use { it.moveToFirst() }) {
            db.update("albums", ContentValues().apply { put("stamp", stamp) }, "id = ? AND state = 1", arrayOf("$album"))
            return 0
        }
        db.beginTransaction()
        try {
            db.execSQL("UPDATE songs SET gone = 1 WHERE album = ?", arrayOf<Any>(album))
            // (A game looked at for the first time has no songs to look for among.)
            val had = db.rawQuery("SELECT 1 FROM songs WHERE album = ? LIMIT 1", arrayOf("$album")).use { it.moveToFirst() }
            if (had) new += carry(db, album, songs.orEmpty())
            songs.orEmpty().forEachIndexed { i, s ->
                val v = ContentValues().apply {
                    put("title", s.title); put("music", s.kind); put("seconds", s.seconds); put("loops", if (s.loops) 1 else 0)
                    put("gain", s.gain); put("number", s.number); put("artist", s.artist); put("place", i); put("gone", 0); put("sect", s.sect)
                }
                if (!had || db.update("songs", v, "album = ? AND part = ? AND file = ? AND sub = ? AND cut_to = 0", arrayOf("$album", s.part, s.file, "${s.sub}")) == 0)
                    { db.insert("songs", null, v.apply { put("album", album); put("part", s.part); put("file", s.file); put("sub", s.sub) }); new++ }
            }
            // Songs no longer there, unless they are favourites or in a playlist.
            // The pieces a track was cut into stay as long as the track itself is still there, in its place.
            db.execSQL("""UPDATE songs SET gone = 0, place = (SELECT p.place FROM songs p WHERE p.album = songs.album AND p.part = songs.part AND p.file = songs.file
                AND p.sub = songs.sub AND p.cut_to = 0) WHERE album = ? AND cut_to > 0 AND EXISTS (SELECT 1 FROM songs p WHERE p.album = songs.album
                AND p.part = songs.part AND p.file = songs.file AND p.sub = songs.sub AND p.cut_to = 0 AND p.gone = 0)""", arrayOf<Any>(album))
            db.execSQL("DELETE FROM songs WHERE album = ? AND gone = 1 AND fav = 0 AND id NOT IN (SELECT song FROM listed)", arrayOf<Any>(album))
            db.update("albums", ContentValues().apply {
                put("state", if (!songs.isNullOrEmpty()) 1 else if (why.isNotEmpty()) 3 else 2); put("why", why); put("stamp", stamp)
            }, "id = ?", arrayOf("$album"))
            if (had) new += db.rawQuery("SELECT COUNT(*) FROM songs WHERE album = ? AND gone = 1 AND cut_to = 0", arrayOf("$album")).use { it.moveToFirst(); it.getInt(0) }
            db.setTransactionSuccessful()
        } finally { db.endTransaction() }
        return new
    }

    /**
     * A song's place says how it is read there, too, and both can be put right. Entries of [album] whose place is not among
     * [songs] any more, but whose song is, get its new place: so a song has one entry, with what the game's page, playlists,
     * favourites and the most played need to play it, and nothing of it is left behind. Returns how many did.
     */
    private fun carry(db: SQLiteDatabase, album: Long, songs: List<Song>): Int {
        class Row(val id: Long, val part: String, val file: String, val sub: Int, val title: String, val seconds: Double)
        fun at(part: String, file: String, sub: Int) = "$part\t$file\t$sub"
        fun begins(part: String, file: String, sub: Int, number: Boolean) = spot(file, number)?.let { at(part, it, sub) }
        val now = songs.associateByTo(LinkedHashMap()) { at(it.part, it.file, it.sub) }
        val places = HashSet<String>()
        val before = HashSet<String>()
        // (Those that something is said of first: two old entries can be one song now.)
        val left = db.rawQuery("""SELECT id, part, file, sub, title, seconds FROM songs WHERE album = ? AND cut_to = 0
            ORDER BY id IN (SELECT song FROM listed) DESC, fav > 0 DESC, name IS NOT NULL DESC, kind IS NOT NULL OR hidden = 1 OR plays > 0 DESC, place""", arrayOf("$album"))
            .all { Row(getLong(0), getString(1), getString(2), getInt(3), getString(4), getDouble(5)) }
            .filterTo(ArrayList()) { r -> program(r.file)?.let { before += it }; at(r.part, r.file, r.sub).let { places += it; it !in now } }
        val free = now.filterTo(LinkedHashMap()) { it.key !in places }
        if (left.isEmpty() || free.isEmpty()) return 0
        var moved = 0
        fun each(find: (Row) -> Song?) = left.removeAll { r ->
            val s = find(r)?.takeIf { free.remove(at(it.part, it.file, it.sub)) != null } ?: return@removeAll false
            // (The pieces it was cut into go along, if it is as long as it was.)
            db.execSQL("UPDATE OR IGNORE songs SET part = ?, file = ?, sub = ? WHERE album = ? AND part = ? AND file = ? AND sub = ?" + if (asLong(s.seconds, r.seconds)) "" else " AND cut_to = 0",
                arrayOf<Any>(s.part, s.file, s.sub, album, r.part, r.file, r.sub))
            moved++
            true
        }
        fun Song.free() = at(part, file, sub) in free
        val titles = free.values.groupBy { it.title }
        each { r -> titles[r.title].orEmpty().filter { it.free() && asLong(it.seconds, r.seconds) }.minByOrNull { kotlin.math.abs(it.seconds - r.seconds) } }
        // (The same number counts in the same music program only, or where one program took the place of the other.)
        val programs = songs.mapNotNullTo(HashSet()) { program(it.file) }
        fun same(old: String, new: String): Boolean { val a = program(old); val b = program(new); return a == b || a != null && b != null && a !in programs && b !in before }
        for (number in listOf(false, true)) {
            val spots = free.values.groupBy { begins(it.part, it.file, it.sub, number) }
            val olds = left.groupBy { begins(it.part, it.file, it.sub, number) }
            each { r -> begins(r.part, r.file, r.sub, number)?.let { k ->
                spots[k]?.filter { same(r.file, it.file) }?.singleOrNull()?.takeIf { s -> s.free() && olds[k].orEmpty().count { same(it.file, s.file) } == 1 }
            } }
        }
        val lying = Lying(songs) { Triple(it.part, it.file, it.sub) }
        each { r -> lying.where(r.part, r.file, r.sub)?.takeIf { it.free() } }
        // (By its length alone only when one song had it and one has it.)
        fun key(seconds: Double) = Math.round(seconds * 100)
        val lengths = songs.groupBy { key(it.seconds) }
        val olds = left.groupBy { key(it.seconds) }
        each { r ->
            if (r.seconds <= 5 || numbered(r.file) || (-1..1).sumOf { d -> olds[key(r.seconds) + d].orEmpty().count { justAsLong(it.seconds, r.seconds) } } != 1) null
            else (-1..1).flatMap { d -> lengths[key(r.seconds) + d].orEmpty() }.filter { justAsLong(it.seconds, r.seconds) }.singleOrNull()?.takeIf { it.free() && !numbered(it.file) }
        }
        return moved
    }

    /** Games with favourites or songs of playlists that were left behind with their old place when the game was put right. */
    fun behind(): List<Soundtrack> = readableDatabase.rawQuery("""SELECT DISTINCT a.id FROM songs s JOIN albums a ON a.id = s.album
        WHERE s.gone = 1 AND s.cut_to = 0 AND a.state = 1 AND a.away = 0 AND (s.fav > 0 OR s.id IN (SELECT song FROM listed))""", null).all { getLong(0) }.mapNotNull { album(it) }

    /** The soundtracks whose games are not here at the moment, for good. */
    fun dropAway() = several { SoundGroups.stale(context); for (id in readableDatabase.rawQuery("SELECT id FROM albums WHERE away = 1", null).all { getLong(0) }) {
        writableDatabase.execSQL("DELETE FROM listed WHERE song IN (SELECT id FROM songs WHERE album = ?)", arrayOf<Any>(id))
        writableDatabase.delete("songs", "album = ?", arrayOf("$id")); writableDatabase.delete("albums", "id = ?", arrayOf("$id"))
    } }

    // ---- what the tracker keeps (SoundTracker) --------------------------------------------------------------------------

    /** What the soundtracks here are known by in the tracker. */
    fun keys(): Set<String> = readableDatabase.rawQuery("SELECT print, system, path FROM albums WHERE state = 1 AND away = 0", null).all { Soundtracks.keyOf(getString(0), getString(1), getString(2)) }.toSet()

    private fun Cursor.mark() = SongMark(Soundtracks.keyOf(getString(0), getString(1), getString(2)), getString(3), getString(4), getInt(5), getDouble(6), getDouble(7), getString(8), getDouble(9),
        if (isNull(10)) null else getString(10), if (isNull(11)) null else getInt(11), getInt(12) == 1, getLong(13), getInt(14), getLong(15))
    private val markColumns = "a.print, a.system, a.path, s.part, s.file, s.sub, s.cut_from, s.cut_to, s.title, s.seconds, s.name, s.kind, s.hidden, s.fav, s.plays, s.played"

    /** Every song something was done with, and (file "", sub -1) every hidden game. A game that is here twice: once. */
    fun marks(): List<SongMark> {
        val songs = readableDatabase.rawQuery("""SELECT $markColumns FROM songs s JOIN albums a ON a.id = s.album
            WHERE s.name IS NOT NULL OR s.kind IS NOT NULL OR s.fav > 0 OR s.hidden = 1 OR s.plays > 0 OR s.cut_to > 0""", null).all { mark() }
        val games = readableDatabase.rawQuery("SELECT print, system, path, title FROM albums WHERE hidden = 1 AND state = 1", null).all {
            SongMark(Soundtracks.keyOf(getString(0), getString(1), getString(2)), "", "", -1, 0.0, 0.0, getString(3), 0.0, null, null, true, 0, 0, 0) }
        return (songs + games).groupBy { it.place }.values.map { l -> l.maxByOrNull { (if (it.name != null) 4 else 0) + (if (it.kind != null) 2 else 0) + if (it.fav > 0) 1 else 0 }!! }
    }
    fun listMarks(): List<ListMark> = readableDatabase.rawQuery("""SELECT $markColumns, l.name, x.place FROM listed x JOIN lists l ON l.id = x.list JOIN songs s ON s.id = x.song
        JOIN albums a ON a.id = s.album""", null).all { ListMark(getString(16), getInt(17), mark()) }.distinctBy { it.list + "\n" + it.song.place }

    /** Is the song of this mark here at the moment? (Of a piece: the track it was cut from.) */
    fun here(m: SongMark): Boolean {
        val ids = readableDatabase.rawQuery("SELECT id, print, system, path FROM albums WHERE state = 1 AND (print = ? OR print = '')", arrayOf(m.key)).all { getLong(0) to Soundtracks.keyOf(getString(1), getString(2), getString(3)) }
            .filter { it.second == m.key }.map { it.first }
        if (m.file.isEmpty()) return ids.isNotEmpty()
        return ids.any { id -> readableDatabase.rawQuery("SELECT 1 FROM songs WHERE album = ? AND part = ? AND file = ? AND sub = ? AND cut_to = 0 AND gone = 0", arrayOf("$id", m.part, m.file, "${m.sub}")).use { it.moveToFirst() } }
    }

    /**
     * Gives the songs of [album] back what the tracker has of them: names, favourites, playlists... A song that lies
     * elsewhere in the game than it did, or is read another way now, is found by its title and length or by where it begins;
     * what was said of its old entry goes over to it. Returns the marks that have a new place now.
     */
    fun takeBack(album: Long, marks: List<SongMark>, lists: List<ListMark>, anyCopy: Boolean = false): List<SongMark> {
        val print = printOf(album)
        // Other copies of the same game that are here: what one of them has needn't be said of this one's song as well.
        // (Asked song by song: a playlist of this copy's songs was left behind with the old ones when its game was put right.)
        val copies = if (anyCopy || print.isEmpty()) "" else readableDatabase.rawQuery("SELECT id FROM albums WHERE print = ? AND id != ? AND state = 1 AND away = 0", arrayOf(print, "$album")).all { getLong(0) }.joinToString(",")
        fun there(part: String, file: String, sub: Int, from: Double, to: Double, has: String, vararg more: String) = copies.isNotEmpty() &&
            readableDatabase.rawQuery("""SELECT 1 FROM songs s WHERE s.album IN ($copies) AND s.part = ? AND s.file = ? AND s.sub = ? AND s.gone = 0
                AND ${if (to > 0) "s.cut_to > 0 AND ABS(s.cut_from - $from) < 0.05" else "s.cut_to = 0"} AND $has LIMIT 1""", arrayOf(part, file, "$sub", *more)).use { it.moveToFirst() }
        val marked = "(s.name IS NOT NULL OR s.kind IS NOT NULL OR s.fav > 0 OR s.hidden = 1 OR s.plays > 0)"
        val inList = "EXISTS (SELECT 1 FROM listed x JOIN lists l ON l.id = x.list WHERE x.song = s.id AND l.name = ?)"
        class Row(val id: Long, val part: String, val file: String, val sub: Int, val title: String, val seconds: Double, val gone: Boolean, val marked: Boolean)
        val rows = readableDatabase.rawQuery("""SELECT id, part, file, sub, title, seconds, gone, name IS NOT NULL OR kind IS NOT NULL OR fav > 0 OR hidden = 1 OR plays > 0 FROM songs
            WHERE album = ? AND cut_to = 0""", arrayOf("$album")).all { Row(getLong(0), getString(1), getString(2), getInt(3), getString(4), getDouble(5), getInt(6) == 1, getInt(7) == 1) }
        val places = rows.associateBy { "${it.part}\t${it.file}\t${it.sub}" }
        val titles = rows.filter { !it.gone }.groupBy { it.title }
        fun exact(m: SongMark) = places["${m.part}\t${m.file}\t${m.sub}"]
        val spots = listOf(false, true).map { number -> lazy { rows.filter { !it.gone }.groupBy { r -> spot(r.file, number)?.let { "${r.part}\t${program(r.file)}\t$it\t${r.sub}" } } } }
        val lying by lazy { Lying(rows.filter { !it.gone }) { Triple(it.part, it.file, it.sub) } }
        // (By its length alone only when no other song that lost its place is as long.)
        val lost by lazy { (marks + lists.map { it.song }).filter { it.to <= 0 && it.file.isNotEmpty() && exact(it)?.gone != false }.distinctBy { it.place }.map { it.seconds } }
        fun find(m: SongMark): Row? = exact(m)?.takeIf { !it.gone } ?: titles[m.title].orEmpty().filter { asLong(it.seconds, m.seconds) }.minByOrNull { kotlin.math.abs(it.seconds - m.seconds) }
            ?: listOf(false, true).firstNotNullOfOrNull { number -> spot(m.file, number)?.let { spots[if (number) 1 else 0].value["${m.part}\t${program(m.file)}\t$it\t${m.sub}"] }?.singleOrNull() }
            ?: lying.where(m.part, m.file, m.sub)
            ?: if (numbered(m.file) || lost.count { justAsLong(it, m.seconds) } > 1) null else rows.filter { !it.gone && it.seconds > 5 && justAsLong(it.seconds, m.seconds) }.singleOrNull()?.takeIf { !numbered(it.file) }
        val db = writableDatabase
        val moved = LinkedHashMap<String, SongMark>()
        db.beginTransaction()
        try {
            for (m in marks) {
                if (m.file.isEmpty()) { if (m.hidden && copies.isEmpty()) db.execSQL("UPDATE albums SET hidden = 1 WHERE id = ?", arrayOf<Any>(album)); continue }
                if (exact(m)?.gone != true && there(m.part, m.file, m.sub, m.from, m.to, marked)) continue
                val v = ContentValues().apply { put("name", m.name); put("kind", m.kind); put("hidden", if (m.hidden) 1 else 0); put("fav", m.fav); put("plays", m.plays); put("played", m.played) }
                if (m.to > 0) {
                    // A piece of a track: cut again where it was.
                    val whole = exact(m)?.takeIf { !it.gone } ?: continue
                    if (db.rawQuery("SELECT 1 FROM songs WHERE album = ? AND part = ? AND file = ? AND sub = ? AND cut_to > 0 AND ABS(cut_from - ?) < 0.05", arrayOf("$album", m.part, m.file, "${m.sub}", "${m.from}")).use { it.moveToFirst() }) {
                        // (Cut already, as kept music is: it gets the rest, when nothing was done with it here.)
                        db.update("songs", v, "album = ? AND part = ? AND file = ? AND sub = ? AND cut_to > 0 AND ABS(cut_from - CAST(? AS REAL)) < 0.05 AND fav = 0 AND hidden = 0 AND plays = 0", arrayOf("$album", m.part, m.file, "${m.sub}", "${m.from}"))
                        continue
                    }
                    db.execSQL("""INSERT OR IGNORE INTO songs(album, part, file, sub, title, music, seconds, loops, gain, number, artist, place, cut_from, cut_to)
                        SELECT album, part, file, sub, ?, music, ?, 0, gain, 0, artist, place, ?, ? FROM songs WHERE id = ?""", arrayOf<Any>(m.title, m.to - m.from, m.from, m.to, whole.id))
                    db.update("songs", v, "album = ? AND part = ? AND file = ? AND sub = ? AND cut_to > 0 AND ABS(cut_from - CAST(? AS REAL)) < 0.05", arrayOf("$album", m.part, m.file, "${m.sub}", "${m.from}"))
                    continue
                }
                val to = find(m) ?: continue
                if (!to.marked) db.update("songs", v, "id = ?", arrayOf("${to.id}"))
                val old = exact(m)
                if (old?.id == to.id) continue
                moved[m.place] = m
                if (old != null) {
                    db.execSQL("UPDATE OR IGNORE listed SET song = ? WHERE song = ?", arrayOf<Any>(to.id, old.id))
                    db.execSQL("DELETE FROM listed WHERE song = ?", arrayOf<Any>(old.id))
                    db.execSQL("DELETE FROM songs WHERE id = ?", arrayOf<Any>(old.id))
                }
            }
            for (l in lists) {
                val m = l.song
                // (This copy's own song, if it was in the list, always goes over to its new entry.)
                if (exact(m)?.gone != true && there(m.part, m.file, m.sub, m.from, m.to, inList, l.list)) continue
                val to = (if (m.to > 0) db.rawQuery("SELECT id FROM songs WHERE album = ? AND part = ? AND file = ? AND sub = ? AND cut_to > 0 AND ABS(cut_from - CAST(? AS REAL)) < 0.05", arrayOf("$album", m.part, m.file, "${m.sub}", "${m.from}"))
                    .use { if (it.moveToFirst()) it.getLong(0) else null } else find(m)?.id) ?: continue
                val list = db.rawQuery("SELECT id FROM lists WHERE name = ?", arrayOf(l.list)).use { if (it.moveToFirst()) it.getLong(0) else null }
                    ?: db.insertOrThrow("lists", null, ContentValues().apply { put("name", l.list); put("made", System.currentTimeMillis()) })
                db.execSQL("INSERT OR IGNORE INTO listed(list, song, place) VALUES(?, ?, ?)", arrayOf<Any>(list, to, l.at))
                // (Its old entry goes when it has nothing else to say.)
                val old = exact(m)?.takeIf { it.gone && it.id != to }
                if (old != null) { db.execSQL("DELETE FROM listed WHERE song = ?", arrayOf<Any>(old.id)); db.execSQL("DELETE FROM songs WHERE id = ? AND fav = 0", arrayOf<Any>(old.id)) }
                if (m.to <= 0 && exact(m)?.id != to) moved[m.place] = m
            }
            db.setTransactionSuccessful()
        } finally { db.endTransaction() }
        return moved.values.toList()
    }

    /** The game of the new entry [album] was here under another name or in another folder: that entry's songs are its songs. */
    fun adopt(album: Long, print: String) {
        val db = writableDatabase
        if (print.isEmpty() || db.rawQuery("SELECT 1 FROM songs WHERE album = ? LIMIT 1", arrayOf("$album")).use { it.moveToFirst() }) return
        val old = db.rawQuery("SELECT id, path FROM albums WHERE print = ? AND id != ? AND own = 1 AND state = 1", arrayOf(print, "$album")).all { getLong(0) to getString(1) }
            // (Its folder is there and it is not in it: on a card that is out nothing is known.)
            .firstOrNull { (_, path) -> File(path).let { !it.exists() && it.parentFile?.isDirectory == true } }?.first ?: return
        db.beginTransaction()
        try {
            db.execSQL("UPDATE songs SET album = ? WHERE album = ?", arrayOf<Any>(album, old))
            db.execSQL("UPDATE albums SET state = 1, hidden = (SELECT o.hidden FROM albums o WHERE o.id = ?), credit = (SELECT o.credit FROM albums o WHERE o.id = ?) WHERE id = ?", arrayOf<Any>(old, old, album))
            db.execSQL("DELETE FROM albums WHERE id = ?", arrayOf<Any>(old))
            db.setTransactionSuccessful()
        } finally { db.endTransaction() }
        val p = Soundtracks.prefs(context)
        p.getInt("speed_$old", 0).let { if (it > 0) p.edit().putInt("speed_$album", it).apply() }
    }

    /** The song was listened to. */
    fun heard(song: Long) { writableDatabase.execSQL("UPDATE songs SET plays = plays + 1, played = ? WHERE id = ?", arrayOf<Any>(System.currentTimeMillis(), song)) }
    fun forgetPlays() { writableDatabase.execSQL("UPDATE songs SET plays = 0, played = 0 WHERE plays > 0") }

    // ---- newer song lists in the database (SoundUpdates) ---------------------------------------------------------------------

    /** The song lists of the database these songs are of: "print:sign", one for each disc; 0: they were found here. */
    fun setSigns(album: Long, signs: String) { writableDatabase.execSQL("UPDATE albums SET signs = ?, newer = 0 WHERE id = ?", arrayOf<Any>(signs, album)) }
    fun setNewer(albums: List<Long>, on: Boolean) = several { for (id in albums) writableDatabase.execSQL("UPDATE albums SET newer = ? WHERE id = ?", arrayOf<Any>(if (on) 1 else 0, id)) }
    /** The games whose song list in the database is another one by now. */
    fun newer(): List<String> = readableDatabase.rawQuery("SELECT path FROM albums WHERE newer = 1 AND own = 1 AND away = 0", null).all { getString(0) }
    /** Games that could not be opened for want of a key. */
    fun locked(): List<String> = readableDatabase.rawQuery("SELECT path FROM albums WHERE state = 3 AND why = 'locked' AND own = 1 AND away = 0", null).all { getString(0) }
    class Signed(val id: Long, val system: String, val path: String, val print: String, val signs: String, val state: Int, val title: String, val release: Int)
    fun signed(): List<Signed> = readableDatabase.rawQuery("SELECT id, system, path, print, signs, state, title, release FROM albums WHERE own = 1 AND state > 0 AND print != '' ORDER BY system, print", null)
        .all { Signed(getLong(0), getString(1), getString(2), getString(3), getString(4), getInt(5), getString(6), getInt(7)) }
    /** A game's songs as the reader gave them, without what was done with them since. */
    fun asFound(album: Long): List<Song> = readableDatabase.rawQuery("""SELECT s.id, s.album, s.part, s.file, s.sub, s.title, s.music, s.seconds, s.loops, s.gain, s.number, s.artist, 0, 0, 0, 0, 0, 0, s.sect
        FROM songs s WHERE s.album = ? AND s.gone = 0 AND s.cut_to = 0 ORDER BY s.place""", arrayOf("$album")).all { song() }

    fun remove(album: Long) {
        // (Names, favourites and playlists stay in the tracker, for the day the game is back.)
        runCatching { SoundTracker.remember(context) }
        val db = writableDatabase
        SoundGroups.stale(context)
        db.execSQL("DELETE FROM listed WHERE song IN (SELECT id FROM songs WHERE album = ?)", arrayOf<Any>(album))
        db.delete("songs", "album = ?", arrayOf("$album"))
        db.delete("albums", "id = ?", arrayOf("$album"))
    }

    // ---- songs ------------------------------------------------------------------------------------------------------

    /** What a song is called: its own name here, the real one the music database knows (unless that is off), the one in the game. */
    private val nameSql get() = if (Soundtracks.prefs(context).getBoolean("db_names", true)) "COALESCE(s.name, s.known, s.title)" else "COALESCE(s.name, s.title)"
    private val songColumns get() = """s.id, s.album, s.part, s.file, s.sub, $nameSql, COALESCE(s.kind, s.music), s.seconds, s.loops,
        s.gain, s.number, s.artist, s.fav, s.hidden, s.name IS NOT NULL, s.cut_from, s.cut_to, s.plays, s.sect"""

    private fun Cursor.song() = Song(getLong(0), getLong(1), getString(2), getString(3), getInt(4), getString(5), getInt(6) != SOUND, getDouble(7),
        getInt(8) == 1, getFloat(9), getInt(10), getString(11), getLong(12) > 0, getInt(13) == 1, getInt(14) == 1, getDouble(15), getDouble(16), getInt(6) == JINGLE, getInt(17), getString(18).orEmpty())

    fun songs(album: Long): List<Song> = readableDatabase.rawQuery(
        "SELECT $songColumns FROM songs s WHERE s.album = ? AND s.gone = 0 ORDER BY s.place, s.cut_from", arrayOf("$album")).all { song() }
    /** Those of them that no earlier copy of the game has. */
    fun ownSongs(album: Long): List<Song> = readableDatabase.rawQuery(
        "SELECT $songColumns FROM songs s WHERE s.album = ? AND s.gone = 0 AND s.same = 0 ORDER BY s.place, s.cut_from", arrayOf("$album")).all { song() }
    fun song(id: Long): Song? = readableDatabase.rawQuery("SELECT $songColumns FROM songs s WHERE s.id = ?", arrayOf("$id")).all { song() }.firstOrNull()
    fun songs(ids: List<Long>): List<Song> = ids.chunked(400).flatMap { part ->
        readableDatabase.rawQuery("SELECT $songColumns FROM songs s WHERE s.id IN (${part.joinToString(",")})", null).all { song() }
    }.associateBy { it.id }.let { m -> ids.mapNotNull { m[it] } }
    /** How a list of songs is put in order: newest first, by name, or by game (then as on the soundtrack). */
    private fun order(sort: Int, newest: String) = when (sort) {
        SORT_NAME -> "$nameSql COLLATE NOCASE"
        SORT_GAME -> "a.title COLLATE NOCASE, s.album, s.place, s.cut_from"
        SORT_PLAYED -> "s.plays DESC, s.played DESC, $nameSql COLLATE NOCASE"
        else -> newest
    }
    /** Newest favourite first, unless [sort] says otherwise. */
    fun favorites(sort: Int = SORT_NEW): List<Song> = readableDatabase.rawQuery(
        "SELECT $songColumns FROM songs s JOIN albums a ON a.id = s.album WHERE s.fav > 0 ORDER BY ${order(sort, "s.fav DESC")}", null).all { song() }
    /** Every piece of music that isn't hidden: the newest added first, unless [sort] says otherwise. */
    fun tracks(sort: Int = SORT_NEW, hidden: Boolean = false): List<Song> = readableDatabase.rawQuery("""SELECT $songColumns FROM songs s JOIN albums a ON a.id = s.album
        WHERE s.gone = 0 AND s.same = 0 AND $official AND ((s.hidden = 0 AND a.hidden = 0) OR ${if (hidden) 1 else 0} = 1) AND a.state = 1 AND COALESCE(s.kind, s.music) = 1 ORDER BY ${order(sort, "s.album DESC, s.place, s.cut_from")}""", null).all { song() }
    /** The music of [albums] (with what other copies of their games add) that isn't hidden, soundtrack after soundtrack. */
    fun musicOf(albums: List<Long>, jingles: Boolean = false): List<Song> = albums.chunked(400).flatMap { part ->
        readableDatabase.rawQuery("""SELECT $songColumns FROM songs s JOIN albums a ON a.id = s.album
            WHERE (a.id IN (${part.joinToString(",")}) OR (a.lead IN (${part.joinToString(",")}) AND $official)) AND s.gone = 0 AND s.hidden = 0
            AND (s.same = 0 OR a.id IN (${part.joinToString(",")}) AND a.lead NOT IN (${part.joinToString(",")}) AND a.lead != 0)
            AND COALESCE(s.kind, s.music) IN (1${if (jingles) ", 2" else ""}) ORDER BY CASE WHEN a.lead = 0 THEN a.id ELSE a.lead END, a.nth, s.place, s.cut_from""", null).all { song() }
    }
    fun setHidden(id: Long, on: Boolean) = set(id, "hidden", if (on) 1L else 0L)
    fun allMusic(): List<Long> = readableDatabase.rawQuery(
        "SELECT s.id FROM songs s JOIN albums a ON a.id = s.album WHERE s.gone = 0 AND s.hidden = 0 AND a.hidden = 0 AND s.same = 0 AND $official AND COALESCE(s.kind, s.music) = 1 AND s.seconds >= 20", null).all { getLong(0) }

    // ---- pieces of a track --------------------------------------------------------------------------------------------

    /** The whole track [s] is, or is a piece of. */
    fun wholeOf(s: Song): Song? = readableDatabase.rawQuery("SELECT $songColumns FROM songs s WHERE s.album = ? AND s.part = ? AND s.file = ? AND s.sub = ? AND s.cut_to = 0",
        arrayOf("${s.album}", s.part, s.file, "${s.sub}")).all { song() }.firstOrNull()
    /** The pieces the track of [s] was cut into, in order. */
    fun piecesOf(s: Song): List<Song> = readableDatabase.rawQuery("""SELECT $songColumns FROM songs s WHERE s.album = ? AND s.part = ? AND s.file = ? AND s.sub = ?
        AND s.cut_to > 0 ORDER BY s.cut_from""", arrayOf("${s.album}", s.part, s.file, "${s.sub}")).all { song() }

    /**
     * Cuts the track of [song] into [pieces] (from, to in seconds, and whether it is music). The pieces take the track's
     * place in every list; the track itself is hidden and stays as it is, so Join brings it back. Earlier pieces go,
     * but one that starts and ends where a new one does is kept (with its name, favourite and playlists).
     */
    fun split(song: Song, pieces: List<Triple<Double, Double, Boolean>>) {
        val whole = wholeOf(song) ?: return
        val db = writableDatabase
        db.beginTransaction()
        try {
            val place = db.rawQuery("SELECT place FROM songs WHERE id = ?", arrayOf("${whole.id}")).use { if (it.moveToFirst()) it.getInt(0) else 0 }
            val old = piecesOf(whole)
            // Joined: a piece that was a favourite or in a playlist hands that on to the whole track.
            if (pieces.isEmpty()) for (o in old) {
                db.execSQL("UPDATE songs SET fav = MAX(fav, (SELECT fav FROM songs WHERE id = ?)) WHERE id = ?", arrayOf<Any>(o.id, whole.id))
                db.execSQL("INSERT OR IGNORE INTO listed(list, song, place) SELECT list, ?, place FROM listed WHERE song = ?", arrayOf<Any>(whole.id, o.id))
            }
            val kept = HashSet<Long>()
            pieces.sortedBy { it.first }.forEachIndexed { i, (from, to, music) ->
                val title = "${whole.title} (${i + 1})"
                val same = old.firstOrNull { kotlin.math.abs(it.from - from) < 0.05 && kotlin.math.abs(it.to - to) < 0.05 }
                if (same != null) {
                    kept += same.id
                    db.update("songs", ContentValues().apply { put("title", title) }, "id = ?", arrayOf("${same.id}"))
                } else db.insert("songs", null, ContentValues().apply {
                    put("album", whole.album); put("part", whole.part); put("file", whole.file); put("sub", whole.sub); put("title", title)
                    put("music", if (music) 1 else 0); put("seconds", to - from); put("loops", 0); put("gain", whole.gain); put("number", 0)
                    put("artist", whole.artist); put("place", place); put("cut_from", from); put("cut_to", to); put("sect", whole.sect)
                })
            }
            for (o in old) if (o.id !in kept) { db.delete("listed", "song = ?", arrayOf("${o.id}")); db.delete("songs", "id = ?", arrayOf("${o.id}")) }
            db.update("songs", ContentValues().apply { put("hidden", if (pieces.isEmpty()) 0 else 1) }, "id = ?", arrayOf("${whole.id}"))
            db.setTransactionSuccessful()
        } finally { db.endTransaction() }
    }

    /** One piece (or a whole track) cut in two, [at] seconds into it. */
    fun cutAt(song: Song, at: Double) {
        if (at < 1.0 || at > song.seconds - 1.0) return
        val whole = wholeOf(song) ?: return
        val now = piecesOf(whole).map { Triple(it.from, it.to, it.music) }.ifEmpty { listOf(Triple(0.0, whole.seconds, whole.music)) }
        val from = if (song.cut) song.from else 0.0
        val to = if (song.cut) song.to else whole.seconds
        split(whole, now.flatMap { p -> if (kotlin.math.abs(p.first - from) < 0.05 && kotlin.math.abs(p.second - to) < 0.05)
            listOf(Triple(from, from + at, p.third), Triple(from + at, to, p.third)) else listOf(p) })
    }

    /** The track of [song] in one piece again. */
    fun join(song: Song) = split(song, emptyList())

    fun speed(album: Long): Int = Soundtracks.prefs(context).getInt("speed_$album", 0)
    /** Songs that run faster are shorter: [by] says how many times as long each is now (null: as it was). */
    fun respeed(album: Long, by: (Song) -> Double?) {
        val db = writableDatabase
        db.beginTransaction()
        try {
            for (s in readableDatabase.rawQuery("SELECT $songColumns FROM songs s WHERE s.album = ?", arrayOf("$album")).all { song() }) {
                val f = by(s) ?: continue
                db.execSQL("UPDATE songs SET seconds = seconds * ?, cut_from = cut_from * ?, cut_to = cut_to * ? WHERE id = ?", arrayOf<Any>(f, f, f, s.id))
            }
            db.setTransactionSuccessful()
        } finally { db.endTransaction() }
    }

    fun setFavorite(id: Long, on: Boolean) = set(id, "fav", if (on) System.currentTimeMillis() else 0L)
    /** A name of one's own; empty goes back to the one found. */
    fun rename(id: Long, name: String?) { writableDatabase.update("songs", ContentValues().apply { put("name", name?.trim()?.ifEmpty { null }) }, "id = ?", arrayOf("$id")) }
    /** Music that was sorted under sounds, or the other way round. */
    /** What the game of a soundtrack is known by in the music database. */
    fun setPrint(album: Long, print: String) { writableDatabase.update("albums", ContentValues().apply { put("print", print) }, "id = ?", arrayOf("$album")) }

    /** Puts in the real names the music database knows for a game's songs: [lines] of seconds, the reader's name, the real one. */
    fun learn(album: Long, lines: String?) {
        val names = lines.orEmpty().lines().mapNotNull { l -> l.split('\t').takeIf { it.size >= 3 }?.let { Triple(it[0].toDoubleOrNull() ?: 0.0, it[1], it[2]) } }
        val songs = readableDatabase.rawQuery("SELECT id, title, seconds, known FROM songs WHERE album = ? AND cut_to = 0", arrayOf("$album"))
            .use { c -> buildList { while (c.moveToNext()) add(listOf(c.getLong(0), c.getString(1), c.getDouble(2), c.getString(3))) } }
        val db = writableDatabase
        db.beginTransaction()
        try {
            for ((id, title, seconds, had) in songs) {
                val real = names.filter { it.second == title && asLong(it.first, seconds as Double) }.minByOrNull { kotlin.math.abs(it.first - seconds as Double) }?.third
                if (real != had) db.update("songs", ContentValues().apply { put("known", real) }, "id = ?", arrayOf("$id"))
            }
            db.setTransactionSuccessful()
        } finally { db.endTransaction() }
    }
    fun printOf(album: Long): String = readableDatabase.rawQuery("SELECT print FROM albums WHERE id = ?", arrayOf("$album")).use { if (it.moveToFirst()) it.getString(0) else "" }
    /** The games' own soundtracks with what the database knows them by. */
    fun prints(): List<Pair<Long, String>> = readableDatabase.rawQuery("SELECT id, print FROM albums WHERE own = 1 AND state = 1 AND print != ''", null).all { getLong(0) to getString(1) }

    /** Songs of games' own music moved between music and sounds here, as lines of the music database (see solutions.h). */
    fun moves(name: (Soundtrack) -> String): List<String> {
        fun clean(s: String) = s.map { if (it.isISOControl()) ' ' else it }.joinToString("").trim().take(300)
        val prints = readableDatabase.rawQuery("SELECT id, print FROM albums", null).use { c -> buildMap { while (c.moveToNext()) put(c.getLong(0), c.getString(1)) } }
        val albums = albums().associateBy { it.id }
        return readableDatabase.rawQuery("""SELECT s.album, s.kind, s.seconds, s.title, s.file, s.sub FROM songs s JOIN albums a ON a.id = s.album
            WHERE a.own = 1 AND s.kind IS NOT NULL AND s.kind != s.music AND s.gone = 0 AND s.cut_to = 0 ORDER BY s.album, s.place""", null).all {
            val a = albums[getLong(0)]
            if (a == null) "" else listOf("@move", prints[a.id].orEmpty(), a.system, clean(name(a)), when (getInt(1)) { MUSIC -> "m"; JINGLE -> "j"; else -> "s" },
                "%.1f".format(java.util.Locale.US, getDouble(2)), clean(getString(3)), clean(getString(4)), "${getInt(5)}").joinToString("\t")
        }.filter { it.isNotEmpty() }
    }

    /** To another tab: [MUSIC], [JINGLE] or [SOUND]. */
    fun setKind(id: Long, kind: Int) = set(id, "kind", kind.toLong())
    fun setKinds(songs: List<Song>, kind: Int) = several { songs.forEach { setKind(it.id, kind) } }
    fun setHidden(songs: List<Song>, on: Boolean) = several { songs.forEach { setHidden(it.id, on) } }
    /** The folder [from] is at [to] now: what lies in it goes by its new place, with all that was said of it. */
    fun moveFolder(from: String, to: String) = several {
        for ((id, path) in readableDatabase.rawQuery("SELECT id, path FROM albums", null).all { getLong(0) to getString(1) }) {
            if (!path.startsWith("$from/")) continue
            val now = to + path.removePrefix(from)
            if (File(now).exists()) writableDatabase.execSQL("UPDATE OR IGNORE albums SET path = ? WHERE id = ?", arrayOf<Any>(now, id))
        }
    }
    fun setAlbumsHidden(ids: kotlin.collections.Collection<Long>, on: Boolean) = several {
        for (id in ids) writableDatabase.update("albums", ContentValues().apply { put("hidden", if (on) 1 else 0) }, "id = ?", arrayOf("$id"))
        SoundGroups.stale(context)
    }
    private fun several(work: () -> Unit) {
        val db = writableDatabase
        db.beginTransaction()
        try { work(); db.setTransactionSuccessful() } finally { db.endTransaction() }
    }
    private fun set(id: Long, column: String, value: Long) {
        writableDatabase.update("songs", ContentValues().apply { put(column, value) }, "id = ?", arrayOf("$id"))
    }

    // ---- playlists --------------------------------------------------------------------------------------------------

    fun lists(): List<SongList> = readableDatabase.rawQuery("""SELECT l.id, l.name, COUNT(s.id), COALESCE(SUM(s.seconds), 0) FROM lists l
        LEFT JOIN listed x ON x.list = l.id LEFT JOIN songs s ON s.id = x.song GROUP BY l.id ORDER BY l.name COLLATE NOCASE""", null)
        .all { SongList(getLong(0), getString(1), getInt(2), getDouble(3)) }
    /** A playlist's songs: as they were added ([sort] left out), or the last added first, by name, or by game. */
    fun listSongs(list: Long, sort: Int = -1): List<Song> = readableDatabase.rawQuery(
        "SELECT $songColumns FROM listed x JOIN songs s ON s.id = x.song JOIN albums a ON a.id = s.album WHERE x.list = ? ORDER BY " +
            (if (sort < 0) "x.place" else order(sort, "x.place DESC")), arrayOf("$list")).all { song() }
    fun createList(name: String): Long = writableDatabase.insertOrThrow("lists", null, ContentValues().apply {
        put("name", name.trim()); put("made", System.currentTimeMillis()) })
    fun renameList(id: Long, name: String) {
        lists().firstOrNull { it.id == id }?.let { l -> runCatching { SoundTracker.renamed(context, l.name, name.trim()) } }
        writableDatabase.update("lists", ContentValues().apply { put("name", name.trim()) }, "id = ?", arrayOf("$id")) }
    fun deleteList(id: Long) { writableDatabase.delete("listed", "list = ?", arrayOf("$id")); writableDatabase.delete("lists", "id = ?", arrayOf("$id")) }

    /** Adds [songs] at the end (those already in it stay where they are); how many are new. */
    fun addToList(list: Long, songs: List<Long>): Int {
        val db = writableDatabase
        var place = db.rawQuery("SELECT COALESCE(MAX(place), -1) FROM listed WHERE list = ?", arrayOf("$list")).use { it.moveToFirst(); it.getInt(0) }
        var added = 0
        db.beginTransaction()
        try {
            for (s in songs) if (db.insertWithOnConflict("listed", null, ContentValues().apply { put("list", list); put("song", s); put("place", place + 1) },
                    SQLiteDatabase.CONFLICT_IGNORE) >= 0) { place++; added++ }
            db.setTransactionSuccessful()
        } finally { db.endTransaction() }
        return added
    }
    fun removeFromList(list: Long, song: Long) { writableDatabase.delete("listed", "list = ? AND song = ?", arrayOf("$list", "$song")) }
    fun orderList(list: Long, songs: List<Long>) {
        val db = writableDatabase
        db.beginTransaction()
        try {
            songs.forEachIndexed { i, s -> db.update("listed", ContentValues().apply { put("place", i) }, "list = ? AND song = ?", arrayOf("$list", "$s")) }
            db.setTransactionSuccessful()
        } finally { db.endTransaction() }
    }

    // ---- backup -----------------------------------------------------------------------------------------------------

    private fun Song.json(a: Soundtrack) = JSONObject().put("s", a.system).put("g", File(a.path).name).put("own", a.own).put("a", a.title)
        .put("p", part).put("f", file).put("n", sub).put("t", title).put("m", music).put("j", jingle).put("sec", seconds).put("l", loops).put("gain", gain.toDouble())
        .put("by", artist).put("no", number)

    /** Favourites, playlists, own names and songs moved between music and sounds, so a backup brings them back. */
    fun export(): JSONObject {
        val albums = albums().associateBy { it.id }
        // (Pieces cut out of a track are not in the backup: it knows whole tracks only.)
        fun rows(list: List<Song>) = JSONArray().apply { for (s in list) if (!s.cut) albums[s.album]?.let { put(s.json(it)) } }
        return JSONObject().put("favourites", rows(favorites()))
            .put("lists", JSONArray().apply { for (l in lists()) put(JSONObject().put("name", l.name).put("songs", rows(listSongs(l.id)))) })
            .put("names", rows(readableDatabase.rawQuery("SELECT $songColumns FROM songs s WHERE s.name IS NOT NULL", null).all { song() }))
            .put("kinds", rows(readableDatabase.rawQuery("SELECT $songColumns FROM songs s WHERE s.kind IS NOT NULL", null).all { song() }))
            // (A track that was cut is hidden because of its pieces, which are not in here: without them it has to be seen.)
            .put("hidden", rows(readableDatabase.rawQuery("""SELECT $songColumns FROM songs s WHERE s.hidden = 1 AND NOT EXISTS (SELECT 1 FROM songs p WHERE p.album = s.album
                AND p.part = s.part AND p.file = s.file AND p.sub = s.sub AND p.cut_to > 0)""", null).all { song() }))
    }

    /**
     * Adds what [from] holds and isn't here yet. [pathOf]: where a game (its console and file name; own: its own music, not
     * a ready-made soundtrack) lies now, or where it would lie: the songs wait there until the game is found.
     */
    fun import(from: JSONObject, pathOf: (String, String, Boolean) -> String?) {
        fun kindIn(o: JSONObject) = if (!o.optBoolean("m")) SOUND else if (o.optBoolean("j")) JINGLE else MUSIC
        fun each(a: JSONArray?, use: (JSONObject) -> Unit) { if (a != null) for (i in 0 until a.length()) a.optJSONObject(i)?.let(use) }
        val known = albums().associateBy { it.system + "\t" + File(it.path).name }.toMutableMap()
        fun idOf(o: JSONObject): Long? {
            val system = o.optString("s"); val name = o.optString("g")
            val album = known[system + "\t" + name]?.id ?: run {
                val path = pathOf(system, name, o.optBoolean("own")) ?: return null
                ensure(system, if (o.optBoolean("own")) path else "", o.optBoolean("own"), path, o.optString("a")).also { id -> album(id)?.let { known[system + "\t" + name] = it } }
            }
            val key = arrayOf("$album", o.optString("p"), o.optString("f"), "${o.optInt("n")}")
            writableDatabase.rawQuery("SELECT id FROM songs WHERE album = ? AND part = ? AND file = ? AND sub = ? AND cut_to = 0", key).use { if (it.moveToFirst()) return it.getLong(0) }
            return writableDatabase.insert("songs", null, ContentValues().apply {
                put("album", album); put("part", key[1]); put("file", key[2]); put("sub", o.optInt("n")); put("title", o.optString("t"))
                put("music", kindIn(o)); put("seconds", o.optDouble("sec", 0.0)); put("loops", if (o.optBoolean("l")) 1 else 0)
                put("gain", o.optDouble("gain", 1.0)); put("number", o.optInt("no")); put("artist", o.optString("by")); put("place", o.optInt("no"))
            })
        }
        var at = System.currentTimeMillis()
        each(from.optJSONArray("favourites")) { o -> idOf(o)?.let { id -> if (song(id)?.favorite == false) set(id, "fav", at--) } }
        each(from.optJSONArray("lists")) { l ->
            val name = l.optString("name").ifBlank { return@each }
            val list = lists().firstOrNull { it.name == name }?.id ?: createList(name)
            val ids = ArrayList<Long>()
            each(l.optJSONArray("songs")) { o -> idOf(o)?.let { ids += it } }
            addToList(list, ids)
        }
        each(from.optJSONArray("names")) { o -> idOf(o)?.let { rename(it, o.optString("t")) } }
        each(from.optJSONArray("kinds")) { o -> idOf(o)?.let { setKind(it, kindIn(o)) } }
        each(from.optJSONArray("hidden")) { o -> idOf(o)?.let { setHidden(it, true) } }
    }
}

/**
 * The music of the games: looks for it inside the games' own files, and in the Soundtracks folder (a folder, zip
 * or music file for each game); the Soundtracks pages, the player and the saver all read it here.
 */
object Soundtracks {
    /** Consoles whose games can hold music this app reads. The older ones make theirs as they run: those take a ready-made soundtrack. */
    val OWN = setOf("gb", "gbc", "gba", "nes", "snes", "n64", "n64dd", "nds", "n3ds", "gc", "wii", "wiiu", "switch", "psx", "ps2", "ps3", "psp", "psvita", "xbox", "xbox360",
        "segacd", "saturn", "dreamcast", "pcecd", "neocd", "3do", "cdi", "cd32", "cdtv", "genesis", "32x", "sms", "gg", "sg1000", "fds", "vb",
        "pce", "sgx", "neogeo", "arcade", "msx", "coleco", "ws", "wsc", "ngp", "ngpc", "pico8", "dos", "c64", "amiga", "a2600", "a5200", "a7800", "lynx", "jaguar", "atari800", "atarist", "vic20", "arduboy")
    /** A game of one of these, in a file the reader opens (a DOS game: its files in a zip, not a disc or a program; a Commodore 64 one: a cassette, a cartridge or a disk; a Jaguar one: a cartridge with its head; an Amiga one: disks or an archive; an Atari ST one: disks; a VIC-20 one: the parts of a cartridge). */
    fun reads(system: String, path: String) = system in OWN && path.substringAfterLast('.').lowercase().let { if (system == "dos") it == "zip" || it == "dosz" else if (system == "amiga") it == "adf" || it == "adz" || it == "ipf" || it == "lha" || it == "zip" else if (system == "jaguar") it == "j64" || it == "jag" || it == "abs" || it == "cof" || it == "zip" else if (system == "atarist") it == "st" || it == "msa" || it == "ipf" || it == "zip" else if (system == "vic20") it in VIC_PARTS || it == "bin" || it == "zip" else system != "c64" || it == "tap" || it == "crt" || it == "nib" || it == "g64" || it == "d64" || it == "zip" }
    /** Of these, games with a set from the web keep that (its songs have their names) until they are looked through again by hand. */
    private val SETS = setOf("gb", "gbc", "nes", "fds", "snes", "n64", "genesis", "32x", "sms", "gg", "sg1000", "pce", "sgx", "neogeo", "arcade", "msx", "coleco", "ws", "wsc", "ngp", "ngpc", "c64", "a2600", "a5200", "a7800", "lynx", "atari800", "atarist", "vic20")
    /** Ready-made music the reader plays: whole music files, and the old consoles' own music. */
    private val SONGS = setOf("mp3", "flac", "m4a", "aac", "ogg", "opus", "wav", "wma", "ape", "wv", "mka",
        "nsf", "nsfe", "spc", "gbs", "hes", "kss", "sap", "ay", "vgm", "vgz", "s98", "dro", "gym", "usf", "miniusf", "psf", "minipsf")
    /** One file, many songs. */
    private val WHOLE = setOf("nsf", "nsfe", "gbs", "hes", "kss", "sap", "ay")
    private val PACKED = setOf("zip")

    @Volatile private var opened: SoundtrackDb? = null
    fun db(context: Context): SoundtrackDb = opened ?: synchronized(this) { opened ?: SoundtrackDb(context.applicationContext).also { opened = it; SoundTracker.begin(context) } }

    /** What a soundtrack is known by in the tracker: the print of its game, or its console and file name. */
    fun keyOf(print: String, system: String, path: String) = print.ifEmpty { "=$system/${File(path).name}" }

    /**
     * The real song names the music database brings, put to the songs that are there already: once for each version of the
     * app and of the database (a scan does it for its own game).
     */
    fun learnNames(context: Context) {
        val app = context.applicationContext
        val built = runCatching { app.packageManager.getPackageInfo(app.packageName, 0).lastUpdateTime }.getOrDefault(0L)
        kotlin.concurrent.thread(name = "song names") {
            runCatching {
                SoundUpdates.check(app)
                val base = SoundBase.info(app).version
                if (prefs(app).getLong("names_learnt", 0L) == built && prefs(app).getInt("names_base", 0) == base) return@runCatching
                val db = db(app)
                for ((album, print) in db.prints()) MusicNative.knownNames(print)?.let { db.learn(album, String(it)) }
                prefs(app).edit().putLong("names_learnt", built).putInt("names_base", base).apply()
                SoundGroups.stale(app)  // (the copy whose songs have names stands first)
                changed()
            }.onFailure { android.util.Log.w("Soundtracks", "song names: $it") }
        }
    }

    /** Goes up when soundtracks, favourites or playlists change. */
    val version = MutableStateFlow(0)
    fun changed() { version.value++; SoundTracker.soon() }
    /**
     * The library's games ([system]'s, or every console's) that have no music in Soundtracks, by name, each with the
     * reason in a few words: for the list at the foot of a console's page.
     */
    fun without(context: Context, games: List<Game>, system: String? = null): List<Pair<Game, String>> {
        val albums = SoundLists.albums(context).filter { it.game.isNotEmpty() && (system == null || it.system == system) }.groupBy { it.game }
        return games.filter { (system == null || it.system == system) && !it.missing }.mapNotNull { g ->
            val mine = albums[g.path].orEmpty()
            if (mine.any { it.state == 1 && it.tunes + it.sounds > 0 }) return@mapNotNull null
            g to when {
                mine.any { it.state == 3 && it.why == "slow" } -> tr("Took too long to look through")
                mine.any { it.state == 3 } -> tr("Could not be read")
                mine.any { it.state == 2 || it.state == 1 } -> tr("No music found")
                else -> tr("Not looked through yet")
            }
        }.sortedBy { it.first.displayTitle.lowercase() }
    }

    /** The same while many games go by: the pages read everything again at most every few seconds. */
    fun changedSoon() { val now = android.os.SystemClock.elapsedRealtime(); if (now - bumped > 2500) { bumped = now; version.value++ } }
    @Volatile private var bumped = 0L

    /** The soundtracks played last, newest first (for the home screen). */
    fun recent(context: Context): List<Long> = prefs(context).getString("recent", "").orEmpty().split(',').mapNotNull { it.toLongOrNull() }
    fun played(context: Context, album: Long) {
        val l = recent(context)
        if (l.firstOrNull() != album) prefs(context).edit().putString("recent", (listOf(album) + l.filter { it != album }).take(12).joinToString(",")).apply()
    }

    fun prefs(context: Context) = context.getSharedPreferences("soundtracks", Context.MODE_PRIVATE)
    /** The settings that go along to another phone. (Folders, what plays, and what this phone found out by itself stay here.) */
    val TRAVEL = setOf("even", "db_names", "hide_hacks", "rest_when_warm", "scan_on_charger", "cover_square", "names_first", "resume_after_game", "web_follow", "web_to_music", "export_kinds")

    /** The folder for ready-made soundtracks. */
    fun folder(context: Context): File = prefs(context).getString("folder", null)?.let(::File) ?: File(Prefs(context).dataDir, "soundtracks")
    fun setFolder(context: Context, path: String?) { prefs(context).edit().apply { if (path == null) remove("folder") else putString("folder", path) }.apply() }

    // ---- reading ----------------------------------------------------------------------------------------------------

    private var ready = false
    private var wiiTried = false
    private var harmonixTried = false

    /** The reader's working folder and, for the consoles that need them, the user's own keys. */
    private fun prepare(context: Context, system: String) = synchronized(this) {
        if (!ready) {
            MusicNative.setup(File(context.cacheDir, "soundtracks").apply { mkdirs() }.path)
            SoundBase.info(context)
            ready = true
        }
        if (system == "switch") Keys.switch(context).takeIf { it.isFile }?.let { MusicNative.switchKeys(it.path) }
        if (system == "fds" || system == "gba") Keys.famicomDisk(context).takeIf { it.isFile }?.let { MusicNative.fdsBios(it.path) }
        if (system == "coleco") Keys.coleco(context).takeIf { it.isFile }?.let { MusicNative.fdsBios(it.path) }
        if (system == "a5200") Keys.atari5200(context).takeIf { it.isFile }?.let { MusicNative.fdsBios(it.path) }
        if (system == "atarist") Keys.atariSt(context).takeIf { it.isFile }?.let { MusicNative.fdsBios(it.path) }
        if (system == "amiga") Keys.amiga(context).takeIf { it.isFile }?.let { MusicNative.fdsBios(it.path) }
        if (system == "vic20") VIC_FILES.forEach { name -> Keys.vic20(context, name).takeIf { it.isFile }?.let { MusicNative.fdsBios(it.path) } }
        if (system == "atari800") ATARI_FILES.forEach { name -> Keys.atariComputer(context, name).takeIf { it.isFile }?.let { MusicNative.fdsBios(it.path) } }
        if (system == "c64") (C64_FILES + C64_DRIVE).forEach { name -> Keys.c64(context, name).takeIf { it.isFile }?.let { MusicNative.fdsBios(it.path) } }
        if (!harmonixTried) {
            harmonixTried = true
            Keys.harmonix(context).takeIf { it.isFile }?.let { MusicNative.harmonixKeys(it.path) }
        }
        if ((system == "wii" || system == "wiiu") && !wiiTried) {
            wiiTried = Keys.loadWii(context)
        }
    }

    /**
     * What [system]'s games can't be played without and isn't here: a file from the user's own console. (Their songs may be
     * listed all the same: the music database knows them.) [file]: the song's own, for what only some games need.
     */
    fun lacks(context: Context, system: String, file: String? = null): String? = when (system) {
        "amiga" -> AMIGA_KICK.takeIf { file?.startsWith("rom.adf/") == true && !Keys.amiga(context).isFile }
        "switch" -> "prod.keys".takeIf { !Keys.switch(context).isFile }
        "fds" -> "disksys.rom".takeIf { !Keys.famicomDisk(context).isFile }
        "gba" -> "disksys.rom".takeIf { file?.contains(".fds/") == true && !Keys.famicomDisk(context).isFile }
        "coleco" -> "colecovision.rom".takeIf { !Keys.coleco(context).isFile }
        "a5200" -> "5200.rom".takeIf { !Keys.atari5200(context).isFile }
        "atari800" -> "ATARIXL.ROM".takeIf { !Keys.atariComputer(context, it).isFile }
        "atarist" -> "tos.img".takeIf { !Keys.atariSt(context).isFile }
        "vic20" -> VIC_FILES.firstOrNull { !Keys.vic20(context, it).isFile }
        "c64" -> C64_FILES.firstOrNull { !Keys.c64(context, it).isFile }
        else -> null
    }?.let { tr("Needs {1} from your own console: Settings, Keys", it) }

    /** What the Commodore 64 itself brings: its games are loaded with them. */
    private val VIC_PARTS = setOf("20", "30", "40", "50", "60", "70", "80", "a0", "b0")
    private val VIC_FILES = listOf("vic20-kernal.bin", "vic20-basic.bin")
    private val C64_FILES = listOf("c64-kernal.bin", "c64-basic.bin")
    /** The Amiga 500's own program (Kickstart 1.3): only the games it has to play itself need it. */
    private const val AMIGA_KICK = "kick34005.A500"
    /** The disk drive's own program: only disks need it. */
    private const val C64_DRIVE = "drive-1541.bin"
    /** The Atari 8-bit computers' own programs: the 800XL's, and the 800's for the few games that need the older one. */
    private val ATARI_FILES = listOf("ATARIXL.ROM", "ATARIOSB.ROM")

    /** The key files as they are now: when that changes, games that were locked are worth another look. */
    fun keySign(context: Context): String = listOf(Keys.switch(context), Keys.wii(context), Keys.harmonix(context), Keys.coleco(context), Keys.famicomDisk(context), Keys.c64(context, "c64-kernal.bin"), Keys.atari5200(context), Keys.atariComputer(context, "ATARIXL.ROM"), Keys.atariSt(context), Keys.vic20(context, "vic20-kernal.bin")).joinToString(" ") { "${it.length()}-${it.lastModified()}" }

    /** The key file for the games of [system] is another than at the last whole scan. */
    fun keysNew(context: Context, system: String): Boolean {
        val at = when (system) { "switch" -> 0; "ps2", "ps3", "xbox360", "wii" -> 1; else -> return false }
        val was = prefs(context).getString("keys_at_look", null)?.split(' ') ?: return false
        return was.getOrNull(at) != keySign(context).split(' ')[at]
    }

    // A Switch game's update and DLC in files of their own: found in the Switch folders as the library finds them,
    // looked through again after two minutes.
    private var switchFound: SwitchFiles.Found? = null
    private var switchFoundAt = 0L

    /** Tells the music reader which update and DLC files to read with the Switch game [path] (none: it reads the game alone). */
    private fun switchCompanions(context: Context, path: String) {
        val all = synchronized(this) {
            val now = System.currentTimeMillis()
            switchFound?.takeIf { now - switchFoundAt < 120_000 } ?: run {
                val dirs = Library.get(context).db.folders().filter { it.readable && it.console?.id == "switch" }.map { it.dir }
                SwitchFiles.scanAll(dirs).also { switchFound = it; switchFoundAt = now }
            }
        }
        val f = File(path)
        val game = (all.games + all.hidden).firstOrNull { it.file.path == path }
            ?: SwitchFiles.Entry(f, SwitchFiles.titleOf(f), SwitchFiles.titleIdOf(f.name) ?: SwitchFiles.titleIdInside(f), SwitchFiles.Kind.GAME)
        runCatching { MusicNative.switchCompanions(path, SwitchFiles.companionsOf(game, all.extras).map { it.path }.toTypedArray()) }
    }

    /** The files to read for [path]: the discs of an .m3u, else the game itself. */
    private fun parts(path: String): List<Pair<String, String>> {
        val f = File(path)
        if (f.extension.equals("m3u", true)) return runCatching {
            f.readLines().map { it.trim() }.filter { it.isNotEmpty() && !it.startsWith("#") }.map { it to File(f.parentFile, it).path }
        }.getOrDefault(emptyList()).filter { File(it.second).exists() }
        return listOf("" to path)
    }

    /** Opens what [song] is in. The caller closes it. */
    fun open(context: Context, album: Soundtrack, part: String): OpenAlbum? {
        prepare(context, album.system)
        val path = parts(album.path).let { p -> p.firstOrNull { it.first == part } ?: p.firstOrNull() }?.second
        // The game is gone: from the music kept of it, when that was done.
        if (album.own && (path == null || !File(path).exists())) SoundKeep.file(context, album, part).takeIf { it.isFile }?.let { return OpenAlbum.open(it.path) }
        if (album.system == "switch" && path != null) switchCompanions(context, path)
        return OpenAlbum.open(path ?: return null)
    }

    // ---- how fast songs run that don't say so ------------------------------------------------------------------------

    /** Found by their sound alone in a game's data (PlayStation 2): nothing there says how fast they run, so it was guessed. */
    private val GUESSED = Regex("~([a-z]+)(\\d{4,5})(x\\d+i[^/]*g\\.genh)$")
    val SPEEDS = listOf(16000, 22050, 24000, 32000, 36000, 44100, 48000)
    private val speeds = ConcurrentHashMap<Long, Int>()

    fun guessedSpeed(song: Song): Int? = GUESSED.find(song.file)?.groupValues?.get(2)?.toIntOrNull()
    /** The speed chosen for this soundtrack's guessed songs; 0 = as guessed. */
    fun speedOf(context: Context, album: Long): Int = speeds.getOrPut(album) { prefs(context).getInt("speed_$album", 0) }
    /** The file to play for [song], with the speed chosen for it. */
    fun playFile(song: Song): String {
        val rate = opened?.let { speeds.getOrPut(song.album) { it.speed(song.album) } } ?: 0
        return if (rate == 0) song.file else song.file.replace(GUESSED) { "~${it.groupValues[1]}$rate${it.groupValues[3]}" }
    }
    /** (Not for the screen's thread.) */
    fun setSpeed(context: Context, album: Long, rate: Int) {
        val was = speedOf(context, album)
        if (was == rate) return
        prefs(context).edit().putInt("speed_$album", rate).apply()
        speeds[album] = rate
        val kept = db(context).album(album)?.takeIf { SoundKeep.can(it) && SoundKeep.bytes(context, it) > 0 }
        db(context).respeed(album) { s -> guessedSpeed(s)?.let { g -> (if (was > 0) was else g).toDouble() / (if (rate > 0) rate else g) } }
        // What is kept of it without the game runs at the new speed too.
        if (kept != null) SoundKeep.start(context, listOf(kept), again = true)
        changed()
    }

    private fun stampOf(path: String): String {
        val f = File(path)
        // (NES and Game Boy sets are read once more since their songs' real lengths can be worked out.)
        if (!f.isDirectory) return "${f.length()}-${f.lastModified()}" + if (f.parentFile?.name in setOf("nes", "fds", "gb", "gbc")) "-2" + reads(path) else reads(path)
        val files = f.walkTopDown().maxDepth(3).filter { it.isFile }.take(500).toList()
        // (A game kept as a folder is marked with the reader's level too: without it, one with no music counted as
        // never scanned, and each scan read it again.)
        return "${files.size}-${files.sumOf { it.length() }}" + READS
    }

    /** Why a game gives no music, in plain words. */
    fun whyText(album: Soundtrack): String = when (album.why) {
        "missing" -> tr("The game's file isn't there any more.")
        "archive" -> tr("7z and RAR files can't be read. Unpack it, or use a zip.")
        "packing" -> tr("The game is packed in a way that can't be read from.")
        "locked" -> when (album.system) {
            "switch" -> tr("The game is locked: import your console's keys first (Settings → Keys).")
            else -> tr("The game is locked (encrypted), so its music can't be read.")
        }
        "slow" -> tr("This game took too long and was left out. Start → Rescan game tries once more.")
        "crash" -> tr("Reading this game closed Retro Tracks twice, so it is left out.")
        "broken" -> tr("This game can't be read. Its file is damaged, or of a kind the app doesn't know.")
        "" -> if (album.state == 3) tr("This game can't be read.") else
            tr("No music found. Many games make their music as they run.")
        else -> album.why
    }

    // A game must never hold the others up:
    //  1. the reader gives a single file up by itself when it takes far too long;
    //  2. the game is read on a thread of its own, watched from here: no sign of life for five minutes, or (when many
    //     games are looked through) more than twenty-five minutes in all, and the reader is told to stop and the game
    //     is written down as too slow;
    //  3. a reader that does not come back within four seconds of being told (by the watch or by Stop) is walked away
    //     from: the look goes on (or ends) without it, and what it may still find is thrown away.
    private const val STALL_MS = 5 * 60_000L
    private const val WHOLE_MS = 25 * 60_000L
    private const val GRACE_MS = 4_000L
    /** Readers walked away from since the app started (for tests and the log). */
    @Volatile var walkedAway = 0; private set

    /** One look at one game; [left]: nobody waits for it any more, so it must not write anything down; [dropped]: it took too long. */
    private class Run { var left = false; var result: Result<Boolean?>? = null; @Volatile var dropped = false; val halt = Halt() }

    /** Tells one look alone to stop: several run at once. */
    private class Halt {
        private var at = MusicNative.lookNew()
        @Synchronized fun begin() { if (at != 0L) MusicNative.lookBegin(at) }
        @Synchronized fun stop() { if (at != 0L) MusicNative.lookStop(at) }
        @Synchronized fun free() { if (at != 0L) MusicNative.lookFree(at); at = 0L }
    }
    private val halts = ConcurrentHashMap.newKeySet<Halt>()

    // (Without the time the phone slept: that is not the game's.)
    fun ms() = android.os.SystemClock.uptimeMillis()

    /**
     * Looks through one soundtrack now; null when [step] (0 to 1) stopped it. [whole]: the most the game may take in all,
     * in ms (0: no such limit). [step] is also asked from the watching thread, so Stop is heard while the reader is busy.
     * [later]: only recognises the game. One whose song list the database has is written down at once; for any other it is
     * told what the database knows (see [MusicNative.known]), and nothing is searched or written. [fresh]: what an earlier
     * scan here found (see [SoundTracker]) is not taken as the answer. [idle]: told when the game is passed over because
     * it gave nothing before, to the same app with the same database.
     */
    fun look(context: Context, album: Soundtrack, whole: Long = 0L, fresh: Boolean = false, later: ((Int) -> Unit)? = null, idle: () -> Unit = {}, step: (Float) -> Boolean): Boolean? {
        val app = context.applicationContext
        if (!running) runCatching { SoundTracker.remember(app) }
        val began = ms()
        val beat = java.util.concurrent.atomic.AtomicLong(began)
        val part = java.util.concurrent.atomic.AtomicReference(0f)
        val run = Run()
        halts += run.halt
        try { return lookNow(app, album, whole, fresh, later, idle, step, run, began, beat, part) } finally { halts -= run.halt; run.halt.free() }
    }

    private fun lookNow(app: Context, album: Soundtrack, whole: Long, fresh: Boolean, later: ((Int) -> Unit)?, idle: () -> Unit, step: (Float) -> Boolean, run: Run, began: Long,
                        beat: java.util.concurrent.atomic.AtomicLong, part: java.util.concurrent.atomic.AtomicReference<Float>): Boolean? {
        val lock = Object()
        val stall = prefs(app).getLong("look_stall_ms", STALL_MS)
        // (A step above "background", whose threads Android keeps on the phone's few slow cores.)
        val pace = if (aside(app)) android.os.Process.THREAD_PRIORITY_BACKGROUND else android.os.Process.THREAD_PRIORITY_BACKGROUND + android.os.Process.THREAD_PRIORITY_MORE_FAVORABLE
        thread(name = "soundtracks-look", isDaemon = true) {
            android.os.Process.setThreadPriority(pace)
            runCatching { run.halt.begin() }
            val r = runCatching {
                lookWatched(app, album, run, lock, fresh, later, idle, { beat.set(ms()) }) { p ->
                    part.set(p)
                    // Between two files is the place to let a warm phone cool. (Not while games are only recognised: that is little work.)
                    if (later == null) Cool.rest(app) { step(p) }
                    step(p)
                }
            }
            runCatching { MusicNative.scanThread(false) }
            synchronized(lock) { run.result = r; lock.notifyAll() }
        }
        var told = 0L; var slow = false; var rested = 0L; var last = began
        while (true) {
            synchronized(lock) { if (run.result == null) lock.wait(150) }
            synchronized(lock) { run.result }?.let { return it.getOrThrow() }
            val now = ms()
            // Resting is not the game's time.
            if (Cool.resting && later == null) { rested += now - last; beat.set(now) }
            last = now
            if (told == 0L) {
                if (now - beat.get() > stall || (whole > 0 && now - began - rested > whole)) { slow = true; run.dropped = true; told = now }
                else if (!step(part.get())) told = now
                if (told != 0L) runCatching { run.halt.stop() }
            } else if (now - told > GRACE_MS) {
                // It did not come back: left where it is. Its file reads fail from now on, so it ends at its next one.
                synchronized(lock) {
                    run.result?.let { return it.getOrThrow() }
                    run.left = true
                }
                walkedAway++
                android.util.Log.w("Soundtracks", "${album.path}: the reader did not stop when told, left behind")
                if (!slow) return null
                if (album.own) SoundTracker.fileFailed(app, album, album.path, "slow", reads(album.path))
                db(app).found(album.id, stampOf(album.path), "slow", null)
                return false
            }
        }
    }

    /** A song as it is written down, from what the reader said of it ([part]: the disc). */
    fun songOf(context: Context, album: Long, part: String, t: app.retrotracks.music.FoundTrack): Song {
        val s = Song(0, album, part, t.file, t.subsong, t.title, t.music, t.seconds, t.loops, t.gain, t.number, t.artist, false,
            jingle = t.jingle || (t.music && !t.loops && t.seconds < JINGLE_UNDER),
            // (The reader marks a game inside another with "§"; "Legend of Zelda, The - Majora's Mask" -> "The Legend of Zelda - Majora's Mask".)
            sect = if (t.album.startsWith("§")) t.album.drop(1).replace(Regex("""^(.+?), (The|A|An)(?= - |$)"""), "$2 $1") else "")
        return speedOf(context, album).takeIf { it > 0 }?.let { r -> guessedSpeed(s)?.let { g -> s.copy(seconds = s.seconds * g / r) } } ?: s
    }

    private fun lookWatched(context: Context, album: Soundtrack, run: Run, lock: Any, fresh: Boolean, later: ((Int) -> Unit)?, idle: () -> Unit, alive: () -> Unit, step: (Float) -> Boolean): Boolean? {
        prepare(context, album.system)
        if (album.own) runCatching { SoundFinds.load(context) }
        val db = db(context)
        val stamp = stampOf(album.path)
        // Nothing is written down by a look nobody waits for any more.
        fun write(why: String, songs: List<Song>?) = synchronized(lock) { if (!run.left) { SoundGroups.stale(context); db.found(album.id, stamp, why, songs) } else 0 }
        // What the tracker keeps of each disc, and which of the database's song lists they are.
        val level = reads(album.path)
        val signs = ArrayList<String>()
        fun note(open: OpenAlbum, path: String, print: String, known: Int, why: String, lines: List<String>, began: Long) {
            if (print.isEmpty() || run.left) return
            val new = SoundFinds.isMine(print)
            val origin = if (new) 2 else if (known >= 2) 0 else if (runCatching { open.release().getOrNull(4) }.getOrNull().let { it == "1" || it == "2" }) 1 else 2
            val line = if (known < 3 && why.isEmpty()) runCatching { open.solution()?.let { SoundFinds.lineOf(album, path, it) } }.getOrNull() else null
            SoundTracker.looked(context, SoundTracker.Look(print, album, path, known, origin, why, lines.mapNotNull { app.retrotracks.music.FoundTrack.of(it) }, lines.takeIf { known < 3 }, line.orEmpty(), (ms() - began) / 1000.0, level))
        }
        // It failed with this version of the app and of the database: the next one tries again.
        fun failed(path: String): Boolean {
            val was = (if (album.own && !fresh) SoundTracker.fileBefore(context, path, level) else null) ?: return false
            idle(); write(was, null)
            return true
        }
        if (failed(album.path)) return false
        val parts = parts(album.path)
        // (Kept music says itself what is in it, and nothing is lost when a game whose music is kept is gone.)
        if (SoundKeep.alone(album) || (!File(album.path).exists() && album.own && SoundKeep.bytes(context, album) > 0)) return true
        // (Its file is away, with a memory card perhaps: nothing is written down, so it is looked at when it is back.)
        if (parts.isEmpty() || !File(album.path).exists()) return false
        val songs = LinkedHashMap<String, Song>()
        var why = ""; var read = false
        for ((i, p) in parts.withIndex()) {
            alive()
            if (p.second != album.path && failed(p.second)) return false
            if (album.system == "switch") switchCompanions(context, p.second)
            val opened = OpenAlbum.open(p.second) { why = it }
            // Stopped (or given up by the watch) while the game was still being opened.
            if (opened == null && (run.dropped || !step((i.toFloat()) / parts.size))) {
                if (run.dropped) { android.util.Log.w("Soundtracks", "${album.path}: took too long to open, left out"); if (album.own) SoundTracker.fileFailed(context, album, p.second, "slow", level); write("slow", null); return false }
                return null
            }
            // (A locked one is tried each time: its keys may be here by then.)
            if (opened == null && album.own && why != "locked" && why != "missing") SoundTracker.fileFailed(context, album, p.second, why.ifEmpty { "broken" }, level)
            opened?.use { open ->
                read = true
                val print = if (album.own) runCatching { open.print() }.getOrDefault("") else ""
                val known = if (album.own) runCatching { open.known() }.getOrDefault(0) else 0
                if (album.own && i == 0 && print.isNotEmpty() && !run.left) runCatching { SoundTracker.sameGame(context, db.printOf(album.id), print, p.second) }
                if (album.own && i == 0 && print.isNotEmpty()) synchronized(lock) { if (!run.left) runCatching { db.adopt(album.id, print); db.setPrint(album.id, print) } }
                // Scanned on this phone before, by a reader that knew as much: that list is as good as the database's. And what
                // gave nothing, or never came to an end, is not worth the time again before the next update.
                val was = if (album.own && known < 3 && !fresh) SoundTracker.before(context, print, known, level) else null
                if (was != null && was.why.isNotEmpty()) { idle(); write(was.why, null); return false }
                if (was != null && was.lines.isEmpty() && parts.size == 1) idle()
                val mine = was?.lines
                if (later != null && album.own && known < 3 && mine == null) { later(known); return false }
                val since = ms()
                val lines = mine ?: try { open.lines(!album.own) { t -> alive(); step((i + t / 1000f) / parts.size) } } catch (e: Exception) {
                    android.util.Log.w("Soundtracks", "${album.path}: the reader gave up: $e")
                    if (File(p.second).exists()) note(open, p.second, print, known, "broken", emptyList(), since)
                    write("broken", null)
                    return false
                }
                if (lines == null) {
                    // The watch gave the game up: it is written down as not readable, so it is not tried again and again.
                    if (run.dropped) {
                        android.util.Log.w("Soundtracks", "${album.path}: took too long, left out")
                        note(open, p.second, print, known, "slow", emptyList(), since)
                        write("slow", null)
                        return false
                    }
                    return null
                }
                if (album.own && i == 0) runCatching { db.setRelease(album.id, open.release(), open.print()) }
                if (album.own && mine == null) {
                    runCatching { note(open, p.second, print, known, "", lines, since) }.onFailure { android.util.Log.w("Soundtracks", "${album.path}: not in the tracker", it) }
                    runCatching { open.solution()?.let { SoundFinds.keep(context, album, p.second, it) } }
                        .onFailure { android.util.Log.w("Soundtracks", "${album.path}: the find was not kept", it) }
                }
                if (print.isNotEmpty()) signs += print + ":" + (if (known == 3) runCatching { MusicNative.signs(arrayOf(print))[0] }.getOrDefault(0) else 0)
                runCatching { MusicNative.cutShort() }.getOrDefault(0).let { if (it > 0) android.util.Log.w("Soundtracks", "${p.second}: $it files took too long and were cut short") }
                for (t in lines.mapNotNull { app.retrotracks.music.FoundTrack.of(it) }) {
                    val s = songOf(context, album.id, p.first, t)
                    // Several discs often hold the same songs.
                    songs.putIfAbsent(if (parts.size > 1) "${t.title}\t${t.seconds}\t${t.gain}" else "${t.file}\t${t.subsong}", s)
                }
            }
        }
        val sorted = if (parts.size > 1) songs.values.sortedByDescending { it.music } else songs.values.toList()
        // (Nothing of it could be read: that is no "no music", and songs known from before stay.)
        SoundTracker.together {
            if (album.own && sorted.isNotEmpty() && !run.left) runCatching { SoundKeep.goesTo(context, album, sorted.map { it.part }.distinct()) }.onFailure { android.util.Log.w("Soundtracks", "${album.path}: its kept music: $it") }
            val new = write(if (sorted.isNotEmpty()) "" else if (why.isEmpty() && !read) "broken" else why, sorted)
            if (new > 0 && !run.left) runCatching { SoundTracker.give(context, album, db.printOf(album.id)) }.onFailure { android.util.Log.w("Soundtracks", "${album.path}: its marks: $it") }
        }
        if (album.own && !run.left && read) runCatching { db.setSigns(album.id, signs.joinToString(" ")) }
        if (album.own && !run.left) runCatching { db.printOf(album.id).takeIf { it.isNotEmpty() }?.let { db.learn(album.id, MusicNative.knownNames(it)?.let { b -> String(b) }) } }
            .onFailure { android.util.Log.w("Soundtracks", "${album.path}: song names: $it") }
        return sorted.isNotEmpty()
    }

    /** The game's own entry (made when it has none), or null for a console whose games hold no songs. */
    fun ofGame(context: Context, game: Game): Soundtrack? {
        if (!reads(game.system, game.path)) return null
        val db = db(context)
        db.albumAt(game.path)?.let { a ->
            // (Its folder was said to be another console's since.)
            if (a.system != game.system) { db.ensure(game.system, game.path, true, game.path, game.displayTitle); return db.albumAt(game.path) }
            return a
        }
        if (!db.moved(game.system, game.path)) db.ensure(game.system, game.path, true, game.path, game.displayTitle)
        return db.albumAt(game.path)
    }

    // ---- looking through many games ---------------------------------------------------------------------------------

    class Progress(val title: String, val done: Int, val total: Int, val now: String, val part: Float, val found: Int, val songs: Int, val ended: Boolean,
                   /** Games left out because they took too long or could not be read. */ val skipped: Int = 0,
                   /** When the game named in [now] was begun ([ms]); 0: not told. */ val since: Long = 0L,
                   /** Games passed over: they gave nothing before, and neither the app nor the database is newer. */ val idle: Int = 0)

    val progress = MutableStateFlow<Progress?>(null)
    @Volatile private var stop = false
    /** Stops looking at once, in the middle of a game too. */
    fun stop() { stop = true; for (h in halts) runCatching { h.stop() } }

    /** A game screen is in front (see [SoundtrackPlayer.watch]). */
    @Volatile var gaming = false
    /** Something else has the phone now, a game or another app: the look leaves it the power. (A dark screen has not.) */
    private fun aside(c: Context) = (gaming || MusicEngine.deep) && c.getSystemService(android.os.PowerManager::class.java)?.isInteractive != false

    /** How many games are looked at side by side: by what the phone has, of memory first of all. ("look_hands" is there for tests.) */
    private fun hands(c: Context): Int {
        prefs(c).getInt("look_hands", 0).let { if (it > 0) return it }
        val memory = android.app.ActivityManager.MemoryInfo().also { c.getSystemService(android.app.ActivityManager::class.java)?.getMemoryInfo(it) }.totalMem shr 20
        return minOf(Runtime.getRuntime().availableProcessors() - 2, if (memory < 5_000) 2 else if (memory < 9_000) 3 else 4).coerceAtLeast(1)
    }
    /** Consoles whose games take a lot of memory while they are read: two of them at a time. */
    private val LARGE = setOf("switch", "switch2", "ps3", "xbox360", "wiiu", "psvita")
    /** Consoles by how long a game takes that has to be searched: the quick ones first. */
    private val SLOW = listOf(setOf("n64", "n64dd", "pico8", "dos", "amiga", "gba", "nds", "ws", "wsc", "pce", "sgx"), setOf("gb", "gbc", "nes", "fds", "sms", "gg", "sg1000", "vb", "coleco", "msx", "snes", "genesis", "32x", "neogeo", "arcade", "ngp", "ngpc", "a2600", "a5200", "a7800", "lynx", "jaguar", "vic20", "arduboy"),
        setOf("c64", "atari800", "atarist", "psp", "gc", "dreamcast", "saturn", "segacd", "pcecd", "neocd", "3do", "cdi", "cd32", "cdtv", "n3ds", "psx", "wii"))
    private fun slowness(system: String) = SLOW.indexOfFirst { system in it }.let { if (it < 0) SLOW.size else it }
    val running get() = progress.value?.ended == false

    /**
     * Counted up when the reader learns more: consoles whose games are then worth another look when they gave fewer songs
     * than this. (PlayStation 2 in general; Electronic Arts' archives and MP3-like sound on the others.)
     */
    private const val READS = "-r3"
    // Nintendo 64: packed songs, Midway's, and the right pitch for games that mix at another rate.
    private const val READS_N64 = "-r4"
    // NES and Game Boy: steady drums and "stop the music" no longer hide a game's songs. With the Super
    // Nintendo: games that switch their picture on late, load slowly or start songs silent.
    private const val READS_CHIP = "-r5"
    // PlayStation: music kept as notes, which most of its games have, and streams in files with names of their own.
    private const val READS_PSX = "-r4"
    // Saturn: every song of a bank and more sets of instruments. Dreamcast: streams without a header.
    private const val READS_SEGA = "-r4"
    /** What the reader can do for the game at [path], as a word that changes when it learns more. */
    fun reads(path: String): String {
        val folder = File(path).parentFile?.name
        return when {
            path.substringAfterLast('.').lowercase() in setOf("z64", "n64", "v64") || folder == "n64" -> READS_N64
            path.substringAfterLast('.').lowercase() in setOf("nes", "gb", "gbc", "sfc", "smc") || folder in setOf("nes", "famicom", "gb", "gbc", "snes", "sfc") -> READS_CHIP
            "/psx/" in path.lowercase() -> READS_PSX
            "/saturn/" in path.lowercase() || "/dreamcast/" in path.lowercase() -> READS_SEGA
            else -> READS
        }
    }
    private val WORTH = mapOf("ps2" to 13, "gc" to 1, "wii" to 1, "xbox" to 1, "xbox360" to 1, "ps3" to 1, "psp" to 1, "psvita" to 1, "n64" to 5, "nes" to 1, "famicom" to 1, "gb" to 1, "gbc" to 1, "snes" to 1, "sfc" to 1, "psx" to 20, "saturn" to 3, "dreamcast" to 3)

    /**
     * The games not looked through yet. A cartridge game with a set from the web (the app fetched those before it could
     * read the games themselves) keeps that: its songs have their names. "Every game again" looks through it too.
     */
    fun waiting(context: Context, games: List<Game>): List<Game> {
        val stamps = db(context).stamps()
        val little = if (games.any { it.system in WORTH }) little(context, stamps) else emptySet()
        val sets = if (games.any { it.system in SETS }) db(context).albums().filter { !it.own && it.state == 1 && it.tunes > 0 }.map { it.game }.toSet() else emptySet()
        val was = db(context).systems()
        return games.filter { reads(it.system, it.path) && !it.missing && (stamps[it.path] == null || it.path in little || was[it.path]?.let { s -> s != it.system } == true) && !(it.system in SETS && it.path in sets) }
    }

    /** Games that gave few songs or none, to a reader that knew less than this one. */
    fun little(context: Context, stamps: Map<String, String> = db(context).stamps()): Set<String> = db(context).albums().filter { a ->
        a.own && a.tunes < (WORTH[a.system] ?: 0) && a.why !in setOf("slow", "crash", "archive", "locked") && stamps[a.path]?.endsWith(reads(a.path)) == false
    }.map { it.path }.toSet()

    /** The games being looked at, in a small file: after a crash it says which ones may have been to blame. */
    private fun lookingFile(c: Context) = File(c.filesDir, "looking")
    private val at = LinkedHashSet<String>()
    private fun lookingAt(c: Context, path: String, on: Boolean) = synchronized(at) {
        if (on) at += path else at -= path
        runCatching { if (at.isEmpty()) lookingFile(c).delete() else lookingFile(c).writeText(at.joinToString("\n")) }
        Unit
    }

    /**
     * Looks through [games] for music in the background, several at once ([again]: also those looked at before). First
     * every game is recognised: those whose songs the music database lists are in the library at once. Then the others:
     * games it knows the place of the music of, other releases of games it knows, and last the ones it has never seen.
     * Returns how many there are to look at. [fresh]: every game the database has no song list of is searched, also those
     * this phone scanned before.
     */
    fun lookThrough(context: Context, games: List<Game>, again: Boolean = false, fresh: Boolean = false): Int {
        if (running) return 0
        val app = context.applicationContext
        var todo = if (again) games.filter { reads(it.system, it.path) && !it.missing } else waiting(app, games)
        // Games that were being read when Retro Tracks died (a crash in a reader, or the phone ran out of memory) get one
        // more try, at the very end and each on its own; the second time it is left out, so no game can stop every look.
        val p = prefs(app)
        val died = HashMap<String, Int>()
        for (l in p.getString("looking_died", "").orEmpty().lines()) l.split('\t').let { if (it.size == 2) died[it[0]] = it[1].toIntOrNull() ?: 0 }
        val before = (runCatching { lookingFile(app).readLines() }.getOrDefault(emptyList()) + listOfNotNull(p.getString("looking_at", null))).filter { it.isNotEmpty() }.toSet()
        if (before.isNotEmpty()) {
            for (path in before) {
                val times = (died[path] ?: 0) + 1
                if (times >= 2) {
                    died -= path
                    games.firstOrNull { it.path == path }?.let { g -> ofGame(app, g)?.let { SoundTracker.fileFailed(app, it, path, "crash", reads(path)); db(app).found(it.id, stampOf(path), "crash", null) } }
                    todo = todo.filter { it.path != path }
                } else died[path] = times
            }
            lookingFile(app).delete()
        }
        fun keepDied() = p.edit().remove("looking_at").putString("looking_died", died.entries.joinToString("\n") { "${it.key}\t${it.value}" }).commit()
        if (before.isNotEmpty()) keepDied()
        if (todo.isEmpty()) return 0
        val looked = todo
        val title = tr("Looking for music in your games")
        val job = Jobs.begin(app, JobKinds.SOUNDTRACKS, title, JSONObject().put("what", "look"), todo.map { it.path to it.displayTitle })
        stop = false
        // ("look_whole_ms" is there for tests: a few seconds make every larger game count as too slow.)
        val most = p.getLong("look_whole_ms", WHOLE_MS)
        progress.value = Progress(title, 0, todo.size, todo.first().displayTitle, 0f, 0, 0, false)
        MusicJobService.start(app)
        thread(name = "soundtracks") {
            val lock = Any()
            var found = 0; var songs = 0; var skipped = 0; var idle = 0; var ended = 0; var checked = 0; var away = 0
            val parts = LinkedHashMap<String, Float>()   // the games in hand, the longest first, and how far each is
            val begun = HashMap<String, Pair<String, Long>>()   // their titles, and when each was begun
            var now = todo.first().displayTitle
            val large = java.util.concurrent.Semaphore(2)
            val began = ms()

            fun show(quick: Boolean) = synchronized(lock) {
                progress.value = if (quick) Progress(tr("Checking the music database"), checked, looked.size, now, 0f, found, songs, false, skipped)
                    else {
                        // (The game that takes longest is the one to name: the others come and go.)
                        val at = parts.keys.firstOrNull()?.let { begun[it] }
                        Progress(title, ended, looked.size, at?.first ?: now, parts.values.sum().coerceAtMost((looked.size - ended).toFloat()), found, songs, false, skipped, at?.second ?: 0L)
                    }
            }

            /** One game; [later] only when the database lists its songs (see [look]). */
            fun one(g: Game, later: ((Int) -> Unit)?) {
                var put = false; var passed = false
                synchronized(lock) { now = g.displayTitle; if (later == null) { parts[g.path] = 0f; begun[g.path] = g.displayTitle to ms() } }
                show(later != null)
                val heavy = later == null && g.system in LARGE
                if (heavy) while (!large.tryAcquire(200, java.util.concurrent.TimeUnit.MILLISECONDS)) if (stop) return
                try {
                    if (later == null) { Cool.rest(app) { !stop }; if (stop) return; job.start(g.path) }
                    lookingAt(app, g.path, true)
                    val r = runCatching {
                        val album = ofGame(app, g) ?: return@runCatching false
                        var shown = 0f
                        look(app, album, whole = most, fresh = fresh, later = later?.let { l -> { k -> put = true; l(k) } }, idle = { passed = true }) { part ->
                            if (later == null && part - shown > 0.04f) { shown = part; synchronized(lock) { parts[g.path] = part }; show(false) }
                            !stop
                        }
                    }
                    lookingAt(app, g.path, false)
                    if (put) return
                    synchronized(lock) { if (died.remove(g.path) != null) keepDied() }
                    // Anything a reader throws leaves this one game out; the look goes on.
                    val ok = r.getOrElse { android.util.Log.w("Soundtracks", "${g.path}: $it"); false } ?: if (stop) return else false
                    val album = db(app).albumAt(g.path)
                    val late = !passed && album?.state == 3 && album.why == "slow"
                    synchronized(lock) {
                        ended++
                        if (ok && (album?.tunes ?: 0) > 0) { found++; songs += album!!.music }
                        if (late) skipped++
                        if (passed) idle++
                    }
                    job.done(g.path, when {
                        passed -> tr("Skipped until the next update")
                        ok && (album?.tunes ?: 0) == 0 -> tr("Sounds only")
                        ok && album?.music == 0 -> trPlural(album.jingles, "{1} jingle", "{1} jingles", album.jingles)
                        ok -> trPlural(album?.music ?: 0, "{1} song", "{1} songs", album?.music ?: 0)
                        late -> tr("Took too long: left out")
                        else -> tr("No music found")
                    })
                    changedSoon()
                } finally {
                    if (heavy) large.release()
                    synchronized(lock) { parts -= g.path; begun -= g.path }
                }
            }

            /** All of [list], [hands] of them side by side (one, while something else has the phone or it is warm). */
            fun all(list: List<Game>, hands: Int, work: (Game) -> Unit) {
                val next = java.util.concurrent.atomic.AtomicInteger()
                (0 until hands.coerceAtMost(list.size)).map { hand ->
                    thread(name = "soundtracks-$hand") {
                        android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_BACKGROUND)
                        while (!stop) {
                            while (hand > 0 && !stop && next.get() < list.size && (aside(app) || Cool.ease(app))) runCatching { Thread.sleep(500) }
                            if (stop) break
                            val g = list.getOrNull(next.getAndIncrement()) ?: break
                            // (One game after the other isn't there: the card was taken out, or the leave to read files taken back.)
                            val gone = synchronized(lock) { away = if (File(g.path).exists()) 0 else away + 1; away >= 10 }
                            if (gone) {
                                if (!stop) {
                                    stop = true
                                    android.util.Log.w("Soundtracks", "ten games in a row are not there: the look ends")
                                    android.os.Handler(android.os.Looper.getMainLooper()).post { android.widget.Toast.makeText(app, tr("The games' folder isn't there any more. The scan has ended."), android.widget.Toast.LENGTH_LONG).show() }
                                }
                                break
                            }
                            runCatching { work(g) }.onFailure { android.util.Log.w("Soundtracks", "${g.path}: $it") }
                        }
                    }
                }.forEach { it.join() }
            }

            runCatching { SoundTracker.remember(app) }.onFailure { android.util.Log.w("Soundtracks", "tracker: $it") }
            val many = hands(app)
            // 1. Which games are these? Those with their songs in the database are done with that.
            val rank = ConcurrentHashMap<String, Int>()
            all(todo.filter { it.path !in died }, many) { g ->
                one(g) { k -> rank[g.path] = k }
                synchronized(lock) { checked++ }
            }
            changed()
            android.util.Log.i("Soundtracks", "$ended of ${looked.size} games were in the database, in ${(ms() - began) / 1000} s, $many at once; to look through: ${rank.size}")
            // 2. The others: what the database can help with first, and what takes least long.
            all(todo.filter { rank.containsKey(it.path) }.sortedWith(compareBy({ -(rank[it.path] ?: 0) }, { slowness(it.system) })), many) { one(it, null) }
            // 3. Those a crash may have come from, one by one.
            all(todo.filter { it.path in died }, 1) { one(it, null) }

            SoundFinds.flush(app)
            if (!stop) runCatching { prefs(app).edit().putString("keys_at_look", keySign(app)).apply(); SoundUpdates.count(app) }
            SoundTracker.soon(2)
            if (!stop) android.os.Handler(android.os.Looper.getMainLooper()).postDelayed({ SoundShare.soon(app) }, 15_000)
            android.util.Log.i("Soundtracks", "looked through $ended of ${looked.size} games in ${(ms() - began) / 1000} s: $found with music, $songs songs; $idle passed over")
            job.end(stop)
            progress.value = Progress(title, looked.size, looked.size, "", 1f, found, songs, true, skipped, idle = idle)
            changed()
        }
        return todo.size
    }

    // ---- the Soundtracks folder -------------------------------------------------------------------------------------

    /** A name with nothing but its letters and figures, to match soundtracks with games ("The Legend of Zelda II" = "legend of zelda 2"). */
    fun plain(name: String): String {
        val flat = Normalizer.normalize(name, Normalizer.Form.NFD).replace(Regex("\\p{M}+"), "").lowercase()
            .replace(Regex("""\.(zip|7z|rar|rsn|nsfe?|gbs|hes|kss|vgm|vgz)\b"""), " ")
            .replace(Regex("""\([^)]*\)|\[[^\]]*\]"""), " ").replace("&", " and ")
            // "Legend of Zelda, The - A Link to the Past"
            .replace(Regex(""",\s*(the|a|an)\b"""), " ")
        return flat.split(Regex("[^\\p{L}\\p{N}]+")).filter { it.isNotEmpty() && it !in FILLER }.joinToString(" ") { ROMAN[it] ?: it }
            .ifEmpty { flat.filter { it.isLetterOrDigit() } }
    }
    private val FILLER = setOf("the", "a", "an", "s", "ost", "soundtrack")
    private val ROMAN = mapOf("ii" to "2", "iii" to "3", "iv" to "4", "v" to "5", "vi" to "6", "vii" to "7", "viii" to "8", "ix" to "9", "xi" to "11", "xii" to "12")

    /** How alike two names are: 1 the same, above 0.6 surely the same game, 0 nothing alike. */
    fun alike(a: String, b: String): Float {
        val x = plain(a); val y = plain(b)
        if (x == y || x.replace(" ", "") == y.replace(" ", "")) return 1f
        val p = x.split(' ').toSet(); val q = y.split(' ').toSet()
        // "Zelda 2" is never "Zelda 3": the figures in both must be the same.
        if (p.filter { it.all(Char::isDigit) }.toSet() != q.filter { it.all(Char::isDigit) }.toSet()) return 0f
        val both = p.intersect(q).size
        return both.toFloat() / (p.size + q.size - both) * 0.95f
    }

    private fun hasSongs(dir: File): Boolean = dir.listFiles().orEmpty().any { it.isFile && it.extension.lowercase() in SONGS }

    /** The soundtracks in [dir]: (path, name). A folder with songs in it, a zip, or one file holding many songs. */
    private fun entries(dir: File): List<Pair<File, String>> = dir.listFiles().orEmpty().filter { !it.name.startsWith(".") }.mapNotNull { f ->
        when {
            f.isDirectory -> if (hasSongs(f) || f.listFiles().orEmpty().any { it.isDirectory && hasSongs(it) }) f to f.name else null
            f.extension.lowercase() in PACKED || f.extension.lowercase() in WHOLE -> f to f.nameWithoutExtension
            else -> null
        }
    }

    /**
     * Reads the Soundtracks folder again: "<Game name>" or "<console>/<Game name>", each a folder of songs, a zip
     * or one file of songs; matched with the library's games by name. Returns how many soundtracks it holds.
     */
    fun readFolder(context: Context, systems: List<ConsoleEntry>, library: LibraryDb): Int {
        val root = folder(context).apply { mkdirs() }
        // (On a card that is out, or without leave to read files: that says nothing about what is in it.)
        val inRoot = root.listFiles()?.takeIf { mayRead(context, root) } ?: return 0
        val db = db(context)
        val games = library.everything().groupBy { it.system }
        val console = HashMap<String, ConsoleEntry>()
        for (s in systems) for (n in listOf(s.id, s.name) + s.folders) console.putIfAbsent(plain(n), s)
        val found = ArrayList<Triple<File, String, String?>>()  // file, name, console
        for (f in inRoot) {
            if (f.name.startsWith(".")) continue
            val s = if (f.isDirectory && !hasSongs(f)) console[plain(f.name)] ?: systems.firstOrNull { it.id == f.name } else null
            if (s != null) entries(f).forEach { (file, name) -> found += Triple(file, name, s.id) }
        }
        val inConsoles = found.mapNotNull { it.first.parentFile?.path }.toSet()
        entries(root).filter { (f, _) -> f.path !in inConsoles && console[plain(f.name)] == null }.forEach { (f, name) -> found += Triple(f, name, null) }
        val seen = HashSet<String>()
        for ((file, name, system) in found) {
            val path = file.path
            seen += path
            if (db.stamp(path) == stampOf(path)) continue
            // A download wrote down which game it is for.
            val asked = db.albumAt(path)?.takeIf { it.game.isNotEmpty() }
            val g = asked?.let { a -> games[a.system]?.firstOrNull { it.path == a.game } } ?: match(name, if (system != null) games[system].orEmpty() else games.values.flatten())
            val id = db.ensure(g?.system ?: system ?: asked?.system ?: "", g?.path ?: asked?.game.orEmpty(), false, path, g?.displayTitle ?: name)
            db.album(id)?.let { runCatching { look(context, it) { true } } }
            changed()
        }
        // Those taken out of the folder.
        for (a in db.albums()) if (!a.own && a.path !in seen && !File(a.path).exists() && File(a.path).parentFile?.isDirectory == true && a.state != 0) { db.remove(a.id); changed() }
        runCatching { SoundKeep.readBack(context, games.values.flatten()) }.onFailure { android.util.Log.w("Soundtracks", "kept music: $it") }
        return seen.size
    }

    /** The files in [dir] can be seen: Android shows a folder as empty to an app that may not read it. */
    fun mayRead(context: Context, dir: File) = android.os.Environment.isExternalStorageManager() || dir.path.startsWith(context.filesDir.parent ?: "?") || "/Android/data/${context.packageName}" in dir.path

    /** The game a soundtrack called [name] belongs to. */
    private fun match(name: String, games: List<Game>): Game? {
        var best: Game? = null; var most = 0.72f
        for (g in games) {
            if (g.missing) continue
            val v = maxOf(alike(name, g.displayTitle), alike(name, g.name))
            if (v > most) { most = v; best = g; if (v == 1f) break }
        }
        return best
    }

    // ---- backup -----------------------------------------------------------------------------------------------------

    /** [keep]: the file from the last time stays beside the new one, with its date. (Not for the backups made by themselves.) */
    fun exportTo(context: Context, dir: File, keep: Boolean = false) {
        runCatching { SoundFinds.exportTo(context, dir) }
        val o = runCatching { db(context).export() }.getOrNull() ?: return
        if (listOf("favourites", "lists", "names", "kinds", "hidden").all { o.optJSONArray(it)?.length() == 0 }) return
        val f = File(dir, LISTS)
        val text = o.toString(1)
        val was = if (f.isFile) f.readText() else null
        if (was == text) return
        // (An older one that holds more, from another phone or before a new install, is kept beside it.)
        fun rows(j: JSONObject) = listOf("favourites", "lists", "names", "kinds", "hidden").sumOf { j.optJSONArray(it)?.length() ?: 0 }
        if (was != null && (keep || runCatching { rows(JSONObject(was)) > rows(o) + 2 }.getOrDefault(false)))
            runCatching { f.copyTo(File(dir, LISTS.removeSuffix(".json") + java.text.SimpleDateFormat(" yyyy-MM-dd HHmm", java.util.Locale.US).format(f.lastModified()) + ".json"), true) }
        f.writeTextSafe(text)
    }
    /** (In older versions this was "soundtracks.json", the name the soundtracks' settings are saved under too.) */
    const val LISTS = "soundtrack-lists.json"

    fun importFrom(context: Context, dir: File) {
        runCatching { SoundFinds.importFrom(context, dir) }
        val f = listOf(LISTS, "soundtracks.json").map { File(dir, it) }.firstOrNull { it.isFile && runCatching { JSONObject(it.readText()).has("favourites") }.getOrDefault(false) } ?: return
        runCatching {
            val games = Library.get(context).db.everything().associate { it.system + "\t" + File(it.path).name to it.path }
            db(context).import(JSONObject(f.readText())) { system, name, own ->
                games[system + "\t" + name] ?: if (own) "/not here yet/$system/$name" else File(File(folder(context), system), name).path
            }
            changed()
        }
    }
}

/** "3:05", "1:02:10". */
fun songTime(seconds: Double): String {
    val s = seconds.toInt().coerceAtLeast(0)
    return if (s >= 3600) "%d:%02d:%02d".format(s / 3600, s / 60 % 60, s % 60) else "%d:%02d".format(s / 60, s % 60)
}
