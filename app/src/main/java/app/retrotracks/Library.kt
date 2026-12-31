package app.retrotracks

import android.content.Context
import android.os.Environment
import kotlinx.coroutines.flow.MutableStateFlow
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import kotlin.concurrent.thread

/** A console of consoles.json. */
class ConsoleEntry(val id: String, val name: String, /** Its maker. */ val group: String, val extensions: List<String>, val folders: List<String>,
                   /** Its names in the libretro collections: where the box art is filed. */ val databases: List<String>, /** Its place in the list's own order. */ val place: Int)

object Catalogue {
    @Volatile private var list: List<ConsoleEntry>? = null
    @Volatile private var byId: Map<String, ConsoleEntry> = emptyMap()
    @Volatile private var byName: Map<String, ConsoleEntry> = emptyMap()

    fun load(context: Context): List<ConsoleEntry> = list ?: synchronized(this) {
        list ?: read(context).also { l ->
            byId = l.associateBy { it.id }
            val m = HashMap<String, ConsoleEntry>()
            fun put(name: String, c: ConsoleEntry) { val p = Soundtracks.plain(name); m.putIfAbsent(p, c); m.putIfAbsent(p.replace(" ", ""), c) }
            for (c in l) { put(c.id, c); put(c.name, c); c.folders.forEach { put(it, c) } }
            for ((name, id) in ALIASES) byId[id]?.let { put(name, it) }
            byName = m
            list = l
        }
    }

    private fun read(context: Context): List<ConsoleEntry> {
        val systems = JSONObject(context.assets.open("consoles.json").use { it.readBytes().decodeToString() }).getJSONArray("systems")
        fun JSONArray?.texts() = this?.let { a -> (0 until a.length()).map { a.optString(it) } }.orEmpty()
        return (0 until systems.length()).map { i ->
            val o = systems.getJSONObject(i)
            ConsoleEntry(o.getString("id"), o.getString("name"), o.optString("group"), o.optJSONArray("extensions").texts().map { it.lowercase() } + if (o.getString("id") == "lynx") listOf("lyx") else emptyList(),  // (.lyx: a cartridge without the head)
                o.optJSONArray("folders").texts(), o.optJSONArray("databases").texts(), i)
        }
    }

    fun of(context: Context, id: String): ConsoleEntry? { load(context); return byId[id] }

    /** What people call their console folders, beyond the list's own names. */
    private val ALIASES = mapOf("gen" to "genesis", "megadrive" to "genesis", "mega drive" to "genesis", "sega genesis" to "genesis", "md" to "genesis",
        "ps1" to "psx", "ps" to "psx", "psone" to "psx", "playstation" to "psx", "playstation 1" to "psx", "ps2" to "ps2", "playstation 2" to "ps2", "playstation 3" to "ps3",
        "ds" to "nds", "nintendo ds" to "nds", "3ds" to "n3ds", "nintendo 3ds" to "n3ds", "mame" to "arcade", "fbneo" to "arcade", "vita" to "psvita",
        "ps vita" to "psvita", "playstation vita" to "psvita", "gamecube" to "gc", "ngc" to "gc", "wii u" to "wiiu", "pc engine" to "pce", "turbografx 16" to "pce",
        "turbografx" to "pce", "sega cd" to "segacd", "sega 32x" to "32x", "genesis 32x" to "32x", "mega drive 32x" to "32x", "megadrive 32x" to "32x", "sega genesis 32x" to "32x", "mega cd" to "segacd", "mcd" to "segacd", "master system" to "sms", "game gear" to "gg", "game boy" to "gb", "gameboy" to "gb",
        "game boy color" to "gbc", "gameboy color" to "gbc", "game boy advance" to "gba", "gameboy advance" to "gba", "super nintendo" to "snes",
        "super nes" to "snes", "super famicom" to "snes", "sfc" to "snes", "famicom" to "nes", "fc" to "nes", "nintendo" to "nes", "nintendo 64" to "n64", "xbox 360" to "xbox360",
        "x360" to "xbox360", "nintendo switch" to "switch", "ns" to "switch", "neo geo" to "neogeo", "neo geo cd" to "neocd", "sega saturn" to "saturn", "ss" to "saturn",
        "sega dreamcast" to "dreamcast", "dc" to "dreamcast", "playstation portable" to "psp", "pokemon mini" to "pokemini", "virtual boy" to "vb")

    /** The console a folder called [folder] holds ("Game Cube", "Gen", "XBOX 360", "psx"...), or null. */
    fun ofFolder(context: Context, folder: String): ConsoleEntry? {
        load(context)
        // "Nintendo - Game Boy Advance", as the game lists name their folders.
        for (n in listOf(folder, folder.substringAfter(" - "))) {
            val p = Soundtracks.plain(n)
            (byName[p] ?: byName[p.replace(" ", "")] ?: byName[p.removeSuffix(" roms").removeSuffix(" games").trim()])?.let { return it }
        }
        return null
    }
}

/** A game of the collection. [name]: its file's name without the ending. */
data class Game(val system: String, val path: String, val name: String, val displayTitle: String, val year: Int = 0, val missing: Boolean = false) {
    val title get() = displayTitle
    val fileName get() = name
    val id: Long = run { var h = -0x340d631b7bdddcdbL; for (c in path) { h = h xor c.code.toLong(); h *= 0x100000001b3L }; h and Long.MAX_VALUE }
}

/** A folder of the collection and the console its games are for. */
class GameFolder(val dir: File, val console: ConsoleEntry?, /** The user said which console (or that it is to be left out). */ val chosen: Boolean, val leftOut: Boolean) {
    /** Its games' music can be read. */
    val readable get() = console != null && !leftOut && console.id in Soundtracks.OWN
}

/**
 * The games of the collection: the folders the user pointed at, each console folder in them matched with the console
 * list by its name. The collection is only ever read: nothing in it is written, moved or deleted.
 */
class LibraryDb(private val context: Context) {
    private val prefs = context.getSharedPreferences("library", Context.MODE_PRIVATE)
    private val cache = File(context.filesDir, "library.json")
    @Volatile private var games: List<Game> = emptyList()
    @Volatile private var byPath: Map<String, Game> = emptyMap()
    @Volatile private var byId: Map<Long, Game> = emptyMap()
    private fun set(l: List<Game>) { byPath = l.associateBy { it.path }; byId = l.associateBy { it.id }; games = l }

    /** The list as it was last time, until the folders are read again. Takes a moment with ten thousand games: never on the main thread. */
    @Synchronized fun load() { if (games.isEmpty()) set(read()) }

    fun everything(): List<Game> = games
    fun gameByPath(path: String): Game? = byPath[path]
    fun game(id: Long): Game? = byId[id]

    private fun read(): List<Game> = runCatching {
        if (!cache.isFile) return emptyList()
        val a = JSONArray(cache.readText())
        (0 until a.length()).map { a.getJSONArray(it).let { o -> Game(o.getString(0), o.getString(1), o.getString(2), o.getString(3)) } }
    }.getOrDefault(emptyList())

    /** The collection's folders. */
    fun roots(): List<File> = prefs.getString("folders", "").orEmpty().split('\n').filter { it.isNotEmpty() }.map(::File)
    fun setRoots(folders: List<File>) {
        val l = folders.map { it.path.trimEnd('/') }.distinct()
        // (What was said about a folder that is no longer among them is forgotten: added again, it starts afresh.)
        val said = said().filterKeys { k -> l.any { k == it || k.startsWith("$it/") } }
        prefs.edit().putString("folders", l.joinToString("\n")).putString("consoles", said.entries.joinToString("\n") { it.key + "\t" + it.value }).apply()
    }

    internal fun said(): Map<String, String> = prefs.getString("consoles", "").orEmpty().split('\n').filter { '\t' in it }.associate { it.substringBefore('\t') to it.substringAfter('\t') }
    /** Says which console [dir] is for ([console] null: found by its name again; "": left out). */
    fun setConsole(dir: File, console: String?) {
        val m = said().toMutableMap()
        if (console == null) m.remove(dir.path) else m[dir.path] = console
        prefs.edit().putString("consoles", m.entries.joinToString("\n") { it.key + "\t" + it.value }).apply()
    }

    /** The same for several, after a new install: what is said here already stays. */
    fun setConsoles(them: Map<String, String>) {
        val l = roots().map { it.path }
        val m = them.filterKeys { k -> l.any { k == it || k.startsWith("$it/") } } + said()
        prefs.edit().putString("consoles", m.entries.joinToString("\n") { it.key + "\t" + it.value }).apply()
    }

    /** The console folders of the collection, with the console each was matched with. */
    fun folders(): List<GameFolder> {
        val said = said()
        fun entry(dir: File): GameFolder {
            val own = said[dir.path]
            return if (own != null) GameFolder(dir, Catalogue.of(context, own), true, own.isEmpty()) else GameFolder(dir, Catalogue.ofFolder(context, dir.name), false, false)
        }
        // A folder is one console's (".../GBA"), or holds a folder for each console, perhaps by maker (".../Nintendo/GBA").
        fun look(dir: File, depth: Int): List<GameFolder> {
            if (said[dir.path] != null) return listOf(entry(dir))
            val inside = dir.listFiles().orEmpty()
            val subs = inside.filter { it.isDirectory && !skipped(it.name) }.sortedBy { it.name.lowercase() }
            val own = Catalogue.ofFolder(context, dir.name)
            val many = subs.count { Catalogue.ofFolder(context, it.name) != null } >= 2
            if (own != null && !many) return listOf(entry(dir))
            if (depth > 0 && (!many || depth > 2)) return listOf(entry(dir))
            // (Games of its own beside them: "Genesis" with a "32X" in it, or a folder that has to be told what it holds.)
            val loose = inside.any { f -> f.isFile && f.length() > 1024 && f.extension.lowercase().let { e -> if (own != null) e in own.extensions else e in ANY_GAME } }
            return (if (loose) listOf(entry(dir)) else emptyList()) + subs.flatMap { look(it, depth + 1) }
        }
        return roots().filter { it.isDirectory }.flatMap { look(it, 0) }.distinctBy { it.dir.path }
    }

    /** Reads the folders again. Returns how many games there are. */
    @Synchronized fun refresh(): Int {
        val found = LinkedHashMap<String, Game>()
        if (games.isEmpty()) set(read())
        // (A card that is out, or no leave to read files: its games stay in the list until it can be looked at again.)
        val shut = roots().filter { !mayRead() || it.listFiles() == null }
        for (g in games) if (shut.any { g.path.startsWith(it.path + "/") }) found[g.path] = g
        val folders = folders()
        val own = folders.map { it.dir.path }.toSet()
        for (f in folders) {
            if (!f.readable) continue
            runCatching { if (f.console!!.id == "switch") switchGames(f.dir, found) else walk(f.dir, f.console, 0, found, own) }
                .onFailure { android.util.Log.w("Library", "${f.dir}: $it") }
        }
        set(found.values.sortedWith(compareBy({ it.system }, { it.displayTitle.lowercase() })))
        runCatching { cache.writeTextSafe(JSONArray().apply { for (g in games) put(JSONArray().put(g.system).put(g.path).put(g.name).put(g.displayTitle)) }.toString()) }
        return games.size
    }

    /** Switch games: a game, its update and its DLC in files of their own are one game. */
    private fun switchGames(dir: File, into: MutableMap<String, Game>) {
        for (e in SwitchFiles.scan(dir).games) into[e.file.path] = Game("switch", e.file.path, e.file.nameWithoutExtension, cleanTitle(e.title))
    }

    /** [own]: the folders that are looked through by themselves. */
    private fun walk(dir: File, c: ConsoleEntry, depth: Int, into: MutableMap<String, Game>, own: Set<String>) {
        val all = dir.listFiles() ?: return
        // Games that are folders: an unpacked PS3 disc, an unpacked Wii U game.
        val names = all.filter { it.isDirectory }.map { it.name.lowercase() }.toSet()
        if (depth > 0 && ((c.id == "ps3" && "ps3_game" in names) || (c.id == "wiiu" && names.containsAll(listOf("code", "content", "meta"))))) {
            into[dir.path] = Game(c.id, dir.path, dir.name, cleanTitle(dir.name))
            return
        }
        val files = all.filter { it.isFile && !it.name.startsWith(".") }
        val endings = files.map { it.extension.lowercase() }.toSet()
        // The discs an .m3u lists, and the .bin files beside a .cue, are parts of a game, not games.
        val parts = HashSet<String>()
        for (f in files) if (f.extension.equals("m3u", true)) runCatching {
            f.readLines().map { it.trim() }.filter { it.isNotEmpty() && !it.startsWith("#") }.forEach { parts += it.lowercase().replace('\\', '/').substringAfterLast('/') }
        }
        for (f in files) {
            val e = f.extension.lowercase()
            if ((e !in c.extensions && !(e == "zip" && zipped(c))) || f.name.lowercase() in parts || !Soundtracks.reads(c.id, f.path)) continue
            if (e in PART_ENDINGS && ("cue" in endings || "gdi" in endings || "ccd" in endings) && "cue" in c.extensions) continue
            // (A list of discs or a cue sheet is a few lines long; anything else that small is no game.)
            if (e !in LISTS && f.length() < 1024) continue
            val name = f.nameWithoutExtension
            if (name.lowercase() in NOT_GAMES || name.lowercase().endsWith("bios")) continue
            into[f.path] = Game(c.id, f.path, name, cleanTitle(name))
        }
        if (depth < 4) for (d in all) if (d.isDirectory && !skipped(d.name) && d.path !in own) walk(d, c, depth + 1, into, own)
    }

    /** Folders on this device that look like a collection: with folders in them named after consoles. */
    fun suggestions(): List<Pair<File, List<ConsoleEntry>>> {
        val tops = ArrayList<File>()
        tops += Environment.getExternalStorageDirectory()
        // (Memory cards and USB drives: /storage/1234-5678.)
        context.getExternalFilesDirs(null).filterNotNull().forEach { f -> f.path.substringBefore("/Android/").takeIf { it != f.path }?.let { p -> if (tops.none { it.path == p }) tops += File(p) } }
        val out = ArrayList<Pair<File, List<ConsoleEntry>>>()
        // (A folder with games in it, or with folders that have some: another app's own folders are often named after consoles too.)
        fun holdsGames(dir: File, c: ConsoleEntry, depth: Int): Boolean = dir.listFiles().orEmpty().take(400).let { l ->
            l.any { it.isFile && (it.extension.lowercase() in c.extensions || (it.extension.equals("zip", true) && zipped(c))) && it.length() > 1024 } ||
                (depth < 1 && l.any { it.isDirectory && !skipped(it.name) && holdsGames(it, c, depth + 1) })
        }
        fun consoles(dir: File) = dir.listFiles { f -> f.isDirectory && !skipped(f.name) }.orEmpty()
            .mapNotNull { d -> Catalogue.ofFolder(context, d.name)?.takeIf { it.id in Soundtracks.OWN && holdsGames(d, it, 0) } }.distinct()
        fun look(dir: File, depth: Int) {
            val c = consoles(dir)
            if (c.size >= 2) { out += dir to c; return }
            if (depth < 2) for (d in dir.listFiles { f -> f.isDirectory }.orEmpty()) if (!skipped(d.name) && d.name != "Android") look(d, depth + 1)
        }
        for (t in tops) look(t, 0)
        return out.sortedByDescending { it.second.size }
    }

    companion object {
        private val LISTS = setOf("m3u", "cue", "gdi", "ccd")
        /** Endings that say "a game", whatever the folder is called. */
        private val ANY_GAME = setOf("nes", "fds", "sfc", "smc", "gb", "gbc", "gba", "vb", "z64", "n64", "v64", "ndd", "nds", "3ds", "cci", "rvz", "gcm", "wbfs", "wua", "wux", "nsp", "xci", "nsz", "xcz",
            "iso", "chd", "cue", "gdi", "cso", "pbp", "pkg", "md", "gen", "smd", "sms", "gg", "sg", "32x", "pce", "ngp", "ngc", "ws", "wsc", "xiso", "zip")
        private val DISCS = setOf("iso", "chd", "cue", "gdi", "cso", "rvz", "xci", "nsp", "pkg", "wua", "wud")
        /** Cartridge games are often kept zipped (the 32X has a few on disc as well), and so are the discs of a few consoles. */
        private fun zipped(c: ConsoleEntry) = c.extensions.none { it in DISCS } || c.id in setOf("3do", "cdi", "cd32", "cdtv", "dos", "32x")
        private val PART_ENDINGS = setOf("bin", "img", "sub", "raw", "wav", "ogg", "ape", "flac")
        private val NOT_GAMES = setOf("gba_bios", "bios", "scph1001", "scph5501", "scph7001", "syscard3")
        private val SKIP = setOf("saves", "save", "sav", "savestates", "sstates", "states", "memcards", "memcard", "bios", "snap", "snaps", "screenshots", "docs",
            "plugins", "patches", "themes", "cheats", "shaders", "system volume information", "\$recycle.bin", "media", "downloaded_media", "manuals", "covers",
            "boxart", "videos", "nand", "mlc01", "cache", "config", "logs", "lost.dir",
            "soundtracks", "soundtrack", "music")
        fun skipped(name: String) = name.startsWith(".") || name.lowercase() in SKIP

        /** A game's name from its file's: "0095 - Advance Wars (U)(1.0)" and "Legend of Zelda, The (USA)" read as titles. */
        fun cleanTitle(name: String): String {
            var t = name.replace(Regex("""^\d{4}\s*-\s+"""), "").replace(Regex("""\s*[(\[][^)\]]*[)\]]"""), "").replace('_', ' ').replace(Regex("\\s+"), " ").trim()
            Regex("""^(.*?), (The|A|An)\b(.*)$""").find(t)?.let { m -> t = (m.groupValues[2] + " " + m.groupValues[1] + m.groupValues[3]).trim() }
            return t.ifEmpty { name }
        }
    }
}

class Library private constructor(val db: LibraryDb) {
    /** Goes up when the folders were read again. */
    val version = MutableStateFlow(0)
    /** The folders are being read. */
    val reading = MutableStateFlow(false)

    private val again = java.util.concurrent.atomic.AtomicBoolean()

    /**
     * Reads the folders once after the app was updated: it may know more consoles then. Otherwise the list stays as it was
     * until the user scans, or changes the folders.
     */
    fun afterUpdate(context: Context) { if (Soundtracks.prefs(context).getInt("folders_read_by", 0) != BuildConfig.VERSION_CODE) refresh(context) }

    /** Reads the folders again and waits for it: what is scanned then are the games that are there now. Not for the screen's thread. */
    fun now(context: Context): List<Game> {
        val done = java.util.concurrent.CountDownLatch(1)
        refresh(context) { done.countDown() }
        // (Being read already: that will do.)
        while (reading.value && !done.await(100, java.util.concurrent.TimeUnit.MILLISECONDS)) Unit
        return db.everything()
    }

    /** Reads the folders again in the background (names only; music is looked for when the user starts a scan). */
    fun refresh(context: Context, then: (Int) -> Unit = {}) {
        // (Changed while they were being read: once more afterwards.)
        if (!reading.compareAndSet(false, true)) { again.set(true); return }
        thread(name = "library") {
            var n: Int
            do {
                again.set(false)
                n = runCatching { db.refresh() }.onFailure { Jobs.note(context, "The folders could not be read: $it") }.getOrDefault(0)
                runCatching { Soundtracks.db(context).let { s -> s.present(db.everything().map { it.path }.toSet()) { a -> SoundKeep.bytes(context, a) > 0 } } }
            } while (again.get())
            Soundtracks.prefs(context).edit().putInt("folders_read_by", BuildConfig.VERSION_CODE).apply()
            reading.value = false
            version.value++
            then(n)
            if (again.getAndSet(false)) refresh(context)
        }
    }

    /** The list as it was last time, read in the background. */
    private fun load(context: Context) = thread(name = "library-start") {
        db.load(); version.value++
        // (And the lists the first page shows.)
        runCatching { SoundLists.games(context, null, false) }
    }

    companion object {
        @Volatile private var opened: Library? = null
        fun get(context: Context): Library = opened ?: synchronized(this) { opened ?: Library(LibraryDb(context.applicationContext)).also { opened = it; it.load(context.applicationContext) } }
    }
}
