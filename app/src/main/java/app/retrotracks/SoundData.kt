package app.retrotracks

import android.content.Context
import android.os.Environment
import java.io.DataInputStream
import java.io.File

/**
 * The music files Soundtracks made or holds on the phone, for the page where they are looked through and recycled: MP3 and
 * FLAC files, the games' own music files, kept music, and the soundtracks in the Soundtracks folder.
 */
object SoundData {
    enum class Kind(val title: String, val about: String) {
        EXPORTS("MP3 and FLAC", "Songs you exported from your games"),
        FILES("Sound files", "The games' own music files you exported"),
        KEPT("Kept music", "Plays without the game"),
        SETS("Soundtracks", "In the Soundtracks folder")
    }

    /** One game's music of one kind: [files] go together. [system] is empty when it isn't known. */
    class Item(val kind: Kind, val system: String, val label: String, val files: List<File>, val count: Int, val bytes: Long, val modified: Long, val note: String)

    private fun item(kind: Kind, system: String, label: String, files: List<File>, note: String = ""): Item? {
        val all = files.flatMap { f -> if (f.isDirectory) f.walkTopDown().onFail { _, _ -> }.filter { it.isFile }.toList() else listOf(f) }
        return if (all.isEmpty()) null else Item(kind, system, label, files, all.size, all.sumOf { it.length() }, all.maxOf { it.lastModified() }, note)
    }
    private fun dirs(d: File) = d.listFiles { f -> f.isDirectory && !f.name.startsWith(".") }.orEmpty()

    /** All there is. Not for the screen's thread: exported files are looked into. */
    fun list(context: Context, step: (Kind) -> Unit = {}): List<Item> {
        val db = Soundtracks.db(context)
        val albums = db.albums()
        val out = ArrayList<Item>()
        // An exported song says which console it is from; that is also how it is told from the user's own files beside it.
        step(Kind.EXPORTS)
        val consoles = HashMap<String, String>().apply { for (s in Catalogue.load(context)) { put(s.name, s.id); put(s.id, s.id) } }
        val places = listOf(SongFiles.folder(context), Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS)).distinctBy { it.path }
        for (place in places) for (format in listOf(ExportKind.MP3, ExportKind.FLAC)) for (dir in dirs(File(place, format.label))) {
            val ours = dir.listFiles { f -> f.isFile && !f.name.startsWith(".") }.orEmpty().sortedBy { it.name }.mapNotNull { f -> consoleOf(f)?.let { consoles[it] }?.let { f to it } }
            if (ours.isNotEmpty()) item(Kind.EXPORTS, ours.first().second, dir.name, ours.map { it.first }, tr(format.label))?.let { out += it }
        }
        // The names of the games' folders are made from their titles.
        step(Kind.FILES)
        val byName = HashMap<String, String>()
        for (a in albums) { byName.putIfAbsent(SongFiles.fileName(a.title).lowercase(), a.system); byName.putIfAbsent(SongFiles.fileName(File(a.path).nameWithoutExtension).lowercase(), a.system) }
        for (dir in dirs(SongFiles.soundFolder(context))) item(Kind.FILES, byName[dir.name.lowercase()].orEmpty(), dir.name, listOf(dir))?.let { out += it }
        step(Kind.KEPT)
        for (dir in dirs(SoundKeep.folder(context))) if (dir != SongFiles.soundFolder(context))
            for ((name, files) in SoundKeep.sorted(dir)) item(Kind.KEPT, dir.name, name, files)?.let { out += it }
        step(Kind.SETS)
        val folder = Soundtracks.folder(context)
        for (a in albums) if (!a.own) File(a.path).takeIf { it.startsWith(folder) && it != folder && it.exists() }?.let { f -> item(Kind.SETS, a.system, a.title, listOf(f), a.credit)?.let { out += it } }
        return out
    }

    /** The files of [a] that go when it is taken off the lists: its kept music, or the soundtrack itself when it lies in the Soundtracks folder. */
    fun of(context: Context, a: Soundtrack): Item? =
        if (a.own) item(Kind.KEPT, a.system, a.title, SoundKeep.all(context, a))
        else File(a.path).takeIf { it.startsWith(Soundtracks.folder(context)) && it != Soundtracks.folder(context) && it.exists() }?.let { item(Kind.SETS, a.system, a.title, listOf(it), a.credit) }

    /** Files went to the recycle bin, or came back from it: the lists follow. Not for the screen's thread. */
    fun moved(context: Context) {
        runCatching { Soundtracks.readFolder(context, Catalogue.load(context), Library.get(context).db) }.onFailure { android.util.Log.w("SoundData", "$it") }
        SoundtrackArt.forget()
        Soundtracks.changed()
    }

    // ---- telling our own files ---------------------------------------------------------------------------------------

    /** The console an exported MP3 or FLAC says it is from (its artist); null for files made by anything else. */
    private fun consoleOf(f: File): String? = runCatching {
        DataInputStream(f.inputStream().buffered(1 shl 13)).use { i -> when (f.extension.lowercase()) { "mp3" -> mp3(i); "flac" -> flac(i); else -> null } }
    }.getOrNull()

    /** (The tags as [Id3] writes them: the console as the artist and as the album's artist, and "Game" as the genre.) */
    private fun mp3(i: DataInputStream): String? {
        val head = ByteArray(10).also { i.readFully(it) }
        if (head[0] != 'I'.code.toByte() || head[1] != 'D'.code.toByte() || head[2] != '3'.code.toByte() || head[3].toInt() != 3) return null
        val said = HashMap<String, String>()
        while (said.size < 12) {
            val id = ByteArray(4).also { i.readFully(it) }.toString(Charsets.ISO_8859_1)
            val size = i.readInt(); i.readShort()
            if (!id.startsWith("T") || size !in 1..4096) break
            val b = ByteArray(size).also { i.readFully(it) }
            said[id] = if (size > 3 && b[0].toInt() == 1) String(b, 3, size - 3, Charsets.UTF_16LE) else ""
        }
        return said["TPE1"]?.takeIf { it == said["TPE2"] && said["TCON"] == "Game" }
    }

    private fun flac(i: DataInputStream): String? {
        if (i.readInt() != 0x664C6143) return null
        repeat(12) {
            val h = i.readInt()
            val size = h and 0xFFFFFF
            if (h ushr 24 and 127 != 4) { var left = size; while (left > 0) { val n = i.skipBytes(left); if (n <= 0) return null; left -= n }; if (h < 0) return null; return@repeat }
            if (size > 1 shl 20) return null
            val b = java.nio.ByteBuffer.wrap(ByteArray(size).also { i.readFully(it) }).order(java.nio.ByteOrder.LITTLE_ENDIAN)
            fun text() = ByteArray(b.int).also { b.get(it) }.toString(Charsets.UTF_8)
            if (!text().startsWith("Retro")) return null
            return (0 until b.int).map { text() }.firstOrNull { it.startsWith("ARTIST=") }?.removePrefix("ARTIST=")
        }
        return null
    }
}
