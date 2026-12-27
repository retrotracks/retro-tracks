package app.retrotracks.music

import java.nio.ByteBuffer
import java.nio.charset.Charset
import java.nio.charset.CodingErrorAction

/** The reader of games' music (music/src/main/cpp). Every call may take a while: never on the main thread. */
object MusicNative {
    init { System.loadLibrary("retrotracks_music") }

    fun interface Step { fun step(thousandths: Int): Boolean }

    external fun setup(cacheFolder: String)
    external fun switchKeys(path: String)
    external fun harmonixKeys(path: String)
    /** A Switch game's update and DLC files, read with it whenever [game] is opened (empty: forgotten). */
    external fun switchCompanions(game: String, files: Array<String>)
    external fun wiiKeyFrom(path: String): Boolean
    /** The Famicom Disk System's BIOS (disksys.rom): its disks' music is found by running them with it. */
    external fun fdsBios(path: String)

    external fun open(path: String, why: Array<String?>): Long
    external fun close(album: Long)
    external fun scan(album: Long, ready: Boolean, step: Step): Array<String>?
    /** From any thread: the scan that is running gives up within a moment (false again before the next scan). */
    external fun cancel(stop: Boolean)
    /** How many files the last scan on this thread left because they took far too long. */
    external fun cutShort(): Int
    /** Marks this thread as one that looks through games: Stop reaches it anywhere, while a game is being opened too. */
    external fun scanThread(on: Boolean)
    /** Gives up every look that runs now, for good: a reader that did not stop when told reads nothing more. */
    external fun abandon()
    /** Several games at once: a stop for one look alone. [lookBegin] ties it to the thread that looks ([scanThread] false ends that). */
    external fun lookNew(): Long
    external fun lookBegin(look: Long)
    external fun lookStop(look: Long)
    external fun lookFree(look: Long)
    /** What the database knows of an open game: 3 its finished song list, 2 where its music lies, 1 the same of another release, 0 nothing. */
    external fun known(album: Long): Int
    /** The app is out of sight, or in sight again: costly songs are worked out only a little ahead when nobody looks. */
    external fun unseen(on: Boolean)
    /** The page with the song's bar is open: all of a costly song is worked out at once, for jumping about in it. */
    external fun bar(on: Boolean)

    /** What the last look at this game found, as a line for the database of games' music; null when that knew the game. */
    external fun solution(album: Long): ByteArray?
    /** What the open game is known by in the database. */
    external fun gamePrint(album: Long): String
    /** Which game it is: print, family, region, version, known (0, 1, 2 = as a hack), a relative known (0, 1), title. */
    external fun release(album: Long): ByteArray
    /** What the database says now of games looked through before, by print and family: known, a relative known, title; a line each. */
    external fun releases(prints: Array<String>, families: Array<String>): ByteArray
    /** Real names of the songs of the game with this print, a line each: seconds, the reader's name, the real one. */
    external fun knownNames(print: String): ByteArray?
    /** For each game's print a number that changes with its finished song list (0: the database has none). */
    external fun signs(prints: Array<String>): IntArray
    /** The finished song list itself, without the game, as [scan] gives it; null: the database has none. */
    external fun answer(print: String): Array<String>?
    /** Reads a newer database than the one built in from a file; false when it is none, not newer, or for a newer app. */
    external fun useDatabase(path: String): Boolean
    /** The database in use: version, games, games with music, songs, names; and what a database may need of this app. */
    external fun databaseInfo(): IntArray
    /** More lines for the database: how many games they tell something new about. */
    external fun addSolutions(lines: ByteArray): Int
    /** How many games the database knows: in this build, and added since. */
    external fun solutionCounts(): IntArray
    /** Everything that was added goes again; what this build brought stays. */
    external fun forgetSolutions()

    external fun play(album: Long, file: String, subsong: Int, forever: Boolean): Long
    external fun rate(playing: Long): Int
    external fun render(playing: Long, out: ShortArray, frames: Int): Int
    external fun seek(playing: Long, sample: Long)
    /** Is there sound at its place (or the end)? A costly song's may still be in the making: waits up to [ms] for it. */
    external fun ready(playing: Long, ms: Int): Boolean
    external fun position(playing: Long): Long
    external fun stop(playing: Long)
    external fun cover(album: Long, file: String): ByteArray?

    external fun keep(album: Long, files: Array<String>, subs: IntArray, plays: DoubleArray, about: ByteArray, to: String, step: Step): Int
    external fun keptAbout(album: Long): ByteArray?
    external fun copyFile(album: Long, file: String, to: String): Boolean

    external fun mp3Start(rate: Int): Long
    external fun mp3Add(mp3: Long, sound: ShortArray, frames: Int): ByteArray
    external fun mp3End(mp3: Long, info: ByteArray, infoSize: IntArray): ByteArray
}

/** One piece found in a game. [file] is where it lies inside, in the reader's own spelling (%xx for odd letters). */
data class FoundTrack(
    val file: String,
    val subsong: Int,
    val title: String,
    val music: Boolean,
    val seconds: Double,
    val loops: Boolean,
    val rate: Int,
    val channels: Int,
    val gain: Float,
    val loopStart: Long,
    val loopEnd: Long,
    val number: Int,
    val artist: String,
    val album: String,
    val codec: String,
    /** A short tune: a fanfare, "level clear" ([music] is true, too). */
    val jingle: Boolean = false,
) {
    companion object {
        fun of(line: String): FoundTrack? {
            val v = line.split('\t')
            if (v.size < 15) return null
            return FoundTrack(
                file = v[10], subsong = v[0].toInt(), title = words(v[11]), music = v[1] != "0", seconds = v[2].toDouble(),
                loops = v[3] == "1", rate = v[4].toInt(), channels = v[5].toInt(), gain = v[6].toFloat(),
                loopStart = v[7].toLong(), loopEnd = v[8].toLong(), number = v[9].toInt(),
                artist = words(v[12]), album = words(v[13]), codec = words(v[14]), jingle = v[1] == "2",
            )
        }

        /** Text from a game: UTF-8 where it is, Shift JIS otherwise (old Japanese names). */
        fun words(safe: String): String {
            if ('%' !in safe) return safe
            val bytes = java.io.ByteArrayOutputStream()
            var i = 0
            while (i < safe.length) {
                if (safe[i] == '%' && i + 2 < safe.length) { bytes.write(safe.substring(i + 1, i + 3).toInt(16)); i += 3 }
                else { bytes.write(safe[i].code); i++ }
            }
            for (name in listOf("UTF-8", "Shift_JIS", "ISO-8859-1")) {
                val decoder = Charset.forName(name).newDecoder().onMalformedInput(CodingErrorAction.REPORT).onUnmappableCharacter(CodingErrorAction.REPORT)
                runCatching { decoder.decode(ByteBuffer.wrap(bytes.toByteArray())).toString() }.getOrNull()?.let { return it.filter { c -> !c.isISOControl() }.trim() }
            }
            return safe
        }
    }
}

/** A game (or a folder or zip of music) held open. */
class OpenAlbum private constructor(private var handle: Long) : AutoCloseable {
    /** Its pieces, music first; null when [step] stopped it. [ready]: music files someone put together, not a game. */
    fun scan(ready: Boolean, step: MusicNative.Step): List<FoundTrack>? = lines(ready, step)?.mapNotNull { FoundTrack.of(it) }
    /** The same as the reader gives it, a line each: to keep. */
    fun lines(ready: Boolean, step: MusicNative.Step): List<String>? = MusicNative.scan(handle, ready, step)?.asList()

    /** See [MusicNative.known]. */
    fun known(): Int = MusicNative.known(handle)
    /** Where its music lay, for the database; null when the database knew already. */
    fun print(): String = MusicNative.gamePrint(handle)
    /** Which game it is, as [MusicNative.release] gives it. */
    fun release(): List<String> = String(MusicNative.release(handle)).split('\t')
    fun solution(): String? = MusicNative.solution(handle)?.let { String(it) }

    fun play(file: String, subsong: Int, forever: Boolean): OpenTrack? =
        MusicNative.play(handle, file, subsong, forever).takeIf { it != 0L }?.let { OpenTrack(it) }

    fun cover(file: String): ByteArray? = MusicNative.cover(handle, file)

    /**
     * Writes just those bytes of the game that [songs] (file, subsong, seconds) need into the file [to], from which they
     * play the same without the game. How many do; -1 stopped, -2 could not be written. [about] comes back from [about].
     */
    fun keep(songs: List<Triple<String, Int, Double>>, about: String, to: String, step: MusicNative.Step): Int =
        MusicNative.keep(handle, Array(songs.size) { songs[it].first }, IntArray(songs.size) { songs[it].second },
            DoubleArray(songs.size) { songs[it].third }, about.toByteArray(), to, step)

    /** What was written down with kept music; null when this is something else. */
    fun about(): String? = MusicNative.keptAbout(handle)?.let { String(it) }

    /** One of its files as it is (a song recorded as .vgm or .spc). */
    fun copy(file: String, to: String): Boolean = MusicNative.copyFile(handle, file, to)

    @Synchronized override fun close() { if (handle != 0L) MusicNative.close(handle); handle = 0 }

    companion object {
        /** [why] hears "missing", "archive" (7z / RAR), "packing", "locked" or "" (nothing this app can read). */
        fun open(path: String, why: (String) -> Unit = {}): OpenAlbum? {
            val reason = arrayOfNulls<String>(1)
            val handle = MusicNative.open(path, reason)
            if (handle == 0L) { why(reason[0].orEmpty()); return null }
            return OpenAlbum(handle)
        }
    }
}

/** One piece being played; used from one thread. */
class OpenTrack internal constructor(private var handle: Long) : AutoCloseable {
    val rate: Int = MusicNative.rate(handle)
    fun render(out: ShortArray, frames: Int): Int = if (handle == 0L) 0 else MusicNative.render(handle, out, frames)
    fun seek(seconds: Double) { if (handle != 0L) MusicNative.seek(handle, (seconds * rate).toLong()) }
    /** False when the sound here is still being made and isn't there within [ms]. */
    fun ready(ms: Int): Boolean = handle == 0L || MusicNative.ready(handle, ms)
    val seconds: Double get() = if (handle == 0L) 0.0 else MusicNative.position(handle).toDouble() / rate
    override fun close() { if (handle != 0L) MusicNative.stop(handle); handle = 0 }
}
