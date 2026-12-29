package app.retrotracks

import android.content.Context
import android.database.sqlite.SQLiteDatabase
import android.os.Environment
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File

/**
 * The folder "Retro Tracks", in the phone's storage or on a memory card: what should outlive the app. In it are the tracker's
 * copy (scans, song names, favourites, playlists), the settings, box art and videos, the user's own key files ([HomeFiles]),
 * soundtracks the user put there, and kept music. Android leaves it alone when
 * the app is deleted, so a new install, or a new phone with the same card, finds it again.
 *
 * Where it is is asked at the first start; the settings can move it ([DataMove]).
 */
object DataFolder {
    /** (A test build is installed beside the real app and must leave its folder alone.) */
    val NAME = if (BuildConfig.APPLICATION_ID.endsWith(".test")) "Retro Tracks Test" else "Retro Tracks"
    private const val PLACE = "data_folder"
    private fun phone(): File = Environment.getExternalStorageDirectory()

    fun get(c: Context): File = Soundtracks.prefs(c).getString(PLACE, null)?.let(::File) ?: File(phone(), NAME)
    fun set(c: Context, dir: File) {
        Soundtracks.prefs(c).edit().apply { if (dir.path == File(phone(), NAME).path) remove(PLACE) else putString(PLACE, dir.path) }.commit()
    }

    private fun isOne(dir: File) = File(dir, SoundTracker.FILE).isFile || File(dir, Soundtracks.LISTS).isFile || File(dir, SettingsFile.FILE).isFile
    /** The app's folder in the one that was picked: that itself, when it is one. */
    fun within(picked: File): File = if (picked.name.equals(NAME, true) || isOne(picked)) picked else File(picked, NAME)

    /** The phone's storage, then the memory cards and USB drives (/storage/1234-5678). */
    fun storages(c: Context): List<File> = (listOf(phone()) + c.getExternalFilesDirs(null).filterNotNull()
        .mapNotNull { f -> f.path.substringBefore("/Android/").takeIf { it != f.path }?.let(::File) }).distinctBy { it.path }

    /** A folder from before, and what its tracker says. */
    class Found(val dir: File, val games: Int, val lists: Int, val favourites: Int, val settings: Boolean)

    /** The app's folders there are: at the top of each storage, or one folder down. Not for the screen's thread. */
    fun look(c: Context): List<Found> = storages(c).flatMap { top -> listOf(top) + top.listFiles { f -> f.isDirectory && !f.name.startsWith(".") && f.name != "Android" }.orEmpty() }
        .mapNotNull { about(c, File(it, NAME)) }.distinctBy { it.dir.path }

    fun about(c: Context, dir: File): Found? {
        if (!isOne(dir)) return null
        val tracker = File(dir, SoundTracker.FILE); val settings = File(dir, SettingsFile.FILE).isFile
        if (!tracker.isFile) return Found(dir, 0, 0, 0, settings)
        // (A copy is looked into: opening a database can write to it.)
        val tmp = File(c.cacheDir, "tracker-look.db")
        return try {
            tracker.copyTo(tmp, true)
            SQLiteDatabase.openDatabase(tmp.path, null, SQLiteDatabase.OPEN_READWRITE) { }.use { db ->
                fun n(sql: String) = db.rawQuery(sql, null).use { it.moveToFirst(); it.getInt(0) }
                Found(dir, n("SELECT COUNT(*) FROM games WHERE print NOT LIKE 'x%'"), n("SELECT COUNT(*) FROM lists"), n("SELECT COUNT(*) FROM marks WHERE fav > 0"), settings)
            }
        } catch (e: Exception) {
            android.util.Log.w("DataFolder", "$tracker: $e"); Found(dir, 0, 0, 0, settings)
        } finally { SQLiteDatabase.deleteDatabase(tmp) }
    }

    /** Files can be written there. (Nothing is left behind by asking.) */
    fun writable(dir: File): Boolean {
        val there = dir.isDirectory
        val ok = runCatching { (there || dir.mkdirs()) && File(dir, ".try").let { it.writeText("1"); it.delete() } }.getOrDefault(false)
        if (!there) dir.delete()
        return ok
    }

    /** The tracker's copy and the settings: a move writes them anew, it doesn't copy them. */
    val WRITTEN = listOf(SoundTracker.FILE, SoundTracker.FILE + ".new", SettingsFile.FILE)
    /** What would be copied to another place. */
    fun files(dir: File): List<File> = dir.walkTopDown().onFail { _, _ -> }.filter { it.isFile && !(it.name in WRITTEN && it.parentFile == dir) && !it.name.endsWith(".part") && !it.name.endsWith(".rstmp") }.toList()

    /** Something writes there now. */
    fun busy() = Soundtracks.running || SoundKeep.running || SongFiles.progress.value?.ended == false || Splits.progress.value?.ended == false || Scraper.running || HomeFiles.bringing || DataMove.running
}

/** A place in words: "Phone  ·  Retro Tracks", "Memory card  ·  Music/Retro Tracks". */
internal fun placeName(dir: File): String {
    val phone = Environment.getExternalStorageDirectory().path
    return if (dir.path.startsWith("$phone/")) tr("Phone") + "  ·  " + dir.path.removePrefix("$phone/")
    else if (dir.path.startsWith("/storage/")) tr("Memory card") + "  ·  " + dir.path.removePrefix("/storage/").substringAfter('/', "")
    else dir.path
}

/** "1,234 games scanned  ·  5 playlists  ·  80 favorites" */
internal fun DataFolder.Found.words(all: Boolean = true): String = listOfNotNull(trPlural(games, "{1} game scanned", "{1} games scanned", games),
    trPlural(lists, "{1} playlist", "{1} playlists", lists).takeIf { lists > 0 }, trPlural(favourites, "{1} favourite", "{1} favourites", favourites).takeIf { favourites > 0 }, tr("settings").takeIf { settings && all }).joinToString("  ·  ")

/** The settings' row: where the folder is, and another place for it. */
@Composable
fun DataFolderRow(shell: Shell) {
    val c = shell.activity
    val scope = rememberCoroutineScope()
    val changes by DataMove.changes.collectAsState()
    val dir = remember(changes, shell.resumeTick) { DataFolder.get(c) }
    val pick = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        if (uri != null) Prefs.treeUriToPath(uri).let { if (it == null) toast(c, tr("That folder can't be used. Pick one in the phone's storage or on a memory card.")) else DataMove.look(c, DataFolder.within(File(it))) }
    }
    // (Android's picker doesn't let anyone choose a storage itself, only a folder in it: those are one tap here.)
    var places by remember { mutableStateOf<List<File>?>(null) }
    places?.let { l ->
        ChoiceDialog(tr("Move the folder to"), l.map { p -> placeName(p) to { DataMove.look(c, p) } } + (tr("Another place…") to { pick.launch(null) })) { places = null }
    }
    SettingRow(tr("Retro Tracks folder"), placeName(dir) + (if (dir.parentFile?.isDirectory == false) "  ·  " + tr("not there now") else ""), value = tr("Move")) {
        if (DataFolder.busy()) toast(c, tr("Wait until the other work is done."))
        else scope.launch { places = withContext(Dispatchers.IO) { (DataFolder.look(c).map { it.dir } + DataFolder.storages(c).map { File(it, DataFolder.NAME) }).distinctBy { it.path }.filter { it.path != dir.path } } }
    }
}
