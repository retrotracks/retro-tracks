package app.retrotracks

import java.io.File

/**
 * Nintendo Switch files in a ROM folder, sorted by what they are. Dumps are usually named with their title ID in
 * brackets ("Kirby Fighters 2 [0100227010460000] [USA] [v0].nsp"): a base game's ID ends in 000, its update's in 800,
 * DLC in anything else. A file with no ID in its name says it in its ticket's name. Only base games (and files whose
 * ID can't be told) join the library, each game once: of several files of one game, the one holding the newest
 * version and the most DLC. Updates and DLC are offered for installing in Switch settings, and are read with their
 * game for its music.
 */
object SwitchFiles {
    val EXTENSIONS = setOf("nsp", "xci", "nsz", "xcz", "nro")

    enum class Kind { GAME, UPDATE, DLC }

    data class Entry(val file: File, val title: String, val titleId: String?, val kind: Kind) {
        /** The base game's title ID this update or DLC belongs to. */
        val baseId: String? get() = titleId?.let { baseOf(it) }
        /** The version its name gives ("[v65536]"), 0 when none. */
        val version: Long get() = versionOf(file.name)
    }

    /** [hidden]: other files of games already in [games] (an older copy, the same game compressed). */
    data class Found(val games: List<Entry>, val extras: List<Entry>, val hidden: List<Entry> = emptyList())

    private val ID = Regex("""\[(0100[0-9A-Fa-f]{12})\]""")
    // (Also without brackets: "v-mx_vs_atv_all_out_dlc_0100218011e7f001.nsp".)
    private val LOOSE_ID = Regex("""(?<![0-9A-Fa-f])(01[0-9A-Fa-f]{14})(?![0-9A-Fa-f])""")

    fun titleIdOf(name: String): String? = (ID.find(name) ?: LOOSE_ID.find(name))?.groupValues?.get(1)?.uppercase()

    private val VERSIONS = listOf(Regex("""\[v(\d+)]""", RegexOption.IGNORE_CASE), Regex("""\[(\d{5,})]"""),
        Regex("""[_ ]v(\d{5,})(?=[_ .\]]|$)""", RegexOption.IGNORE_CASE))

    /** "[v65536]", "[393216]", "_v327680_": the version a file's name gives, 0 when none. */
    fun versionOf(name: String): Long = VERSIONS.firstNotNullOfOrNull { it.find(name)?.groupValues?.get(1)?.toLongOrNull() } ?: 0

    private val PARTS = Regex("""\((\d+)G(?:\+(\d+)U)?(?:\+(\d+)D)?\)""", RegexOption.IGNORE_CASE)

    /** A game merged with its update / DLC ("(1G+1U+3D)"). */
    fun isMerged(name: String) = PARTS.containsMatchIn(name)
    private fun dlcInside(name: String): Int = PARTS.find(name)?.groupValues?.get(3)?.toIntOrNull() ?: 0

    private val TICKET = Regex("""[0-9A-Fa-f]{32}\.tik""")
    private val insideIds = java.util.concurrent.ConcurrentHashMap<String, String>()

    /**
     * The title ID of a .nsp / .nsz whose name gives none, from the names of its tickets (a ticket is named after the
     * title it opens); of a merged file's tickets, the game's before its update's. Kept per file, size and time.
     */
    fun titleIdInside(f: File): String? {
        val ext = f.extension.lowercase()
        if (ext != "nsp" && ext != "nsz") return null
        val key = "${f.path}|${f.length()}|${f.lastModified()}"
        insideIds[key]?.let { return it.ifEmpty { null } }
        val id = runCatching {
            java.io.RandomAccessFile(f, "r").use { r ->
                val head = ByteArray(16)
                r.readFully(head)
                fun le32(b: ByteArray, at: Int) = (b[at].toInt() and 255) or ((b[at + 1].toInt() and 255) shl 8) or
                    ((b[at + 2].toInt() and 255) shl 16) or ((b[at + 3].toInt() and 255) shl 24)
                if (String(head, 0, 4, Charsets.ISO_8859_1) != "PFS0") return@use null
                val count = le32(head, 4); val names = le32(head, 8)
                if (count !in 1..10000 || names !in 1..(1 shl 20)) return@use null
                r.seek(16L + 24L * count)
                val table = ByteArray(names)
                r.readFully(table)
                val ids = String(table, Charsets.ISO_8859_1).split('\u0000').filter { TICKET.matches(it) }.map { it.substring(0, 16).uppercase() }
                ids.firstOrNull { it.endsWith("000") } ?: ids.firstOrNull { it.endsWith("800") } ?: ids.firstOrNull()
            }
        }.getOrNull()
        insideIds[key] = id.orEmpty()
        return id
    }

    private val UPDATE_WORD = Regex("""(^|[^a-z])(upd|update)([^a-z]|$)""", RegexOption.IGNORE_CASE)
    private val DLC_WORD = Regex("""(^|[^a-z])dlc([^a-z]|$)""", RegexOption.IGNORE_CASE)

    /** An update's or DLC's base title ID: updates are base + 0x800, DLC base + 0x1000 + n (then the 4th-last digit - 1). */
    fun baseOf(id: String): String {
        val v = id.toULong(16)
        return when {
            v and 0xFFFuL == 0x800uL -> "%016X".format((v and 0xFFFuL.inv()).toLong())
            v and 0xFFFuL == 0uL -> id.uppercase()
            else -> "%016X".format(((v - 0x1000uL) and 0xFFFuL.inv()).toLong())
        }
    }

    fun kindOf(file: File): Kind = kindOf(file, titleIdOf(file.name) ?: titleIdInside(file))

    private fun kindOf(file: File, id: String?): Kind {
        if (id == null) return if (UPDATE_WORD.containsMatchIn(file.nameWithoutExtension)) Kind.UPDATE
            else if (DLC_WORD.containsMatchIn(file.nameWithoutExtension)) Kind.DLC else Kind.GAME
        val low = id.takeLast(3)
        return when { low == "000" -> Kind.GAME; low == "800" -> Kind.UPDATE; else -> Kind.DLC }
    }

    /** "Kirby Fighters 2 [0100227010460000] [USA] [v0]" -> "Kirby Fighters 2" */
    fun titleOf(file: File): String =
        file.nameWithoutExtension.replace(Regex("""\s*\[[^\]]*\]"""), "").replace('_', ' ').replace(Regex("""\s+"""), " ").trim()
            .ifEmpty { file.nameWithoutExtension }

    fun scan(dir: File): Found = scanAll(listOf(dir))

    /** Every Switch folder at once, so that a game in two of them is listed once too. */
    fun scanAll(dirs: List<File>): Found {
        val found = ArrayList<Entry>(); val extras = ArrayList<Entry>()
        for (dir in dirs) dir.walkTopDown().maxDepth(3).onEnter { !it.name.startsWith(".") && it.name != "media" }.filter { it.isFile }.forEach { f ->
            if (f.extension.lowercase() !in EXTENSIONS) return@forEach
            val id = titleIdOf(f.name) ?: titleIdInside(f)
            val e = Entry(f, titleOf(f), id, kindOf(f, id))
            if (e.kind == Kind.GAME) found += e else extras += e
        }
        // A game whose file says no ID (no ticket either) takes the one of an update or DLC with the same name.
        val byName = extras.filter { it.titleId != null }.associate { it.title.lowercase() to baseOf(it.titleId!!) }
        for (i in found.indices) if (found[i].titleId == null) byName[found[i].title.lowercase()]?.let { found[i] = found[i].copy(titleId = it) }
        // One entry a game: of its files, the newest version, then the most DLC, then not compressed, then the biggest,
        // then one whose name gives its ID.
        val games = ArrayList<Entry>(); val hidden = ArrayList<Entry>()
        val (named, unnamed) = found.partition { it.titleId != null && it.file.extension.lowercase() != "nro" }
        games += unnamed
        for ((_, same) in named.groupBy { it.titleId }) {
            val best = same.sortedWith(compareByDescending<Entry> { it.version }.thenByDescending { dlcInside(it.file.name) }
                .thenBy { if (it.file.extension.lowercase() in setOf("nsz", "xcz")) 1 else 0 }.thenByDescending { it.file.length() }
                .thenBy { if (titleIdOf(it.file.name) != null) 0 else 1 }.thenBy { it.file.path }).first()
            games += best
            hidden += same.filter { it !== best }
        }
        return Found(games.sortedBy { it.title.lowercase() }, extras.sortedBy { it.file.name.lowercase() }, hidden)
    }

    /**
     * What to read with [game] for its music: its newest update when that is newer than what the game's file holds
     * (a game file without a version is the first one), and its DLC (each once).
     */
    fun companionsOf(game: Entry, extras: List<Entry>): List<File> {
        val base = game.titleId?.let { baseOf(it) } ?: return emptyList()
        // (Of the same version: not compressed before compressed, then the one beside the game.)
        val handier = compareBy<Entry> { if (it.file.extension.lowercase() in setOf("nsz", "xcz")) 1 else 0 }
            .thenBy { if (it.file.parentFile?.path?.startsWith(game.file.parent.orEmpty()) == true) 0 else 1 }.thenBy { it.file.path }
        val update = extras.filter { it.kind == Kind.UPDATE && it.baseId == base }.sortedWith(compareByDescending<Entry> { it.version }.then(handier))
            .firstOrNull()?.takeIf { (game.version == 0L && !isMerged(game.file.name)) || it.version > game.version }
        val dlc = extras.filter { it.kind == Kind.DLC && it.baseId == base }.sortedWith(handier).distinctBy { it.titleId }
        return listOfNotNull(update?.file) + dlc.map { it.file }
    }
}
