package app.retrotracks

import android.content.Context
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.background
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.Checkbox
import androidx.compose.material3.FilterChip
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.text.DateFormat
import java.util.Date

/** What the page "Manage data" lists: the music ([SoundData]), and the media this app keeps itself. */
enum class DataKind(val title: String, val about: String) {
    EXPORTS(SoundData.Kind.EXPORTS.title, SoundData.Kind.EXPORTS.about),
    FILES(SoundData.Kind.FILES.title, SoundData.Kind.FILES.about),
    KEPT(SoundData.Kind.KEPT.title, SoundData.Kind.KEPT.about),
    SETS(SoundData.Kind.SETS.title, SoundData.Kind.SETS.about),
    ART("Box art", "Downloaded for your games, or chosen by you"),
    VIDEOS("Game videos", "Downloaded from ScreenScraper"),
    /** (Only in the recycle bin: they have a page of their own.) */
    KEYS("Keys", "Files from your own console")
}

/** One thing to recycle: a game's exported songs, its kept music, its picture... [files] go together. */
class DataItem(val kind: DataKind, val system: String, val label: String, val files: List<File>, val count: Int, val bytes: Long, val modified: Long, val note: String = "")

object AppData {
    /** What the last look found; null: not looked yet. */
    @Volatile var last: List<DataItem>? = null
        private set

    private fun of(m: SoundData.Item) = DataItem(DataKind.valueOf(m.kind.name), m.system, m.label, m.files, m.count, m.bytes, m.modified, m.note)

    /** Not for the screen's thread. */
    fun look(c: Context, step: (String) -> Unit): List<DataItem> {
        val out = ArrayList<DataItem>()
        runCatching { SoundData.list(c) { step(tr(it.title)) }.mapTo(out, ::of) }.onFailure { android.util.Log.w("AppData", "music: $it") }
        // (Only what lies in the app's own folders: a media folder that was picked belongs to another app.)
        for ((kind, what) in listOf(DataKind.ART to HomeFiles.COVERS, DataKind.VIDEOS to HomeFiles.VIDEOS)) {
            step(tr(kind.title))
            for (m in HomeFiles.all(c, what)) out += DataItem(kind, m.system, LibraryDb.cleanTitle(m.file.nameWithoutExtension), listOf(m.file), 1, m.file.length(), m.file.lastModified(), if (m.mine) tr("Yours") else "")
        }
        last = out
        return out
    }

    /** To the recycle bin: what could not be moved. Not for the screen's thread. */
    fun recycle(c: Context, items: List<DataItem>, step: (Int) -> Unit = {}): List<String> {
        val stuck = ArrayList<String>()
        val gone = HashSet<DataItem>()
        items.forEachIndexed { i, item ->
            step(i)
            val left = RecycleBin.put(c, item)
            stuck += left
            if (left.isEmpty()) gone += item
            // (The collection's picture isn't fetched again at once.)
            if (item.kind == DataKind.ART) for (f in item.files) if (!f.exists()) runCatching { BoxArt.unwanted(c, item.system, f.nameWithoutExtension, true) }
        }
        last = last?.filter { it !in gone }
        changed(c, items.map { it.kind })
        Jobs.note(c, "Recycled ${gone.size} of ${items.size}: ${bytesText(gone.sumOf { it.bytes })}" + if (stuck.isEmpty()) "" else ", not moved: ${stuck.take(5)}")
        return stuck
    }

    /** What shows these files looks again. */
    fun changed(c: Context, kinds: Collection<DataKind>) {
        if (kinds.any { it != DataKind.ART && it != DataKind.VIDEOS && it != DataKind.KEYS }) SoundData.moved(c)
        if (DataKind.ART in kinds || DataKind.VIDEOS in kinds) HomeFiles.shown()
    }
    fun forget() { last = null }

    /** The same for the pages all of Soundtracks shares. */
    internal fun recycleMusic(c: Context, items: List<SoundData.Item>) = recycle(c, items.map(::of))
}

/** Music files to the recycle bin: what could not be moved. */
fun recycleMusic(context: Context, items: List<SoundData.Item>): List<String> = AppData.recycleMusic(context, items)

/**
 * What was recycled waits here, in the app's folder, until the user empties it: nothing in it goes by itself. Each entry is a
 * folder with the files (without their names, so no other app lists them) and entry.json, which says where each came from.
 * What is put back never goes over a file that is in its place now.
 */
object RecycleBin {
    private fun root(c: Context) = File(DataFolder.get(c), "recycle-bin")

    /** Where a file came from; one in the app's folder goes by its place in it, so the folder can be moved. */
    private fun short(c: Context, f: File) = DataFolder.get(c).path.let { if (f.path.startsWith("$it/")) "@/" + f.path.removePrefix("$it/") else f.path }
    private fun long(c: Context, path: String) = if (path.startsWith("@/")) File(DataFolder.get(c), path.drop(2)) else File(path)

    class Part(val from: File, val file: File)
    class Entry(val dir: File, val time: Long, val kind: DataKind, val system: String, val label: String, val note: String, val parts: List<Part>) {
        val bytes = parts.sumOf { p -> p.file.walkTopDown().filter { it.isFile }.sumOf { it.length() } }
    }

    /** Moves a file or folder; to another storage it is copied whole first, and only then taken from here. */
    private fun move(from: File, to: File): Boolean {
        to.parentFile?.mkdirs()
        if (to.exists()) return false
        if (from.renameTo(to)) return true
        val tmp = File(to.parentFile, "." + to.name + ".part")
        Jobs.temp(tmp)
        return try {
            from.walkTopDown().forEach { f ->
                val t = if (f == from) tmp else File(tmp, f.relativeTo(from).path)
                if (f.isDirectory) t.mkdirs() else { f.copyTo(t, true); t.setLastModified(f.lastModified()); check(t.length() == f.length()) { "the copy is not whole" } }
            }
            check(!to.exists() && tmp.renameTo(to)) { "rename" }
            from.deleteRecursively()
            true
        } catch (e: Exception) { android.util.Log.w("RecycleBin", "$from: $e"); false } finally { if (tmp.exists()) tmp.deleteRecursively(); Jobs.tempDone(tmp) }
    }

    private fun write(c: Context, dir: File, time: Long, kind: DataKind, system: String, label: String, note: String, parts: List<Part>) = SafeWrite.write(File(dir, "entry.json")) { o ->
        o.write(JSONObject().put("time", time).put("kind", kind.name).put("system", system).put("label", label).put("note", note)
            .put("parts", JSONArray().apply { for (p in parts) put(JSONObject().put("from", short(c, p.from)).put("file", p.file.name)) }).toString().toByteArray())
    }

    /** Puts an item in the bin: what could not be moved. */
    fun put(c: Context, item: DataItem): List<String> = runCatching {
        val root = root(c)
        root.mkdirs(); File(root, ".nomedia").let { if (!it.exists()) it.writeText("") }
        val now = System.currentTimeMillis()
        val dir = generateSequence(0) { it + 1 }.map { File(root, "$now-$it") }.first { it.mkdir() || !root.canWrite() }
        val plan = item.files.filter { it.exists() }.mapIndexed { i, f -> Part(f, File(dir, "$i")) }
        // (Written first: cut short, what was moved by then still shows in the bin.)
        write(c, dir, now, item.kind, item.system, item.label, item.note, plan)
        val stuck = plan.filterNot { move(it.from, it.file) }
        if (stuck.size == plan.size) dir.deleteRecursively() else if (stuck.isNotEmpty()) write(c, dir, now, item.kind, item.system, item.label, item.note, plan - stuck.toSet())
        // An empty folder of a game's exports has nothing left to say.
        if (item.kind == DataKind.EXPORTS) item.files.mapNotNull { it.parentFile }.distinct().forEach { d -> if (d.list()?.isEmpty() == true) d.delete() }
        stuck.map { it.from.path }
    }.getOrElse { android.util.Log.w("RecycleBin", "${item.label}: $it"); item.files.map { f -> f.path } }

    /** What it holds, the last first. */
    fun entries(c: Context): List<Entry> = root(c).listFiles { d -> File(d, "entry.json").isFile }.orEmpty().mapNotNull { d ->
        runCatching {
            val o = JSONObject(File(d, "entry.json").readText())
            val a = o.getJSONArray("parts")
            Entry(d, o.getLong("time"), DataKind.valueOf(o.getString("kind")), o.getString("system"), o.getString("label"), o.optString("note"),
                (0 until a.length()).map { a.getJSONObject(it) }.map { Part(long(c, it.getString("from")), File(d, File(it.getString("file")).name)) }.filter { it.file.exists() })
        }.getOrNull()
    }.filter { it.parts.isNotEmpty() }.sortedByDescending { it.time }

    /**
     * Back to where it came from. A song, or a soundtrack, whose place is taken comes back as "Name (2)"; a game's picture, video
     * or kept music stays in the bin then, as the game can have only one. True: nothing of it is left here.
     */
    fun restore(c: Context, e: Entry): Boolean {
        val stuck = e.parts.filterNot { p ->
            var to = p.from
            if (e.kind == DataKind.EXPORTS || e.kind == DataKind.FILES || e.kind == DataKind.SETS) {
                val ending = if (p.file.isDirectory || to.extension.isEmpty()) "" else "." + to.extension
                val name = to.name.removeSuffix(ending)
                var n = 2
                while (to.exists()) to = File(p.from.parentFile, "$name (${n++})$ending")
            }
            move(p.file, to).also { if (it && e.kind == DataKind.ART) BoxArt.unwanted(c, e.system, to.nameWithoutExtension, false) }
        }
        if (stuck.isEmpty()) e.dir.deleteRecursively() else write(c, e.dir, e.time, e.kind, e.system, e.label, e.note, stuck)
        // (Other music players find the songs again.)
        if (e.kind == DataKind.EXPORTS) android.media.MediaScannerConnection.scanFile(c, e.parts.map { it.from.path }.toTypedArray(), null, null)
        return stuck.isEmpty()
    }

    /** For good. Only ever because the user said so. */
    fun delete(e: Entry) = e.dir.deleteRecursively()
}

// ---- the pages -------------------------------------------------------------------------------------------------------

/** A line with a size and a bar for its share of the largest one. [ticked]: a box to tick stands before it. */
@Composable
private fun SizeRow(title: String, about: String?, bytes: Long, most: Long, ticked: Boolean? = null, onClick: () -> Unit) {
    val shape = RoundedCornerShape(10.dp)
    Row(Modifier.fillMaxWidth().focusRing(shape, zoom = false).clip(shape)
        .then(if (ticked == null) Modifier.clickable(onClick = onClick) else Modifier.toggleable(ticked, role = Role.Checkbox) { onClick() })
        .padding(start = if (ticked == null) 10.dp else 0.dp, end = 10.dp, top = 6.dp, bottom = 6.dp), verticalAlignment = Alignment.CenterVertically) {
        if (ticked != null) Checkbox(ticked, null, Modifier.padding(horizontal = 10.dp))
        Column(Modifier.weight(1f)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(title, Modifier.weight(1f), style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.Bold, maxLines = 1, overflow = TextOverflow.Ellipsis)
                Text(bytesText(bytes), Modifier.padding(start = 8.dp), style = MaterialTheme.typography.bodyMedium)
            }
            if (most > 0) Box(Modifier.padding(vertical = 4.dp).fillMaxWidth().height(6.dp).clip(RoundedCornerShape(3.dp)).background(MaterialTheme.colorScheme.surfaceVariant)) {
                Box(Modifier.fillMaxHeight().fillMaxWidth(if (bytes == 0L) 0f else (bytes.toFloat() / most).coerceIn(0.005f, 1f)).clip(RoundedCornerShape(3.dp)).background(MaterialTheme.colorScheme.primary))
            }
            if (!about.isNullOrEmpty()) Text(about, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 2, overflow = TextOverflow.Ellipsis)
        }
        if (ticked == null) Text("›", Modifier.padding(start = 10.dp), style = MaterialTheme.typography.titleLarge, color = MaterialTheme.colorScheme.primary)
    }
}

/** Settings → Manage data: what this app made or downloaded, by kind, and the recycle bin. */
@Composable
fun DataScreen(shell: Shell) {
    val c = shell.activity
    var step by remember { mutableStateOf("") }
    var list by remember { mutableStateOf(AppData.last) }
    var bin by remember { mutableStateOf<List<RecycleBin.Entry>?>(null) }
    var old by remember { mutableStateOf<List<DataMove.Orphan>>(emptyList()) }
    var deleting by remember { mutableStateOf<DataMove.Orphan?>(null) }
    val changes by DataMove.changes.collectAsState()
    LaunchedEffect(changes) { old = withContext(Dispatchers.IO) { DataMove.orphans(c) } }
    // (Looked through anew each time; what was found last stands there meanwhile.)
    LaunchedEffect(Unit) {
        bin = withContext(Dispatchers.IO) { RecycleBin.entries(c) }
        list = withContext(Dispatchers.IO) { AppData.look(c) { step = it } }
    }
    Column(Modifier.fillMaxSize()) {
        TopBar(tr("Manage data"), shell::back)
        val l = list
        if (l == null || bin == null) {
            Column(Modifier.padding(20.dp)) { Text(tr("Looking…") + "  " + step); LinearProgressIndicator(Modifier.fillMaxWidth().padding(top = 8.dp)) }
            return@Column
        }
        val byKind = (DataKind.entries - DataKind.KEYS).map { k -> k to l.filter { it.kind == k } }
        val most = byKind.maxOf { (_, i) -> i.sumOf { it.bytes } }
        WrapColumn(contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp)) {
            item { Text(tr("Made or downloaded by Retro Tracks: {1}", bytesText(l.sumOf { it.bytes })), Modifier.padding(horizontal = 10.dp, vertical = 6.dp), style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold) }
            items(byKind, key = { it.first.name }) { (k, i) ->
                SizeRow(tr(k.title), tr(k.about) + "  ·  " + (if (i.isEmpty()) tr("none") else gamesText(i)), i.sumOf { it.bytes }, most) { shell.open(Screen.DataList(k.name)) }
            }
            if (MediaFolder.picked(c) != null) item {
                Text(tr("The media folder you picked belongs to another app too, so its box art and videos aren't listed here."), Modifier.padding(horizontal = 10.dp, vertical = 6.dp),
                    style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            item { SettingsGroup(tr("Recycled")) }
            item {
                val b = bin.orEmpty()
                SizeRow(tr("Recycle bin"), if (b.isEmpty()) tr("Empty") else trPlural(b.size, "{1} item  ·  stays until you empty it", "{1} items  ·  stay until you empty it", b.size.said()), b.sumOf { it.bytes }, 0) { shell.open(Screen.Bin) }
            }
            if (old.isNotEmpty()) item { SettingsGroup(tr("Left from moving the folder")) }
            items(old, key = { "old-" + it.dir.path }) { o -> SizeRow(tr("Orphaned data folder"), placeName(o.dir) + "  ·  " + trPlural(o.files.size, "{1} file", "{1} files", o.files.size.said()), o.bytes, 0) { deleting = o } }
        }
    }
    deleting?.let { o ->
        ConfirmDialog(tr("Delete old files?"), placeName(o.dir) + "\n\n" + trPlural(o.files.size, "{1} file ({2}) that was copied to the new folder is deleted for good.", "{1} files ({2}) that were copied to the new folder are deleted for good.", o.files.size.said(), bytesText(o.bytes)) +
            "\n\n" + tr("Used now: {1}", placeName(DataFolder.get(c))), tr("Delete"), tr("Cancel"), onYes = { deleting = null; DataMove.delete(c, o) }, onNo = { deleting = null })
    }
}

/** (A game that is there as MP3 and as FLAC is one game.) */
private fun gamesText(l: List<DataItem>) = l.distinctBy { it.system + "\t" + it.label }.size.let { trPlural(it, "{1} game", "{1} games", it.said()) }

/** While files are moved: how far it is. */
@Composable
private fun Busy(text: String?) {
    if (text != null) Column(Modifier.padding(horizontal = 20.dp, vertical = 8.dp)) { Text(text); LinearProgressIndicator(Modifier.fillMaxWidth().padding(top = 6.dp)) }
}

/** One kind of files: each game's, under its console. What is ticked goes to the recycle bin. */
@Composable
fun DataListScreen(shell: Shell, kindName: String) {
    val c = shell.activity
    val scope = rememberCoroutineScope()
    val kind = remember { DataKind.valueOf(kindName) }
    val p = remember { Soundtracks.prefs(c) }
    var tick by remember { mutableIntStateOf(0) }
    var byName by remember { mutableStateOf(p.getBoolean("data_by_name", false)) }
    var all by remember { mutableStateOf(AppData.last) }
    LaunchedEffect(tick) { all = AppData.last ?: withContext(Dispatchers.IO) { AppData.look(c) {} } }
    var picked by remember { mutableStateOf<Set<DataItem>>(emptySet()) }
    var asking by remember { mutableStateOf(false) }
    var busy by remember { mutableStateOf<String?>(null) }
    val date = remember { DateFormat.getDateInstance(DateFormat.MEDIUM) }
    fun ask() { if (busy != null) return; if (picked.isEmpty()) toast(c, tr("Select something first")) else if (DataFolder.busy()) toast(c, tr("Wait until the other work is done.")) else asking = true }
    Column(Modifier.fillMaxSize().onPreviewKeyEvent { e ->
        if (e.nativeKeyEvent.keyCode != android.view.KeyEvent.KEYCODE_BUTTON_X) return@onPreviewKeyEvent false
        if (e.type == KeyEventType.KeyUp) ask()
        true
    }) {
        TopBar(tr(kind.title), shell::back)
        val l = remember(all) { all?.filter { it.kind == kind } }
        if (l == null) { Text(tr("Looking…"), Modifier.padding(20.dp)); return@Column }
        if (l.isEmpty()) { Text(tr("Nothing here."), Modifier.padding(20.dp)); return@Column }
        val order = remember(l, byName) { if (byName) compareBy<DataItem, String>(String.CASE_INSENSITIVE_ORDER) { it.label } else compareByDescending { it.bytes } }
        val consoles = remember(l, order) {
            l.groupBy { it.system }.map { (s, i) -> Triple(s, if (s.isEmpty() || s == "other") tr("Other") else consoleName(shell, s), i.sortedWith(order)) }
                .let { g -> if (byName) g.sortedBy { it.second.lowercase() } else g.sortedByDescending { (_, _, i) -> i.sumOf { it.bytes } } }
        }
        val pad = LocalPadMode.current
        val said = if (picked.isEmpty()) tr("Move to the recycle bin") else tr("Move {1} to the recycle bin", bytesText(picked.sumOf { it.bytes }))
        WrapColumn(Modifier.weight(1f), contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp)) {
            item {
                Row(Modifier.padding(horizontal = 6.dp), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    fun sort(v: Boolean) { byName = v; p.edit().putBoolean("data_by_name", v).apply() }
                    FilterChip(!byName, { sort(false) }, { Text(tr("Largest first")) }, Modifier.focusRing(RoundedCornerShape(8.dp), zoom = false))
                    FilterChip(byName, { sort(true) }, { Text(tr("By name")) }, Modifier.focusRing(RoundedCornerShape(8.dp), zoom = false))
                }
            }
            item { SizeRow(tr("Select all"), gamesText(l), l.sumOf { it.bytes }, 0, picked.size == l.size) { picked = if (picked.size == l.size) emptySet() else l.toSet() } }
            for ((system, name, games) in consoles) {
                val whole = picked.containsAll(games)
                item(key = "console-$system") {
                    Column { SettingsGroup(name); if (games.size > 1) SizeRow(tr("All of {1}", name), gamesText(games), games.sumOf { it.bytes }, 0, whole) { picked = if (whole) picked - games.toSet() else picked + games } }
                }
                items(games, key = { kind.name + it.files.first().path }) { g ->
                    val about = listOfNotNull(g.note.ifEmpty { null }, if (g.count > 1) trPlural(g.count, "{1} file", "{1} files", g.count.said()) else null, date.format(Date(g.modified))).joinToString("  ·  ")
                    SizeRow(g.label, about, g.bytes, 0, g in picked) { picked = if (g in picked) picked - g else picked + g }
                }
            }
            // (With a controller the last row does it too, or X anywhere.)
            if (pad) item(key = "do") { SettingRow(said, tr("X does this from anywhere"), enabled = picked.isNotEmpty() && busy == null) { ask() } }
        }
        Busy(busy)
        if (!pad) Surface(tonalElevation = 3.dp) { Button({ ask() }, Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp), enabled = picked.isNotEmpty() && busy == null) { Text(said) } }
    }
    if (asking) ConfirmDialog(tr("Move to the recycle bin?"),
        picked.take(6).joinToString("\n") { it.label } + (if (picked.size > 6) "\n" + tr("and {1} more", (picked.size - 6).said()) else "") + "\n\n" +
            tr("{1}. You can put it back until you empty the bin.", bytesText(picked.sumOf { it.bytes })), tr("Move"), tr("Cancel"), onYes = {
            asking = false
            val l = picked.toList()
            busy = tr("Moving to the recycle bin…")
            scope.launch {
                val stuck = withContext(Dispatchers.IO) { AppData.recycle(c, l) { i -> busy = tr("Moving to the recycle bin…") + "  " + tr("{1} of {2}", i + 1, l.size) } }
                busy = null; picked = emptySet(); tick++
                toast(c, if (stuck.isEmpty()) tr("Moved to the recycle bin") else trPlural(stuck.size, "{1} file could not be moved", "{1} files could not be moved", stuck.size))
            }
        }, onNo = { asking = false })
}

/** Manage data → Recycle bin: put back what is ticked, or delete it for good. */
@Composable
fun BinScreen(shell: Shell) {
    val c = shell.activity
    val scope: CoroutineScope = rememberCoroutineScope()
    var tick by remember { mutableIntStateOf(0) }
    var list by remember { mutableStateOf<List<RecycleBin.Entry>?>(null) }
    LaunchedEffect(tick) { list = withContext(Dispatchers.IO) { RecycleBin.entries(c) } }
    var picked by remember { mutableStateOf<Set<File>>(emptySet()) }
    var deleting by remember { mutableStateOf(false) }
    var busy by remember { mutableStateOf<String?>(null) }
    val date = remember { DateFormat.getDateTimeInstance(DateFormat.MEDIUM, DateFormat.SHORT) }
    fun run(what: String, then: (List<RecycleBin.Entry>) -> String) {
        val l = list.orEmpty().filter { it.dir in picked }
        busy = what
        scope.launch {
            val said = withContext(Dispatchers.IO) { then(l) }
            busy = null; picked = emptySet(); tick++
            toast(c, said)
        }
    }
    fun restore() = run(tr("Putting back…")) { l ->
        val left = l.count { !RecycleBin.restore(c, it) }
        AppData.forget(); AppData.changed(c, l.map { it.kind })
        if (left == 0) tr("Put back") else trPlural(left, "{1} item stays in the bin: another file has its place now", "{1} items stay in the bin: other files have their places now", left)
    }
    Column(Modifier.fillMaxSize()) {
        TopBar(tr("Recycle bin"), shell::back)
        val l = list
        if (l == null) { Text(tr("Looking…"), Modifier.padding(20.dp)); return@Column }
        if (l.isEmpty()) { Text(tr("The recycle bin is empty."), Modifier.padding(20.dp)); return@Column }
        val pad = LocalPadMode.current
        val can = picked.isNotEmpty() && busy == null
        val bytes = l.filter { it.dir in picked }.sumOf { it.bytes }
        WrapColumn(Modifier.weight(1f), contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp)) {
            item { SizeRow(tr("Select all"), tr("Stays here until you delete it"), l.sumOf { it.bytes }, 0, picked.size == l.size) { picked = if (picked.size == l.size) emptySet() else l.map { it.dir }.toSet() } }
            items(l, key = { it.dir.name }) { e ->
                val about = listOfNotNull(tr(e.kind.title), if (e.system.isEmpty() || e.system == "other") null else consoleName(shell, e.system), date.format(Date(e.time))).joinToString("  ·  ")
                SizeRow(e.label, about, e.bytes, 0, e.dir in picked) { picked = if (e.dir in picked) picked - e.dir else picked + e.dir }
            }
            if (pad) {
                item(key = "back") { SettingRow(tr("Put back"), null, enabled = can) { restore() } }
                item(key = "delete") { SettingRow(tr("Delete for good"), null, enabled = can) { deleting = true } }
            }
        }
        Busy(busy)
        if (!pad) Surface(tonalElevation = 3.dp) {
            Row(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp), horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                Button({ restore() }, Modifier.weight(1f), enabled = can) { Text(tr("Put back"), maxLines = 1) }
                OutlinedButton({ deleting = true }, Modifier.weight(1f), enabled = can) { Text(tr("Delete for good"), maxLines = 1) }
            }
        }
        if (deleting) ConfirmDialog(tr("Delete for good?"), tr("{1} are deleted. This can't be undone.", bytesText(bytes)), tr("Delete"), tr("Cancel"), onYes = {
            deleting = false
            run(tr("Deleting…")) { x -> val stuck = x.count { !RecycleBin.delete(it) }; if (stuck == 0) tr("Deleted") else tr("Some could not be deleted") }
        }, onNo = { deleting = false })
    }
}
