package app.retrotracks

import android.content.Context
import android.content.Intent
import android.net.Uri
import app.retrotracks.music.MusicNative
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * The phone's part of the database of games' music (music/src/main/cpp/readers/solutions.h): where in a game its songs
 * lie and how they are read. Retro Tracks is built with one; what this phone finds beyond it is kept here, can be shared
 * as one text file, and the finds of others are taken in the same way.
 */
object SoundFinds {
    const val COLUMNS = "print\tconsole\tserial\ttitle\tmusic\tsounds\twhere\tnote\tregion\tlanguages\tversion\tdisc\tfamily\tids\tname\tformats"
    private const val MOST = 64L shl 20

    class Counts(val built: Int, val mine: Int, val others: Int, val moves: Int)

    private fun mine(context: Context): File { flush(context); return File(context.filesDir, "music-finds.txt") }
    private fun others(context: Context) = File(context.filesDir, "music-finds-others.txt")
    // (A game has one line; of the songs moved by hand each has its own.)
    private fun key(l: String) = if (l[0] == '@') l else l.substringBefore('\t')
    private fun rows(f: File): LinkedHashMap<String, String> {
        val all = LinkedHashMap<String, String>()
        runCatching { if (f.isFile) f.forEachLine { l -> if (l.length > 16 && l[0] != '#') all[key(l)] = l } }
        return all
    }
    private fun write(f: File, rows: Map<String, String>) = f.writeTextSafe("# $COLUMNS\n" + rows.values.joinToString("\n", postfix = "\n"))

    @Volatile private var loaded = false

    /** Hands the reader what is known beyond the app's own database. Once, before the first look. */
    @Synchronized fun load(context: Context) {
        if (loaded) return
        loaded = true
        SoundBase.info(context)
        found += rows(mine(context)).keys
        for (f in listOf(mine(context), others(context))) runCatching { if (f.isFile && f.length() < MOST) MusicNative.addSolutions(f.readBytes()) }
    }

    private val release = Regex("""^[^()]+( \([^()]{2,40}\))+$""")
    private val tongues = Regex("""[A-Z][a-z](-[A-Z][A-Za-z]+)?([,+][A-Z][a-z](-[A-Z][A-Za-z]+)?)*""")

    /** The games this phone found by itself: the database in use may know them only from here. */
    fun isMine(print: String) = print in found
    private val found = java.util.concurrent.ConcurrentHashMap.newKeySet<String>()

    /** The database's lines of the games this phone found, by print. */
    fun lines(context: Context): Map<String, String> = rows(mine(context))

    /** What a look at the game file [part] found, as a line of the database; null when there is nothing to it. */
    fun lineOf(album: Soundtrack, part: String, line: String): String? {
        val v = line.split('\t').toMutableList()
        while (v.size < 16) v.add("")
        if (v[0].length != 16) return null
        if (v[1].isEmpty()) v[1] = album.system.filter { it.isLetterOrDigit() }.lowercase().take(12)
        fun clean(s: String) = s.map { if (it.isISOControl() || it == '<' || it == '>') ' ' else it }.joinToString("").trim().take(200)
        v[3] = clean(album.title)
        // The name of the file only where it is a release's own, "Title (USA) (En,Fr) (Disc 2)": nothing personal is kept.
        val name = File(part).name.substringBeforeLast('.')
        if (release.matches(name)) {
            v[14] = clean(name)
            for (m in Regex("""\(([^()]*)\)""").findAll(name)) {
                val inside = m.groupValues[1]
                if (inside.startsWith("Disc ") || inside.startsWith("Disk ")) v[11] = inside.drop(5)
                else if (tongues.matches(inside)) v[9] = inside
            }
        }
        return v.take(16).joinToString("\t")
    }

    /** Keeps what a look found, when the database did not know it. */
    @Synchronized fun keep(context: Context, album: Soundtrack, part: String, line: String) {
        val full = lineOf(album, part, line) ?: return
        val v = full.split('\t')
        if (v[4] == "0") return
        if (MusicNative.addSolutions(full.toByteArray()) <= 0) return
        // (Several games are looked at at once, thousands one after the other: the file is written once in a while.)
        synchronized(this) {
            fresh[v[0]] = full; found += v[0]
            if (android.os.SystemClock.elapsedRealtime() - wrote > 20_000) flush(context)
        }
    }
    private val fresh = LinkedHashMap<String, String>()
    private var wrote = 0L

    /** Writes what [keep] still holds: when a look ends, and before the file is read. */
    fun flush(context: Context) = synchronized(this) {
        if (fresh.isEmpty()) return@synchronized
        val rows = rows(File(context.filesDir, "music-finds.txt"))
        rows += fresh
        write(File(context.filesDir, "music-finds.txt"), rows)
        fresh.clear()
        wrote = android.os.SystemClock.elapsedRealtime()
    }

    /** The songs moved between Music and Sounds on this phone, as lines for the database. */
    private fun moves(context: Context) = Soundtracks.db(context).moves { a -> File(a.path).name.substringBeforeLast('.').takeIf { release.matches(it) } ?: a.title }

    /** Slow the first time (the database is unpacked). */
    fun counts(context: Context): Counts {
        val n = MusicNative.solutionCounts()
        return Counts(n[0], rows(mine(context)).size, rows(others(context)).size, moves(context).size)
    }

    /** One text file with everything this phone found, in the phone's Download folder; null when there is nothing. */
    fun write(context: Context): File? {
        val rows = rows(mine(context))
        val moves = moves(context)
        if (rows.isEmpty() && moves.isEmpty()) return null
        val dir = android.os.Environment.getExternalStoragePublicDirectory(android.os.Environment.DIRECTORY_DOWNLOADS).apply { mkdirs() }
        val f = File(dir, "Retro Tracks music finds ${SimpleDateFormat("yyyy-MM-dd", Locale.US).format(Date())}.txt")
        val part = File(dir, ".${f.name}.part")
        part.writeText("# Retro Tracks music finds: where the music lies in ${rows.size} games, and how it is read.\n" +
            "# It holds numbers and places only: no music, no part of a game, nothing about the person who made it.\n" +
            "# In Retro Tracks: Settings, Shared music finds.\n# $COLUMNS\n" +
            (rows.values + moves).joinToString("\n", postfix = "\n"))
        // (One from earlier today stays: this one gets a number.)
        return SongFiles.settle(part, f)?.file
    }

    fun share(context: Context, f: File) {
        val send = Intent(Intent.ACTION_SEND).setType("text/plain").putExtra(Intent.EXTRA_STREAM, GameMedia.uri(context, f)).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        context.startActivity(Intent.createChooser(send, f.name).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
    }

    /** Takes in someone's file: how many games it tells something new about, or null when it is no such file. */
    @Synchronized fun add(context: Context, from: Uri): Int? {
        val bytes = context.contentResolver.openInputStream(from)?.use { input ->
            val out = java.io.ByteArrayOutputStream()
            val block = ByteArray(1 shl 16)
            while (true) { val n = input.read(block); if (n < 0) break; out.write(block, 0, n); if (out.size() > MOST) return null }
            out.toByteArray()
        } ?: return null
        val lines = String(bytes).lineSequence().map { it.trimEnd('\r') }.filter { it.length > 16 && it[0] != '#' && (it[16] == '\t' || it.startsWith("@move\t")) }.toList()
        if (lines.isEmpty()) return null
        load(context)
        val rows = rows(others(context))
        var n = 0
        for (l in lines) if (MusicNative.addSolutions(l.toByteArray()) > 0) { rows[key(l)] = l; n++ }
        if (n > 0) write(others(context), rows)
        return n
    }

    @Synchronized fun forgetOthers(context: Context) {
        others(context).delete()
        MusicNative.forgetSolutions()
        loaded = false
        load(context)
    }

    // ---- backup: they come along with the soundtracks' own file ------------------------------------------------------

    fun exportTo(context: Context, dir: File) {
        val moves = moves(context)
        if (moves.isNotEmpty()) File(dir, "music-moves.txt").let { to -> val text = moves.joinToString("\n", postfix = "\n"); if (!to.isFile || to.readText() != text) to.writeTextSafe(text) }
        for (f in listOf(mine(context), others(context))) if (f.isFile) File(dir, f.name).let { to -> if (!to.isFile || to.readText() != f.readText()) to.writeTextSafe(f.readText()) }
    }

    @Synchronized fun importFrom(context: Context, dir: File) {
        for (f in listOf(mine(context), others(context))) {
            val from = File(dir, f.name).takeIf { it.isFile && it.length() < MOST } ?: continue
            write(f, rows(from) + rows(f))
        }
        loaded = false
    }
}
