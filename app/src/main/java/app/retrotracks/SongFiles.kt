package app.retrotracks

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Rect
import android.media.MediaCodec
import android.media.MediaFormat
import android.media.MediaScannerConnection
import android.os.Environment
import app.retrotracks.music.MusicNative
import kotlinx.coroutines.flow.MutableStateFlow
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.RandomAccessFile
import kotlin.concurrent.thread

/**
 * What Export makes of songs: the games' own music files, MP3, FLAC, and (done by [SoundKeep]) music kept in
 * Retro Tracks to play without the game. Any of them at once.
 */
enum class ExportKind(val label: String) { SOUND("Sound files"), MP3("MP3"), FLAC("FLAC"), KEEP("Keep in Retro Tracks") }

/** What other music players show of a song. */
class SongTags(val title: String, val album: String, val artist: String, val composer: String, val number: Int, val total: Int, val year: Int,
               /** The cover, as a JPEG. */ val cover: ByteArray?)

/** Saves songs from games as MP3 or FLAC files for any music player, named and with the game's box art as their cover. */
object SongFiles {
    class Progress(val done: Int, val total: Int, val now: String, val part: Float, val failed: Int, val folder: String, val ended: Boolean)

    val progress = MutableStateFlow<Progress?>(null)
    @Volatile private var stop = false
    fun stop() { stop = true }
    // Files that hold every song of a game (NSF, GBS...) and were copied in this export: once is enough.
    private val copied = HashMap<String, Made>()

    /**
     * Where MP3 and FLAC files go: the folder picked in the Soundtracks settings, else the phone's Download folder. In it
     * a folder for each format, then one for each game ("MP3/Super Mario 64/01 Title.mp3").
     */
    fun folder(context: Context): File = Soundtracks.prefs(context).getString("save_folder", null)?.let(::File)
        ?: Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS)
    fun setFolder(context: Context, path: String?) = Soundtracks.prefs(context).edit().apply { if (path == null) remove("save_folder") else putString("save_folder", path) }.apply()
    /** Where the games' own music files go: in the app's Kept music folder, a folder for each game. */
    fun soundFolder(context: Context) = File(SoundKeep.folder(context), "Sound files")
    fun folderOf(context: Context, kind: ExportKind): File = when (kind) {
        ExportKind.SOUND -> soundFolder(context)
        ExportKind.KEEP -> SoundKeep.folder(context)
        else -> File(folder(context), kind.label)
    }
    /** What Export had ticked last time. */
    fun kinds(context: Context): Set<ExportKind> {
        val p = Soundtracks.prefs(context)
        p.getString("export_kinds", null)?.let { s -> return s.split(',').mapNotNull { n -> ExportKind.entries.firstOrNull { it.name == n } }.toSet() }
        // (In older versions one format was picked in the settings.)
        return when (p.getString("save_format", "")) { "FLAC" -> setOf(ExportKind.FLAC); "VGM" -> setOf(ExportKind.SOUND); else -> setOf(ExportKind.MP3) }
    }
    fun setKinds(context: Context, k: Set<ExportKind>) = Soundtracks.prefs(context).edit().putString("export_kinds", k.joinToString(",") { it.name }).apply()

    /** A name storage accepts. */
    fun fileName(name: String): String = name.replace(":", " -").replace(Regex("""[\\/*?"<>|\u0000-\u001f]"""), " ").replace(Regex("\\s+"), " ")
        .trim().trimEnd('.').take(120).ifEmpty { "song" }

    /**
     * What a soundtrack's folder is called: the game's title; with its console when the same title is there on another one,
     * and by its file's name when it is another version of a game (whose songs have the same numbers).
     */
    private fun folderName(context: Context, a: Soundtrack, titles: Map<String, List<Soundtrack>>): String {
        if (a.lead != 0L && a.own) return fileName(File(a.path).nameWithoutExtension)
        val same = titles[a.title.lowercase()].orEmpty().filter { it.lead == 0L && it.id != a.id }
        // (A soundtrack of its own beside the game's: Donkey Kong 64's set and what is in the game.)
        if (!a.own && same.any { it.own && it.system == a.system }) return fileName("${a.title} (${tr("Soundtrack")})")
        if (same.none { it.system != a.system }) return fileName(a.title)
        return fileName("${a.title} (${runCatching { Catalogue.load(context).firstOrNull { it.id == a.system }?.name }.getOrNull() ?: a.system})")
    }

    /**
     * Exports [songs] in the background as [kinds] (sound files, MP3, FLAC; keeping is [SoundKeep]'s), each format in a
     * folder of its own and each game's songs in a folder in it. False when others are still being exported.
     */
    fun save(context: Context, songs: List<Song>, kinds: Set<ExportKind>): Boolean {
        // FLAC first: a song with no music file of its own gets the same FLAC among its sound files.
        val order = listOf(ExportKind.FLAC, ExportKind.SOUND, ExportKind.MP3).filter { it in kinds }
        if (songs.isEmpty() || order.isEmpty() || progress.value?.ended == false) return false
        val app = context.applicationContext
        val root = folder(app)
        stop = false
        val what = ExportKind.entries.filter { it in order }.joinToString(" + ") { tr(it.label) }
        val job = Jobs.begin(app, JobKinds.SONGFILES, trPlural(songs.size, "Export {1} song as {2}", "Export {1} songs as {2}", songs.size, what),
            JSONObject().put("kinds", order.joinToString(",") { it.name }), songs.map { "${it.id}" to it.title })
        progress.value = Progress(0, songs.size, songs.first().title, 0f, 0, root.path, false)
        MusicJobService.start(app)
        thread(name = "save-songs") {
            android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_BACKGROUND)
            val db = Soundtracks.db(app)
            val made = ArrayList<String>()
            var done = 0
            var there = 0
            var failed = 0
            var full = false
            var lacks: String? = null
            copied.clear()
            var lastFolder = root.path
            val titles = db.albums().filter { it.state == 1 }.groupBy { it.title.lowercase() }
            for ((i, s) in songs.withIndex()) {
                if (stop) break
                // (A phone without any room left stops everybody, this app's own database first.)
                if (root.apply { mkdirs() }.usableSpace.let { it in 1 until (300L shl 20) }) { full = true; break }
                progress.value = Progress(i, songs.size, s.title, 0f, failed, lastFolder, false)
                job.start("${s.id}")
                val r = runCatching {
                    val album = db.album(s.album) ?: error("no soundtrack")
                    val all = db.songs(s.album).filter { it.music == s.music }
                    val tags = tagsOf(app, album, s, all)
                    val digits = maxOf(2, "${all.size}".length)
                    val name = (if (tags.number > 0) "%0${digits}d ".format(tags.number) else "") + fileName(s.title)
                    val game = folderName(app, album, titles)
                    // What the song is played from: a music file of a downloaded soundtrack is copied, not made again.
                    val from = s.file.substringAfterLast('/').substringAfterLast('.', "").lowercase()
                    val ready = !s.cut && (from == "mp3" || from == "flac")
                    Soundtracks.open(app, album, s.part)?.use { open ->
                        var flac: File? = null
                        val outs = ArrayList<Made>()
                        for ((k, kind) in order.withIndex()) {
                            if (stop) break
                            val step = { p: Float -> progress.value = Progress(i, songs.size, s.title, (k + p) / order.size, failed, lastFolder, false); !stop }
                            val dir = File(folderOf(app, kind), game)
                            lastFolder = dir.path
                            val out: Made? = when (kind) {
                                // (An MP3 is kept an MP3: as FLAC it would only be bigger.)
                                ExportKind.FLAC -> if (ready) copy(open, s.file, File(dir, "$name.$from"), tags)
                                    else render(open, s, File(dir, "$name.flac"), true, tags, step)?.also { flac = it.file }
                                ExportKind.MP3 -> if (ready && from == "mp3") copy(open, s.file, File(dir, "$name.mp3"), tags)
                                    else render(open, s, File(dir, "$name.mp3"), false, tags, step)
                                else -> own(open, s, from, dir, name, game, if (ready) tags else null)
                                    // No file of its own (a song made as the game runs, a piece of a longer track): FLAC, the same sound.
                                    ?: if (stop) null else flac?.let { f -> copyFile(f, File(dir, "$name.flac")) } ?: render(open, s, File(dir, "$name.flac"), true, tags, step)
                            }
                            if (out != null) outs += out
                            if (out != null && out.fresh && kind != ExportKind.SOUND) made += out.file.path
                        }
                        if (outs.isNotEmpty() && outs.none { it.fresh }) there++
                    } ?: error(tr("The game's file can't be opened"))
                    !stop
                }
                r.onSuccess { if (it) { done++; job.done("${s.id}") } }
                    .onFailure { failed++; if (lacks == null) lacks = db.album(s.album)?.let { a -> Soundtracks.lacks(app, a.system, s.file) }; android.util.Log.w("SongFiles", "${s.title}: $it"); job.failed("${s.id}", it.message) }
            }
            // Other music players find them at once.
            if (made.isNotEmpty()) MediaScannerConnection.scanFile(app, made.toTypedArray(), null, null)
            job.end(stop)
            // (A short note, then the bar goes: the line used to stay on the page.)
            val places = order.map { if (it == ExportKind.SOUND) tr("Kept music") + "/" + soundFolder(app).name else folderOf(app, it).path }.distinct()
            val note = trPlural(done, "{1} song exported to {2}", "{1} songs exported to {2}", done, places.joinToString("  ·  ")) +
                (if (there > 0) "  ·  " + trPlural(there, "{1} was there already", "{1} were there already", there) else "") +
                (if (failed > 0) "  ·  " + tr("{1} could not be exported", failed) + (lacks?.let { ": $it" } ?: "") else "") + (if (full) "  ·  " + tr("The storage is almost full") else "")
            android.os.Handler(android.os.Looper.getMainLooper()).post { toast(app, note) }
            progress.value = null
        }
        return true
    }

    // ---- the games' own music files ----------------------------------------------------------------------------------

    // Files other players open by themselves: chip music, the games' sound streams (vgmstream plays these) and common
    // sound files. (A song of the CD, kept as .wav, is better as FLAC: the same sound in half the room.)
    private val OWN = setOf("vgm", "vgz", "spc", "adx", "ahx", "hca", "brstm", "bcstm", "bfstm", "bwav", "bcwav", "bfwav", "rwav", "ast", "dsp",
        "idsp", "vag", "at3", "at9", "msf", "ogg", "mp3", "flac", "opus", "m4a", "wma", "xwma", "wem", "xma", "lopus", "ktss", "aiff", "aif")
    // Every song of the game in one small file: it goes once, under the game's name.
    private val MULTI = setOf("nsf", "nsfe", "gbs", "hes", "kss", "sap", "ay")
    // Played with a library file of the set's (the "_lib" tag): that goes along.
    private val PSF = Regex("(mini)?(psf2?|usf|2sf|gsf|snsf|ncsf|ssf|dsf|qsf)")

    /**
     * Copies the song's own music file into [dir], with any library file it needs; null when it has none other players
     * can open: a song made as the game runs, one in a bank with others, a piece cut from a longer track.
     */
    private fun own(open: app.retrotracks.music.OpenAlbum, s: Song, ending: String, dir: File, name: String, game: String, /** For music files made ready by others. */ tags: SongTags?): Made? {
        if (s.cut) return null
        if (ending in MULTI) {
            val key = "$dir\t$game\t${s.album}\t${s.part}\t${s.file}"
            return copied[key] ?: runCatching { copy(open, s.file, File(dir, "$game.$ending")) }.getOrNull()?.also { copied[key] = it }
        }
        val psf = PSF.matches(ending)
        if (s.sub > 1 || (ending !in OWN && !psf)) return null
        val out = runCatching { copy(open, s.file, File(dir, "$name.$ending"), tags) }.getOrNull() ?: return null
        if (psf) {
            val base = s.file.substringBeforeLast('/', "").let { if (it.isEmpty()) "" else "$it/" }
            // (A library has to have the very name the song asks for. Another one by that name stays, and the song goes as FLAC.)
            for (lib in psfLibs(out.file))
                if (runCatching { copy(open, base + lib, File(dir, lib), exact = true) }.getOrNull() == null) { if (out.fresh) out.file.delete(); return null }
        }
        return out
    }

    /** The library files a PSF-family file names in its tags ("_lib=", "_lib2=" …), as paths beside it. */
    private fun psfLibs(file: File): List<String> = runCatching {
        RandomAccessFile(file, "r").use { f ->
            val head = ByteArray(16)
            if (f.length() < 16) return@runCatching emptyList()
            f.readFully(head)
            if (head[0] != 'P'.code.toByte() || head[1] != 'S'.code.toByte() || head[2] != 'F'.code.toByte()) return@runCatching emptyList()
            fun le(o: Int) = (head[o].toLong() and 255) or ((head[o + 1].toLong() and 255) shl 8) or ((head[o + 2].toLong() and 255) shl 16) or ((head[o + 3].toLong() and 255) shl 24)
            val at = 16 + le(4) + le(8)
            if (at + 5 > f.length()) return@runCatching emptyList()
            f.seek(at)
            val tag = ByteArray(minOf(f.length() - at, 64_000L).toInt()).also { f.readFully(it) }
            val text = String(tag, Charsets.ISO_8859_1)
            if (!text.startsWith("[TAG]")) return@runCatching emptyList()
            text.substring(5).split('\n').mapNotNull { line ->
                val key = line.substringBefore('=').trim().lowercase()
                if (Regex("_lib\\d*").matches(key)) line.substringAfter('=').trim().replace('\\', '/').trimStart('/').ifEmpty { null } else null
            }.filter { !it.contains("..") }.distinct()
        }
    }.getOrDefault(emptyList())

    // ---- writing through a part file: a file that is there already is never replaced -----------------------------------

    /** A file that was asked for: made just now ([fresh]), or there already with the very same contents. */
    class Made(val file: File, val fresh: Boolean)

    /** The same, byte for byte. */
    internal fun same(a: File, b: File): Boolean {
        if (!b.isFile || a.length() != b.length()) return false
        val x = ByteArray(1 shl 16); val y = ByteArray(1 shl 16)
        var left = a.length()
        java.io.DataInputStream(a.inputStream()).use { p -> java.io.DataInputStream(b.inputStream()).use { q ->
            while (left > 0) {
                val n = minOf(left, x.size.toLong()).toInt()
                p.readFully(x, 0, n); q.readFully(y, 0, n)
                if (!x.contentEquals(y)) return false
                left -= n
            }
        } }
        return true
    }

    /** Puts a file that is about to be written anew out of the way, as "name.old", "name.old2"...: where it is now, null when it can't be done. */
    fun aside(f: File): File? {
        val to = generateSequence(1) { it + 1 }.map { File(f.path + ".old" + if (it > 1) "$it" else "") }.first { !it.exists() }
        return to.takeIf { f.renameTo(it) }
    }

    /**
     * Gives the finished file [part] the name [out]. What has that name already stays as it is: when it holds the very same,
     * no second copy is made; else the new one is called "Name (2)", "Name (3)"... Null ([exact]): only this name will do, and it is taken.
     */
    fun settle(part: File, out: File, exact: Boolean = false): Made? {
        val ending = out.extension.let { if (it.isEmpty()) "" else ".$it" }
        var n = 1
        while (true) {
            val to = if (n == 1) out else File(out.parentFile, "${out.nameWithoutExtension} ($n)$ending")
            n++
            if (to.exists()) {
                if (same(part, to)) { part.delete(); return Made(to, false) }
                if (exact) { part.delete(); return null }
                continue
            }
            // (Not renameTo: that would go over a file that appeared meanwhile.)
            try { java.nio.file.Files.move(part.toPath(), to.toPath()) }
            catch (e: java.nio.file.FileAlreadyExistsException) { continue }
            catch (e: java.io.IOException) { android.util.Log.w("SongFiles", "$to: $e"); error(tr("The folder can't be written to")) }
            return Made(to, true)
        }
    }

    /** Makes [out] through a hidden ".part" file, so nothing half written is left; null when stopped, or [settle] says so. */
    private fun into(out: File, exact: Boolean = false, make: (File) -> Unit): Made? {
        out.parentFile?.mkdirs()
        val part = File(out.parentFile, ".${out.name}.part")
        Jobs.temp(part)
        try {
            make(part)
            if (stop) { part.delete(); return null }
            return settle(part, out, exact)
        } catch (e: Throwable) { part.delete(); throw e } finally { Jobs.tempDone(part) }
    }

    /** One file of the game (or of a downloaded soundtrack) as it is; with [tags] an MP3 or FLAC gets the game's name and box art. */
    private fun copy(open: app.retrotracks.music.OpenAlbum, file: String, out: File, tags: SongTags? = null, exact: Boolean = false): Made? =
        into(out, exact) { part ->
            check(open.copy(file, part.path)) { tr("The game's file can't be read") }
            if (tags != null) dress(part, tags, out.extension)
        }

    private fun copyFile(from: File, out: File): Made? = into(out) { part -> from.copyTo(part, overwrite = true) }

    /** The song played through once and written as FLAC ([flac]) or MP3, at its own loudness setting. */
    private fun render(open: app.retrotracks.music.OpenAlbum, s: Song, out: File, flac: Boolean, tags: SongTags, step: (Float) -> Boolean): Made? = into(out) { part ->
        (open.play(s, false) ?: error(tr("It can't be played"))).use { t ->
            write(t, if (MusicEngine.even) s.gain else 1f, s.seconds, flac, part, tags, step)
        }
    }

    private fun tagsOf(context: Context, album: Soundtrack, s: Song, all: List<Song>): SongTags {
        val game = if (album.game.isNotEmpty()) Library.get(context).db.gameByPath(album.game) else null
        val place = all.indexOfFirst { it.id == s.id } + 1
        // The artist is the console ("Nintendo 64") and the album the game, so a music app sorts them as Soundtracks does;
        // who wrote the song goes in as its composer.
        val console = runCatching { Catalogue.load(context).firstOrNull { it.id == album.system }?.name }.getOrNull() ?: album.system
        return SongTags(s.title, game?.title ?: album.title, console, s.artist, place, all.size, game?.year ?: 0, cover(context, album))
    }

    private var coverOf = -1L
    private var coverBytes: ByteArray? = null

    /**
     * The box art as a JPEG cover. Square (a setting): the whole box in the middle over a soft copy of itself, so players
     * that crop covers to a square never cut it off.
     */
    @Synchronized fun cover(context: Context, album: Soundtrack): ByteArray? {
        val square = Soundtracks.prefs(context).getBoolean("cover_square", true)
        val key = album.id * 2 + if (square) 1 else 0
        if (coverOf == key) return coverBytes
        val art = SoundtrackArt.bitmap(context, album, 1000)
        coverBytes = art?.let { jpeg(if (square) square(it) else it) }
        coverOf = key
        return coverBytes
    }

    private fun jpeg(b: Bitmap): ByteArray {
        val flat = if (b.hasAlpha()) Bitmap.createBitmap(b.width, b.height, Bitmap.Config.ARGB_8888).also { Canvas(it).apply { drawColor(android.graphics.Color.WHITE); drawBitmap(b, 0f, 0f, null) } } else b
        return ByteArrayOutputStream().also { flat.compress(Bitmap.CompressFormat.JPEG, 90, it) }.toByteArray()
    }

    private fun square(b: Bitmap): Bitmap {
        if (b.width == b.height) return b
        val n = maxOf(b.width, b.height).coerceIn(400, 1000)
        val out = Bitmap.createBitmap(n, n, Bitmap.Config.ARGB_8888)
        val c = Canvas(out)
        val p = Paint(Paint.FILTER_BITMAP_FLAG or Paint.ANTI_ALIAS_FLAG)
        // A very small copy drawn large is a soft blur.
        val side = minOf(b.width, b.height)
        val middle = Bitmap.createBitmap(b, (b.width - side) / 2, (b.height - side) / 2, side, side)
        var soft = Bitmap.createScaledBitmap(middle, 96, 96, true)
        for (k in listOf(24, 8, 24, 96, 320)) soft = Bitmap.createScaledBitmap(soft, k, k, true)
        c.drawBitmap(soft, null, Rect(0, 0, n, n), p)
        c.drawColor(0x40000000)
        val f = n.toFloat() / maxOf(b.width, b.height)
        val w = (b.width * f).toInt(); val h = (b.height * f).toInt()
        c.drawBitmap(b, null, Rect((n - w) / 2, (n - h) / 2, (n + w) / 2, (n + h) / 2), p)
        return out
    }

    // ---- writing ----------------------------------------------------------------------------------------------------

    private fun write(t: Playing, gain: Float, seconds: Double, flac: Boolean, out: File, tags: SongTags, step: (Float) -> Boolean) {
        val block = ShortArray(2 * 4608)
        var done = 0L
        // The next block at the song's own loudness setting; 0 at its end, -1 when stopped.
        fun next(): Int {
            val n = t.render(block, 4608)
            if (n <= 0) return 0
            if (gain != 1f) for (i in 0 until n * 2) block[i] = (block[i] * gain).toInt().coerceIn(-32768, 32767).toShort()
            done += n
            return if (step((done / (seconds.coerceAtLeast(0.1) * t.rate)).toFloat().coerceAtMost(1f))) n else -1
        }
        if (!flac) mp3(t.rate, block, ::next, out, tags) else flac(t.rate, block, ::next, out, tags)
    }

    private fun mp3(rate: Int, block: ShortArray, next: () -> Int, out: File, tags: SongTags) {
        val lame = MusicNative.mp3Start(rate)
        check(lame != 0L) { "MP3" }
        RandomAccessFile(out, "rw").use { f ->
            f.setLength(0)
            f.write(Id3.tag(tags))
            val start = f.filePointer
            while (true) { val n = next(); if (n <= 0) break; f.write(MusicNative.mp3Add(lame, block, n)) }
            val info = ByteArray(4096); val size = IntArray(1)
            f.write(MusicNative.mp3End(lame, info, size))
            if (size[0] > 0) { f.seek(start); f.write(info, 0, size[0]) }
        }
    }

    private fun flac(rate: Int, block: ShortArray, next: () -> Int, out: File, tags: SongTags) {
        val codec = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_AUDIO_FLAC)
        codec.configure(MediaFormat.createAudioFormat(MediaFormat.MIMETYPE_AUDIO_FLAC, rate, 2).apply {
            setInteger(MediaFormat.KEY_FLAC_COMPRESSION_LEVEL, 5); setInteger(MediaFormat.KEY_PCM_ENCODING, android.media.AudioFormat.ENCODING_PCM_16BIT)
            setInteger(MediaFormat.KEY_BIT_RATE, 128_000); setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, block.size * 2)
        }, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
        codec.start()
        var samples = 0L
        var info: ByteArray? = null
        try {
            RandomAccessFile(out, "rw").use { f ->
                f.setLength(0)
                // "fLaC", the stream's facts (filled in at the end), the tags and the cover, then the sound.
                f.write("fLaC".toByteArray()); f.write(byteArrayOf(0, 0, 0, 34)); f.write(ByteArray(34))
                val picture = tags.cover?.let { Flac.picture(it) }
                f.write(Flac.block(4, Flac.comment(tags), picture == null))
                if (picture != null) f.write(Flac.block(6, picture, true))
                var ended = false
                val b = MediaCodec.BufferInfo()
                while (true) {
                    if (!ended) {
                        val i = codec.dequeueInputBuffer(10_000)
                        if (i >= 0) {
                            val n = next()
                            val buf = codec.getInputBuffer(i)!!
                            buf.clear()
                            if (n > 0) { buf.order(java.nio.ByteOrder.nativeOrder()).asShortBuffer().put(block, 0, n * 2)
                                codec.queueInputBuffer(i, 0, n * 4, samples * 1_000_000 / rate, 0); samples += n }
                            else { codec.queueInputBuffer(i, 0, 0, samples * 1_000_000 / rate, MediaCodec.BUFFER_FLAG_END_OF_STREAM); ended = true }
                        }
                    }
                    val o = codec.dequeueOutputBuffer(b, 10_000)
                    if (o >= 0) {
                        val bytes = ByteArray(b.size)
                        codec.getOutputBuffer(o)!!.apply { position(b.offset); get(bytes) }
                        if (b.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG != 0) info = bytes else f.write(bytes)
                        codec.releaseOutputBuffer(o, false)
                        if (b.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0) break
                    } else if (o == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED && info == null)
                        info = codec.outputFormat.getByteBuffer("csd-0")?.let { c -> ByteArray(c.remaining()).also { c.get(it) } }
                }
                // The encoder's own facts, with the number of samples (the length players show).
                val own = info?.let { c -> val at = if (c.size >= 42 && c[0] == 'f'.code.toByte()) 8 else 0; if (c.size >= at + 34) c.copyOfRange(at, at + 34) else null }
                val facts = own ?: ByteArray(34).also { it[0] = 0x10; it[2] = 0x10 }
                val packed = (rate.toLong() shl 44) or (1L shl 41) or (15L shl 36) or (samples and 0xFFFFFFFFFL)
                for (k in 0 until 8) facts[10 + k] = (packed ushr (56 - 8 * k)).toByte()
                f.seek(8); f.write(facts)
            }
        } finally { runCatching { codec.stop() }; codec.release() }
    }

    // ---- files that came ready made ---------------------------------------------------------------------------------

    // (The streams' own ways of reading or passing over so many bytes are newer than Android 11.)
    private fun java.io.InputStream.upTo(n: Int): ByteArray { val b = ByteArray(n); var at = 0; while (at < n) { val k = read(b, at, n - at); if (k < 0) break; at += k }; return if (at == n) b else b.copyOf(at) }
    private fun java.io.InputStream.pass(n: Long) { var left = n; while (left > 0) { val k = skip(left); if (k > 0) left -= k else if (read() < 0) return else left-- } }

    /** Gives a downloaded MP3 or FLAC file the game's name and box art (its own tags stay where they say more). */
    fun dress(file: File, tags: SongTags, kind: String = file.extension) {
        val tmp = File(file.parentFile, ".${file.name}.tmp")
        runCatching {
            when (kind.lowercase()) {
                "mp3" -> {
                    tmp.outputStream().buffered(1 shl 16).use { o ->
                        o.write(Id3.tag(tags))
                        file.inputStream().buffered(1 shl 16).use { i ->
                            val h = ByteArray(10); i.mark(16); var n = 0
                            while (n < 10) { val k = i.read(h, n, 10 - n); if (k < 0) break; n += k }
                            i.reset()
                            if (n == 10 && h[0] == 'I'.code.toByte() && h[1] == 'D'.code.toByte() && h[2] == '3'.code.toByte()) {
                                var skip = 10L + ((h[6].toLong() and 127) shl 21 or ((h[7].toLong() and 127) shl 14) or ((h[8].toLong() and 127) shl 7) or (h[9].toLong() and 127))
                                if (h[5].toInt() and 0x10 != 0) skip += 10
                                i.pass(skip)
                            }
                            i.copyTo(o, 1 shl 16)
                        }
                    }
                }
                "flac" -> file.inputStream().buffered(1 shl 16).use { i ->
                    val magic = i.upTo(4)
                    if (!magic.contentEquals("fLaC".toByteArray())) return
                    tmp.outputStream().buffered(1 shl 16).use { o ->
                        o.write(magic)
                        val keep = ArrayList<Pair<Int, ByteArray>>()
                        while (true) {
                            val h = i.upTo(4)
                            check(h.size == 4) { "the file is cut off" }
                            val size = ((h[1].toInt() and 255) shl 16) or ((h[2].toInt() and 255) shl 8) or (h[3].toInt() and 255)
                            val body = i.upTo(size)
                            val kind = h[0].toInt() and 127
                            if (kind == 0 || kind == 3 || kind == 5) keep += kind to body
                            if (h[0].toInt() and 128 != 0) break
                        }
                        val blocks = keep + (4 to Flac.comment(tags)) + listOfNotNull(tags.cover?.let { 6 to Flac.picture(it) })
                        blocks.forEachIndexed { k, (kind, body) -> o.write(Flac.block(kind, body, k == blocks.lastIndex)) }
                        i.copyTo(o, 1 shl 16)
                    }
                }
                else -> return
            }
            check(tmp.length() > file.length() / 2)
            if (!tmp.renameTo(file)) { file.delete(); if (!tmp.renameTo(file)) tmp.copyTo(file, overwrite = true) }
        }.onFailure { android.util.Log.w("SongFiles", "${file.name}: $it") }
        tmp.delete()
    }
}

/** An ID3v2.3 tag: the block at the start of an MP3 that names it. */
object Id3 {
    private fun words(id: String, text: String): ByteArray = frame(id, byteArrayOf(1, 0xFF.toByte(), 0xFE.toByte()) + text.toByteArray(Charsets.UTF_16LE))
    private fun frame(id: String, body: ByteArray): ByteArray {
        val n = body.size
        return id.toByteArray() + byteArrayOf((n ushr 24).toByte(), (n ushr 16).toByte(), (n ushr 8).toByte(), n.toByte(), 0, 0) + body
    }

    fun tag(t: SongTags): ByteArray {
        val out = ByteArrayOutputStream()
        out.write(words("TIT2", t.title)); out.write(words("TALB", t.album))
        if (t.artist.isNotEmpty()) out.write(words("TPE1", t.artist))
        // The album's artist is the console too: a music app then lists consoles, and each console's games under it.
        out.write(words("TPE2", t.artist.ifEmpty { t.album }))
        if (t.composer.isNotEmpty()) out.write(words("TCOM", t.composer))
        if (t.number > 0) out.write(words("TRCK", "${t.number}/${t.total}"))
        if (t.year > 0) out.write(words("TYER", "${t.year}"))
        out.write(words("TCON", "Game"))
        t.cover?.let { out.write(frame("APIC", byteArrayOf(0) + "image/jpeg".toByteArray() + byteArrayOf(0, 3, 0) + it)) }
        val n = out.size()
        return "ID3".toByteArray() + byteArrayOf(3, 0, 0, (n ushr 21 and 127).toByte(), (n ushr 14 and 127).toByte(), (n ushr 7 and 127).toByte(), (n and 127).toByte()) + out.toByteArray()
    }
}

/** The blocks at the start of a FLAC file that name it. */
object Flac {
    fun block(kind: Int, body: ByteArray, last: Boolean): ByteArray =
        byteArrayOf((kind or if (last) 128 else 0).toByte(), (body.size ushr 16).toByte(), (body.size ushr 8).toByte(), body.size.toByte()) + body

    private fun small(n: Int) = byteArrayOf(n.toByte(), (n ushr 8).toByte(), (n ushr 16).toByte(), (n ushr 24).toByte())
    private fun big(n: Int) = byteArrayOf((n ushr 24).toByte(), (n ushr 16).toByte(), (n ushr 8).toByte(), n.toByte())

    fun comment(t: SongTags): ByteArray {
        val lines = listOfNotNull("TITLE=${t.title}", "ALBUM=${t.album}", "ALBUMARTIST=${t.artist.ifEmpty { t.album }}", "GENRE=Game", t.artist.ifEmpty { null }?.let { "ARTIST=$it" },
            t.composer.ifEmpty { null }?.let { "COMPOSER=$it" }, if (t.number > 0) "TRACKNUMBER=${t.number}" else null,
            if (t.number > 0) "TRACKTOTAL=${t.total}" else null, if (t.year > 0) "DATE=${t.year}" else null).map { it.toByteArray() }
        val maker = "Retro Tracks".toByteArray()
        return lines.fold(small(maker.size) + maker + small(lines.size)) { a, l -> a + small(l.size) + l }
    }

    fun picture(jpeg: ByteArray): ByteArray {
        val o = android.graphics.BitmapFactory.Options().apply { inJustDecodeBounds = true }
        android.graphics.BitmapFactory.decodeByteArray(jpeg, 0, jpeg.size, o)
        val type = "image/jpeg".toByteArray()
        return big(3) + big(type.size) + type + big(0) + big(o.outWidth) + big(o.outHeight) + big(24) + big(0) + big(jpeg.size) + jpeg
    }
}
