package app.retrotracks

import android.content.Context
import android.database.sqlite.SQLiteDatabase
import android.os.StatFs
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.flow.MutableStateFlow
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import kotlin.concurrent.thread

/**
 * Moves the app's folder to another place: looks at what has to be copied and whether there is room, copies it, compares every
 * copy with its original, and only then goes on in the new folder. Until that moment all is as it was, whatever goes wrong.
 *
 * The old folder stays until the user says it may go. Where it is, and which files in it were copied, is remembered: only those
 * are ever deleted. What was put there since, or is another version than the one at the new place, stays.
 */
object DataMove {
    /** A file of a folder that was copied, as it was then. */
    class One(val name: String, val length: Long, val modified: Long)

    /** What a move takes. [other]: files the new place has in another version, which stay as they are there. */
    class Plan(val from: File, val to: File, val copy: List<File>, val there: List<File>, val other: Int, val bytes: Long, val needed: Long, val free: Long, val found: DataFolder.Found?) {
        val fits get() = free >= needed
    }

    /** A folder that was used before, and the files in it that were copied. */
    class Orphan(val dir: File, val time: Long, val files: List<One>) { val bytes = files.sumOf { it.length } }

    sealed interface State {
        class Look(val to: File) : State
        class Full(val plan: Plan) : State
        class Ask(val plan: Plan) : State
        /** [part]: 0 to 1, or less than 0 while that isn't known. */
        class Work(val title: String, val text: String, val part: Float, val canStop: Boolean = true) : State
        /** [old]: the folder it came from, when it can go. */
        class Done(val to: File, val old: Orphan?, val other: Int) : State
        class Failed(val why: String) : State
    }

    val state = MutableStateFlow<State?>(null)
    val running get() = state.value.let { it is State.Work || it is State.Look }
    @Volatile private var stop = false
    fun stop() { stop = true }
    fun close() { if (!running) state.value = null }
    private class Stopped : Exception()
    private fun going() { if (stop) throw Stopped() }

    private fun work(name: String, c: Context, what: () -> State?) {
        val looking = state.value is State.Look
        stop = false
        thread(name = name) {
            state.value = try { what() } catch (_: Stopped) {
                Jobs.note(c, "Moving the folder: stopped"); if (looking) null else State.Failed(tr("Stopped. The folder is where it was."))
            } catch (e: Throwable) {
                Jobs.note(c, "Moving the folder: FAILED $e")
                State.Failed((e.message?.takeIf { e is IllegalStateException } ?: tr("Not all files could be copied.")) + "\n\n" + tr("The folder is where it was, and nothing in it was changed."))
            }
        }
    }

    // (Android writes into these markers itself, each time it looks through a folder: that one is there is all they say.)
    private fun marker(f: File) = f.name == ".nomedia"
    private fun alike(a: File, b: File) = if (marker(a)) b.isFile else SongFiles.same(a, b)

    // ---- before ----------------------------------------------------------------------------------------------------------

    /** Looks at what moving to [to] takes, and asks. */
    fun look(context: Context, to: File) {
        val c = context.applicationContext
        if (running) return
        state.value = State.Look(to)
        work("move-look", c) {
            val from = DataFolder.get(c)
            when {
                to.path == from.path -> State.Failed(tr("The folder is there already"))
                // (One in the other would be copied into itself.)
                to.path.startsWith(from.path + "/") -> State.Failed(tr("Pick a folder outside the one that is used now."))
                !DataFolder.writable(to) -> State.Failed(tr("That folder can't be used. Pick one in the phone's storage or on a memory card."))
                else -> plan(c, from, to).let { if (it.fits) State.Ask(it) else State.Full(it) }
            }
        }
    }

    private fun plan(c: Context, from: File, to: File): Plan {
        val copy = ArrayList<File>(); val there = ArrayList<File>(); var other = 0
        for (f in DataFolder.files(from)) {
            going()
            val t = File(to, f.relativeTo(from).path)
            if (!t.exists()) copy += f else if (alike(f, t)) there += f else other++
        }
        val disk = StatFs(generateSequence(to) { it.parentFile }.first { it.exists() }.path)
        // (A file takes whole blocks: on a large card those are 128 KB each.)
        val block = disk.blockSizeLong.coerceAtLeast(1)
        fun room(bytes: Long) = (bytes + block - 1) / block * block
        return Plan(from, to, copy, there, other, copy.sumOf { it.length() }, copy.sumOf { room(it.length()) } + room(c.getDatabasePath(SoundTracker.FILE).length()), disk.availableBytes, DataFolder.about(c, to))
    }

    // ---- the move --------------------------------------------------------------------------------------------------------

    fun start(context: Context, to: File) {
        val c = context.applicationContext
        if (running) return
        if (DataFolder.busy()) { state.value = State.Failed(tr("Wait until the other work is done.")); return }
        state.value = State.Work(tr("Moving the folder"), tr("Looking…"), -1f)
        MusicJobService.start(c)
        work("move-folder", c) { move(c, to) }
    }

    private fun move(c: Context, to: File): State {
        val from = DataFolder.get(c)
        // (Looked at once more: the question may have stood there for a while.)
        val plan = plan(c, from, to)
        if (!plan.fits) return State.Full(plan)
        Jobs.note(c, "Moving the folder: ${plan.copy.size} files, ${bytesText(plan.bytes)}, from $from to $to" + if (plan.other > 0) ", ${plan.other} are there in another version" else "")
        val made = ArrayList<File>(); val dirs = ArrayList<File>()
        fun folder(d: File) {
            if (d.isDirectory) return
            d.parentFile?.let(::folder)
            if (d.mkdir()) dirs += d
            check(d.isDirectory) { tr("That folder can't be written to.") }
        }
        var moved = false
        try {
            folder(to)
            val buffer = ByteArray(1 shl 20)
            var done = 0L
            for ((i, f) in plan.copy.withIndex()) {
                val t = File(to, f.relativeTo(from).path)
                folder(t.parentFile!!)
                val part = File(t.parentFile, ".${t.name}.part")
                Jobs.temp(part)
                try {
                    f.inputStream().use { a ->
                        FileOutputStream(part).use { b ->
                            while (true) {
                                going()
                                state.value = State.Work(tr("Copying files"), tr("{1} of {2}", (i + 1).said(), plan.copy.size.said()) + "  ·  " + bytesText(done) + " / " + bytesText(plan.bytes), if (plan.bytes > 0) done.toFloat() / plan.bytes else 0f)
                                val n = a.read(buffer)
                                if (n < 0) break
                                b.write(buffer, 0, n); done += n
                            }
                            // (On the card itself, not on its way there: what can't be written says so here.)
                            b.fd.sync()
                        }
                    }
                    part.setLastModified(f.lastModified())
                    // (This never goes over a file that is there. Android may have put a marker there itself.)
                    if (!marker(f) || !t.exists()) java.nio.file.Files.move(part.toPath(), t.toPath())
                    made += t
                } finally { part.delete(); Jobs.tempDone(part) }
            }
            val all = plan.copy + plan.there
            val size = all.sumOf { it.length() }
            val old = ArrayList<One>()
            done = 0
            for ((i, f) in all.withIndex()) {
                going()
                state.value = State.Work(tr("Comparing the copies"), tr("{1} of {2}", (i + 1).said(), all.size.said()), if (size > 0) done.toFloat() / size else 0f)
                val name = f.relativeTo(from).path
                old += One(name, f.length(), f.lastModified())
                check(alike(f, File(to, name))) { tr("A copy is not like its original: {1}", name) }
                done += f.length()
            }
            going()
            state.value = State.Work(tr("Moving the folder"), tr("Almost done"), 1f, false)
            // (Written down first: should the app end right here, the old folder is known.)
            remember(c, from, old)
            val before = tracker(c, from)
            val own = Soundtracks.prefs(c).getString("folder", null)
            DataFolder.set(c, to)
            moved = true
            forget(c, to)
            if (own != null && own.startsWith(from.path + "/")) Soundtracks.setFolder(c, to.path + own.removePrefix(from.path))
            Soundtracks.db(c).moveFolder(from.path, to.path)
            runCatching { SoundTracker.moved(c) }.onFailure { Jobs.note(c, "Moving the folder: the tracker FAILED $it") }
            val settings = runCatching { SettingsFile.moved(c) }.onFailure { Jobs.note(c, "Moving the folder: the settings FAILED $it") }.isSuccess
            Soundtracks.changed()
            HomeFiles.shown()
            // The tracker's copy is written anew there, not copied. The old one may go when the new one is whole and knows as much.
            val now = tracker(c, to)
            val whole = now != null && now >= (before ?: 0)
            if (whole) remember(c, from, old + DataFolder.WRITTEN.filter { settings || it != SettingsFile.FILE }.map { File(from, it) }.filter { it.isFile }.map { One(it.name, it.length(), it.lastModified()) })
            Jobs.note(c, "Moving the folder: done, ${old.size} files are alike" + if (whole) "" else ", the tracker's copy is not there yet")
            return State.Done(to, if (whole) orphans(c).firstOrNull { it.dir.path == from.path } else null, plan.other)
        } finally {
            // (Only what was made here a moment ago.)
            if (!moved) { made.forEach { it.delete() }; dirs.asReversed().forEach { it.delete() } }
        }
    }

    /** How many games the tracker's copy in [dir] knows; null when there is none that is whole. */
    private fun tracker(c: Context, dir: File): Int? {
        val f = File(dir, SoundTracker.FILE)
        if (!f.isFile) return null
        val tmp = File(c.cacheDir, "tracker-check.db")
        return try {
            f.copyTo(tmp, true)
            SQLiteDatabase.openDatabase(tmp.path, null, SQLiteDatabase.OPEN_READWRITE) { }.use { db ->
                if (db.rawQuery("PRAGMA quick_check(1)", null).use { it.moveToFirst() && it.getString(0) == "ok" }) db.rawQuery("SELECT COUNT(*) FROM games", null).use { it.moveToFirst(); it.getInt(0) } else null
            }
        } catch (_: Exception) { null } finally { SQLiteDatabase.deleteDatabase(tmp) }
    }

    // ---- the old folders -------------------------------------------------------------------------------------------------

    private fun store(c: Context) = File(c.filesDir, "old-folders.json")
    private fun read(c: Context): List<Orphan> = runCatching {
        val a = JSONArray(store(c).takeIf { it.isFile }?.readText() ?: "[]")
        (0 until a.length()).map { a.getJSONObject(it) }.map { o ->
            val l = o.getJSONArray("files")
            Orphan(File(o.getString("dir")), o.getLong("time"), (0 until l.length()).map { l.getJSONArray(it) }.map { One(it.getString(0), it.getLong(1), it.getLong(2)) })
        }
    }.getOrElse { android.util.Log.w("DataMove", "old folders: $it"); emptyList() }
    private fun write(c: Context, l: List<Orphan>) = SafeWrite.write(store(c)) { out ->
        out.write(JSONArray().apply {
            for (o in l) put(JSONObject().put("dir", o.dir.path).put("time", o.time).put("files", JSONArray().apply { for (f in o.files) put(JSONArray().put(f.name).put(f.length).put(f.modified)) }))
        }.toString().toByteArray())
    }
    @Synchronized private fun remember(c: Context, dir: File, files: List<One>) = write(c, read(c).filter { it.dir.path != dir.path } + listOf(Orphan(dir, System.currentTimeMillis(), files)).filter { files.isNotEmpty() })
    @Synchronized private fun forget(c: Context, dir: File) { val l = read(c); if (l.any { it.dir.path == dir.path }) write(c, l.filter { it.dir.path != dir.path }) }

    /** It is the file that was copied: as it was then, or like the one in the folder that is used now. */
    private fun mine(dir: File, now: File, o: One): Boolean {
        val f = File(dir, o.name)
        return f.isFile && (marker(f) || f.length() == o.length) && (marker(f) || f.lastModified() == o.modified || o.name !in DataFolder.WRITTEN && SongFiles.same(f, File(now, o.name)))
    }

    /** The folders used before that are still there, with what of theirs is left. Not for the screen's thread. */
    fun orphans(c: Context): List<Orphan> {
        val now = DataFolder.get(c)
        val out = ArrayList<Orphan>()
        for (o in read(c)) {
            if (o.dir.path == now.path) continue
            // (On a card that is out it waits until the card is back.)
            if (DataFolder.storages(c).none { o.dir.path.startsWith(it.path + "/") }) continue
            val left = o.files.filter { mine(o.dir, now, it) }
            if (left.isEmpty()) forget(c, o.dir) else out += Orphan(o.dir, o.time, left)
        }
        return out
    }

    /** Deletes the copied files of an old folder for good. Only ever because the user said so. */
    fun delete(context: Context, o: Orphan) {
        val c = context.applicationContext
        if (running) return
        state.value = State.Work(tr("Deleting the old files"), "", 0f, false)
        thread(name = "old-folder") {
            val said = try {
                val now = DataFolder.get(c)
                // (With the new folder on a card that is out, these are the only ones there are.)
                if (now.path == o.dir.path || !File(now, SoundTracker.FILE).isFile) tr("The folder used now isn't there. The old files stay.")
                else {
                    var stuck = 0; var gone = 0
                    for (f in o.files) if (mine(o.dir, now, f)) { if (File(o.dir, f.name).delete()) gone++ else stuck++ }
                    // (A folder that still holds something isn't deleted by this.)
                    o.dir.walkBottomUp().onFail { _, _ -> }.filter { it.isDirectory }.toList().forEach { it.delete() }
                    val left = if (o.dir.isDirectory) o.dir.walkTopDown().count { it.isFile } else 0
                    if (stuck == 0) forget(c, o.dir)
                    Jobs.note(c, "The old folder ${o.dir}: $gone files deleted, $left stay")
                    if (stuck > 0) trPlural(stuck, "{1} file could not be deleted", "{1} files could not be deleted", stuck.said())
                    else if (left > 0) trPlural(left, "Deleted. {1} file that isn't in the new folder stays.", "Deleted. {1} files that aren't in the new folder stay.", left.said())
                    else tr("The old files are deleted")
                }
            } catch (e: Exception) { Jobs.note(c, "The old folder ${o.dir}: FAILED $e"); tr("Some could not be deleted") }
            state.value = null
            changes.value++
            android.os.Handler(android.os.Looper.getMainLooper()).post { toast(c, said) }
        }
    }

    /** Goes up when an old folder went, or the folder moved: pages that show them look again. */
    val changes = MutableStateFlow(0)
}

/** Shown over any page while the folder is moved: how far it is, and what the user has to decide. */
@Composable
fun DataMoveHost() {
    val c = LocalContext.current
    val s by DataMove.state.collectAsState()
    @Composable fun one(title: String, text: String, button: String, part: Float?, act: () -> Unit) = AlertDialog(onDismissRequest = { if (part == null) act() }, title = { Text(title) }, text = {
        Column {
            Text(text)
            if (part != null) { if (part < 0) LinearProgressIndicator(Modifier.fillMaxWidth().padding(top = 10.dp)) else LinearProgressIndicator({ part }, Modifier.fillMaxWidth().padding(top = 10.dp)) }
        }
    }, confirmButton = { if (button.isNotEmpty()) TextButton(act, Modifier.focusRing(RoundedCornerShape(20.dp), zoom = false)) { Text(button) } })
    when (val x = s) {
        null -> {}
        is DataMove.State.Look -> one(tr("Move the folder"), tr("Looking at what has to be copied…"), tr("Stop"), -1f) { DataMove.stop() }
        is DataMove.State.Work -> one(x.title, x.text, if (x.canStop) tr("Stop") else "", x.part) { DataMove.stop() }
        is DataMove.State.Failed -> one(tr("Move the folder"), x.why, tr("Close"), null) { DataMove.close() }
        is DataMove.State.Full -> one(tr("Not enough storage"), placeName(x.plan.to) + "\n\n" + tr("Free space: {1}", bytesText(x.plan.free)) + "\n" + tr("Needed space: {1}", bytesText(x.plan.needed)), tr("Close"), null) { DataMove.close() }
        is DataMove.State.Ask -> ConfirmDialog(tr("Move the folder?"), listOfNotNull(placeName(x.plan.to),
            x.plan.found?.takeIf { it.games + it.lists + it.favourites > 0 }?.let { tr("It is from before: {1}. That is added to what is here.", it.words(false)) },
            (if (x.plan.copy.isEmpty()) tr("No files have to be copied.") else trPlural(x.plan.copy.size, "{1} file to copy: {2}", "{1} files to copy: {2}", x.plan.copy.size.said(), bytesText(x.plan.bytes))) + "\n" + tr("Free space: {1}", bytesText(x.plan.free)),
            if (x.plan.other > 0) trPlural(x.plan.other, "{1} file is there already in another version. Both stay where they are.", "{1} files are there already in another version. Both stay where they are.", x.plan.other.said()) else null).joinToString("\n\n"),
            tr("Move"), tr("Cancel"), onYes = { DataMove.start(c, x.plan.to) }, onNo = { DataMove.close() })
        is DataMove.State.Done -> {
            val old = x.old
            val other = if (x.other > 0) "\n\n" + trPlural(x.other, "{1} file was there already in another version: the old one stays in the old folder.", "{1} files were there already in another version: the old ones stay in the old folder.", x.other.said()) else ""
            fun close() { DataMove.close(); DataMove.changes.value++ }
            if (old == null) one(tr("Copying complete!"), tr("The folder is now: {1}", placeName(x.to)) + other, tr("Close"), null) { close() }
            else ConfirmDialog(tr("Copying complete!"), tr("Delete old files?") + "\n\n" + placeName(old.dir) + "  ·  " + bytesText(old.bytes) + other, tr("Yes"), tr("No"),
                onYes = { close(); DataMove.delete(c, old) }, onNo = { close(); toast(c, tr("The old folder is listed in Manage data")) })
        }
    }
}
