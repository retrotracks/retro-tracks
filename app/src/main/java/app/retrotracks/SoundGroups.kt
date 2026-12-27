package app.retrotracks

import android.content.Context
import app.retrotracks.music.OpenAlbum
import java.io.File
import kotlin.math.abs

/**
 * One soundtrack for each game. A library can hold a game many times: other regions, revisions, ROM hacks. They
 * all have most of their music in common, so Soundtracks shows the game once: the real game first, then what each of the
 * others has that was not there yet, under its file's name. Nothing is listed twice, and nothing is looked for again:
 * every file keeps its own songs in the database, marked as repeats where they are.
 *
 * Two files are the same game when they have the same title, or when they carry the same game code (a hack keeps the one of
 * the game it was made from) and have music in common: some codes are shared by games that have nothing to do with each
 * other. Two official games of one region with different titles stay two (Pokemon Black and White). A hack that is still
 * alone (many consoles' games carry no code) goes with the game that has most of its music, or whose title its name begins
 * with ("Metroid - Rogue Dawn").
 */
object SoundGroups {
    /** One file's soundtrack, as far as it matters here. */
    class Entry(val id: Long, val system: String, val game: String, val own: Boolean, val path: String, val title: String,
                val family: String, /** 0 not known, 1 an official release, 2 known as a hack or a pirate copy. */ val known: Int,
                /** Some release of this game is known. */ val relative: Boolean, val called: String, val songs: Int,
                /** How many of them have a real name. */ val named: Int = 0, /** Its file is there (or what was kept of its music plays). */ val there: Boolean = true)
    /** A song, for telling repeats: what the reader calls it, its length and how loud it is. */
    class Piece(val id: Long, val album: Long, val part: String, val title: String, val seconds: Double, val gain: Float)
    /** Where an album goes: [lead] shows it (itself: 0), [nth] after it; [hack]: not an official game. */
    class Place(val lead: Long, val nth: Int, val hack: Boolean)

    /** Consoles whose every release is in the music database: with a known game's code but unknown itself, a file is a hack. */
    private val COMPLETE = setOf("n64", "gb", "gbc", "gba", "snes", "sfc")
    /** Consoles whose cartridges are told by a name inside, which other games may share, and not by a code. */
    private val BY_NAME = setOf("snes", "sfc", "gb", "gbc")

    private val HACK = Regex("""(?<!dot )(?<!\.)\bhack\b|\bhacked\b|\[h\d*\w?]|\(pirate\)|\bromhack\b|\[b\d*]""", RegexOption.IGNORE_CASE)
    private val TRANSLATED = Regex("""\[t[+-]?[a-z]{2,}|\(t[+-]?en|translat|[(\[]eng(lish)?\b""", RegexOption.IGNORE_CASE)
    private val OFFICIAL = Regex("""\((USA|World|Europe|Japan|Asia|Australia|Brazil|Canada|China|France|Germany|Italy|Korea|Netherlands|Spain|Sweden|Taiwan|UK|Scandinavia)\b[^)]*\)|\[!]""")
    private val EARLY = Regex("""\((Beta|Proto|Demo|Sample|Kiosk|Possible Proto|Debug)\b""", RegexOption.IGNORE_CASE)

    fun hack(e: Entry): Boolean {
        val file = File(e.path)
        val name = file.nameWithoutExtension
        val folder = file.parentFile?.name.orEmpty()
        return when {
            !e.own -> false
            e.known == 1 -> false
            folder.equals("Hacks", true) || HACK.containsMatchIn(name) -> true
            folder.equals("Translations", true) || TRANSLATED.containsMatchIn(name) -> false
            e.known == 2 -> true
            else -> e.system in COMPLETE && e.relative && !OFFICIAL.containsMatchIn(name)
        }
    }

    private fun region(name: String) = when {
        "(USA" in name || "(U)" in name -> 0; "(World" in name -> 1; "(Europe" in name || "(E)" in name -> 2
        "(Japan" in name || "(J)" in name -> 4; else -> 3
    }

    /** A title without what tells releases apart: tags, a version, an article, spaces and signs. */
    fun plain(title: String): String {
        var t = java.text.Normalizer.normalize(title, java.text.Normalizer.Form.NFD).replace(Regex("""\p{Mn}+"""), "").lowercase()
        t = t.replace(Regex("""\s*[(\[][^)\]]*[)\]]"""), " ").replace("&", " and ").replace(Regex("""[_ ]v\d[\d.]*\w?\s*$"""), " ")
        t = t.replace(Regex("""^(.*?), (the|a|an)\b"""), "$2 $1").replace(Regex("""^\s*(the|a|an)\s+"""), "")
        return t.filter { it.isLetterOrDigit() }
    }

    /** A title's words, without tags and an article: what a hack's name can begin with. */
    private fun words(title: String): List<String> {
        val t = java.text.Normalizer.normalize(title.replace(Regex("""[(\[][^)\]]*[)\]]"""), " "), java.text.Normalizer.Form.NFD).replace(Regex("""[\p{Mn}']+"""), "").lowercase()
        return Regex("[a-z0-9]+").findAll(t.replace(Regex("""^(.*?), (the|a|an)\b"""), "$1")).map { ROMAN[it.value] ?: it.value }.toList().let { if (it.size > 1 && it[0] in setOf("the", "a", "an")) it.drop(1) else it }
    }
    private val ROMAN = mapOf("ii" to "2", "iii" to "3", "iv" to "4", "vi" to "6", "vii" to "7", "viii" to "8", "ix" to "9")
    private val NUMBER = Regex("[0-9]+|[ivx]+")

    private val PLACES = Regex("""USA|World|Europe|Japan|Asia|Australia|Brazil|Canada|China|France|Germany|Italy|Korea|Netherlands|Spain|Sweden|Taiwan|UK|Scandinavia""")
    /** The regions a file's name gives. ("World": all of them.) */
    private fun regions(name: String): Set<String> = Regex("""[(]([^)]*)[)]""").findAll(name).map { it.groupValues[1] }
        .firstOrNull { g -> g.split(", ").all { PLACES.matches(it) } }?.split(", ")?.toSet().orEmpty()

    /** Two releases with one game code but different titles: can they be one game under two names? */
    private fun mayBeOne(a: Entry, b: Entry): Boolean {
        val x = regions(File(a.path).name); val y = regions(File(b.path).name)
        if (x.isEmpty() || y.isEmpty()) return a.known != 1 || b.known != 1
        return "World" !in x && "World" !in y && x.none { it in y }
    }

    private fun same(a: Piece, b: Piece) = abs(a.seconds - b.seconds) < 0.06 && abs(a.gain - b.gain) <= 0.006f * maxOf(a.gain, b.gain, 0.01f)
    private fun near(a: Piece, b: Piece): Boolean {
        if (b.seconds < 3) return false
        val r = a.seconds / b.seconds
        return abs(r - 1) < 0.004 || abs(r - 1.2) < 0.008 || abs(r - 1 / 1.2) < 0.006
    }

    /** How many songs of [a] or [b] (of the one with fewer) the other has too, from 0 to 1. */
    fun inCommon(a: List<Piece>, b: List<Piece>): Double {
        val (few, many) = listOf(a, b).map { l -> l.filter { it.seconds >= 2 } }.sortedBy { it.size }
        if (few.isEmpty()) return 0.0
        val at = many.groupBy { (it.seconds * 10).toInt() }; val named = many.groupBy { it.title }
        return few.count { s -> val k = (s.seconds * 10).toInt(); (k - 1..k + 1).any { i -> at[i]?.any { same(it, s) } == true } || named[s.title]?.any { near(s, it) } == true }.toDouble() / few.size
    }

    /** Which albums belong together, and in which order. [songs]: an album's, asked for only where the titles don't tell. */
    fun places(entries: List<Entry>, songs: (Long) -> List<Piece>): Map<Long, Place> {
        val root = HashMap<Long, Long>()
        fun find(a: Long): Long { var x = a; while (root[x] != x) { root[x] = root[root[x]!!]!!; x = root[x]!! }; return x }
        fun join(a: Long, b: Long) { val x = find(a); val y = find(b); if (x != y) root[maxOf(x, y)] = minOf(x, y) }
        for (e in entries) root[e.id] = e.id
        val hacks = entries.associate { it.id to hack(it) }
        for ((_, l) in entries.groupBy { it.system }) {
            // The same title: the library's, or the one the database has for this very release.
            val titles = HashMap<String, Long>()
            for (e in l) for (t in setOf(plain(e.title), if (e.known == 1) plain(e.called) else "")) {
                if (t.length < 2) continue
                titles.put(t, e.id)?.let { join(it, e.id) }
            }
            // The same game code, and music in common. (A hack may have little left of it.)
            for ((_, code) in l.filter { it.family.isNotEmpty() }.groupBy { it.family }) {
                if (code.size < 2) continue
                val firsts = ArrayList<Entry>()
                for (e in code.sortedWith(compareBy<Entry>({ hacks[it.id] == true }, { it.known != 1 }).thenByDescending { it.songs })) {
                    if (firsts.any { find(it.id) == find(e.id) }) continue
                    val altered = hacks[e.id] == true
                    val to = firsts.filter { altered || mayBeOne(it, e) }.map { it to inCommon(songs(it.id), songs(e.id)) }.maxByOrNull { it.second }
                    val enough = if (!altered || e.system in BY_NAME) 0.3 else if (e.songs < 3) 0.0 else 1.0 / e.songs
                    if (to != null && to.second >= enough) join(to.first.id, e.id) else firsts += e
                }
            }
            // A hack that is still alone (NES and Genesis games carry no code): the game that has most of its songs, if that is
            // a good part of them, else the one whose whole title its name begins with (the longest; "Zelda 2" is not "Zelda").
            val alone = l.groupingBy { find(it.id) }.eachCount()
            // (Not pirate games: they are games of their own that borrowed the music.)
            val lost = l.filter { hacks[it.id] == true && alone[find(it.id)] == 1 && !File(it.path).name.contains("(pirate", true) }
            if (lost.isEmpty()) continue
            val titled = HashMap<List<String>, Long>()
            for (e in l) if (hacks[e.id] != true) for (t in setOf(e.title, if (e.known == 1) e.called else "")) words(t).let { if (it.sumOf(String::length) >= 5) titled.putIfAbsent(it, e.id) }
            // ("Zelda II - The Adventure of Link" is also "Zelda II", which "Zelda 2 Redux" begins with.)
            for (e in l) if (hacks[e.id] != true && " - " in e.title) words(e.title.substringBefore(" - ")).let { if (it.size > 1 && NUMBER.matches(it.last())) titled.putIfAbsent(it, e.id) }
            fun named(e: Entry): Long? {
                val w = words(File(e.path).nameWithoutExtension)
                return (w.size - 1 downTo 1).firstNotNullOfOrNull { n -> if (NUMBER.matches(w[n])) null else titled[w.take(n)] }
            }
            val at = HashMap<Int, ArrayList<Piece>>()
            for (e in l) if (hacks[e.id] != true) for (s in songs(e.id)) if (s.seconds >= 5) at.getOrPut((s.seconds * 10).toInt()) { ArrayList(2) } += Piece(s.id, e.id, "", "", s.seconds, s.gain)
            for (e in lost) {
                val own = songs(e.id).filter { it.seconds >= 5 }
                val hits = HashMap<Long, Int>()
                for (s in own) { val k = (s.seconds * 10).toInt(); (k - 1..k + 1).flatMap { i -> at[i].orEmpty().filter { same(it, s) } }.map { it.album }.toSet().forEach { hits.merge(it, 1, Int::plus) } }
                val best = hits.maxWithOrNull(compareBy({ it.value }, { -it.key }))
                if (best != null && best.value >= 3 && best.value >= own.size * 0.3) join(best.key, e.id) else named(e)?.let { join(it, e.id) }
            }
        }
        val out = HashMap<Long, Place>()
        for ((_, group) in entries.groupBy { find(it.id) }) {
            // (A game that is gone never stands before one that is there: its songs could not play.)
            val order = group.sortedWith(compareBy<Entry>({ !it.there }, { hacks[it.id] == true }, { it.own && it.known != 1 && it.family.isNotEmpty() },
                { EARLY.containsMatchIn(File(it.path).name) }, { region(File(it.path).name) }).thenByDescending { it.named }.thenBy { if (OFFICIAL.containsMatchIn(File(it.path).name.replace("[!]", ""))) 0 else 1 }.thenByDescending { if (hacks[it.id] == true) 0 else it.songs }.thenBy { File(it.path).name.lowercase() })
            order.forEachIndexed { i, e -> out[e.id] = Place(if (i == 0) 0 else order[0].id, i, hacks[e.id] == true) }
        }
        return out
    }

    /** The songs of a group's [albums] (in their order) that were there before: as long and as loud as another, or as an
     *  other region's release plays the same song (its name and nearly its length; 50 pictures a second instead of 60). */
    fun repeats(albums: List<List<Piece>>): Set<Long> {
        val out = HashSet<Long>()
        val there = HashMap<Int, MutableList<Piece>>()
        val named = HashMap<String, MutableList<Piece>>()
        albums.forEachIndexed { i, songs ->
            for (s in songs) {
                val at = (s.seconds * 10).toInt()
                if (i > 0 && ((at - 1..at + 1).any { k -> there[k]?.any { same(it, s) } == true } || named[s.title]?.any { near(s, it) } == true)) { out += s.id; continue }
                there.getOrPut(at) { ArrayList(2) } += s
            }
            for (s in songs) if (s.id !in out) named.getOrPut(s.title) { ArrayList(2) } += s
        }
        return out
    }

    @Volatile private var busy = false
    private var done = 0L
    /** Something was looked through, hidden or removed: the groups are worked out again when a page asks ([refresh]). */
    fun stale(context: Context) { Soundtracks.prefs(context).edit().putBoolean("groups_stale", true).apply() }

    /**
     * Brings the groups up to date, in the background: first what is not known yet of files looked through by an older version
     * (their game code: each file is opened, which takes a moment for a cartridge), then the grouping.
     */
    fun refresh(context: Context) {
        val app = context.applicationContext
        // (While games are being looked through, not after every one.)
        if (busy || (Soundtracks.running && android.os.SystemClock.elapsedRealtime() - done < 12000)) return
        busy = true
        kotlin.concurrent.thread(name = "soundtrack groups", priority = Thread.MIN_PRIORITY) {
            try {
                val db = Soundtracks.db(app)
                val built = runCatching { app.packageManager.getPackageInfo(app.packageName, 0).lastUpdateTime }.getOrDefault(0L).toString() + "/" + SoundBase.info(app).version
                val fresh = Soundtracks.prefs(app).getString("groups_known", "") != built
                val todo = if (Soundtracks.running) emptyList() else db.unidentified()
                if (todo.isEmpty() && !fresh && !Soundtracks.prefs(app).getBoolean("groups_stale", true)) return@thread
                Soundtracks.prefs(app).edit().putBoolean("groups_stale", false).putString("groups_known", built).apply()
                val began = android.os.SystemClock.elapsedRealtime()
                if (fresh) runCatching { db.knowAgain() }.onFailure { android.util.Log.w("Soundtracks", "groups: what the database knows: $it") }
                db.arrange()
                android.util.Log.i("Soundtracks", "groups worked out in ${android.os.SystemClock.elapsedRealtime() - began} ms, ${todo.size} files to identify")
                Soundtracks.changed()
                var last = android.os.SystemClock.elapsedRealtime()
                for (e in todo) {
                    if (Soundtracks.running) { stale(app); break }  // (the scan notes it itself, and asks again when it is done)
                    identify(app, e.first, e.second)
                    if (android.os.SystemClock.elapsedRealtime() - last > 8000) { db.arrange(); Soundtracks.changed(); last = android.os.SystemClock.elapsedRealtime() }
                }
                if (todo.isNotEmpty()) { db.arrange(); Soundtracks.changed() }
            } catch (t: Throwable) { android.util.Log.w("Soundtracks", "groups: $t") } finally { done = android.os.SystemClock.elapsedRealtime(); busy = false }
        }
    }

    /** Notes which game the file at [path] is. */
    private fun identify(context: Context, album: Long, path: String) {
        val file = File(path)
        // (A game of several discs is told by its first.)
        val part = if (file.extension.equals("m3u", true)) runCatching { file.readLines().map { it.trim() }.firstOrNull { it.isNotEmpty() && !it.startsWith("#") }?.let { File(file.parentFile, it).path } }.getOrNull() else path
        val said = part?.takeIf { File(it).isFile }?.let { p -> runCatching { OpenAlbum.open(p) {}?.use { it.release() } }.getOrNull() }
        Soundtracks.db(context).setRelease(album, said ?: listOf("", "", "", "", "0", "0", ""))
    }
}
