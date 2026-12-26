package app.retrotracks

import android.content.Context
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Checkbox
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusProperties
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.withContext
import java.io.File
import kotlin.concurrent.thread

/**
 * Export: one window for every way songs leave the player. It asks Sound files, MP3, FLAC and Keep in
 * Retro Tracks, any of them at once, for the songs picked or whole soundtracks (a game's, a console's).
 */
object Export {
    /** What the window is open for: songs, or whole soundtracks (their music). */
    class Ask(val songs: List<Song>, val albums: List<Soundtrack>)

    var asked by mutableStateOf<Ask?>(null)
        private set

    fun songs(list: List<Song>) { if (list.isNotEmpty()) asked = Ask(list, emptyList()) }
    fun albums(list: List<Soundtrack>) { if (list.isNotEmpty()) asked = Ask(emptyList(), list) }
    fun close() { asked = null }

    /** The music of whole soundtracks, as their pages show it. (Not for the screen's thread.) */
    fun musicOf(context: Context, albums: List<Soundtrack>): List<Song> =
        Soundtracks.db(context).musicOf(albums.map { it.id }, jingles = true)

    /** Starts it in the background: the files, then the music kept in Retro Tracks. Says so in a short message. */
    fun start(context: Context, ask: Ask, kinds: Set<ExportKind>) {
        val app = context.applicationContext
        SongFiles.setKinds(app, kinds)
        thread(name = "export-start") {
            val db = Soundtracks.db(app)
            val said = ArrayList<String>()
            val songs = ask.songs.ifEmpty { musicOf(app, ask.albums) }
            val files = kinds - ExportKind.KEEP
            if (files.isNotEmpty()) said += when {
                songs.isEmpty() -> tr("There is no music to export")
                SongFiles.save(app, songs, files) -> trPlural(songs.size, "Exporting {1} song", "Exporting {1} songs", songs.size)
                else -> tr("Still exporting other songs: try again when that is done")
            }
            if (ExportKind.KEEP in kinds) {
                val albums = ask.albums.flatMap { db.group(it.id) }.ifEmpty { ask.songs.map { it.album }.distinct().mapNotNull { db.album(it) } }.filter { SoundKeep.can(it) }
                // Whole soundtracks: those not kept in full yet. Songs: those not kept yet, added to what is kept of their games.
                val kept = albums.associate { it.id to SoundKeep.keptSongs(app, it) }
                val chosen = if (ask.albums.isNotEmpty()) null else ask.songs.filter { s -> kept[s.album]?.let { SoundKeep.key(s) !in it } == true }
                val todo = if (chosen == null) albums.filter { !SoundKeep.complete(app, it) } else albums.filter { a -> chosen.any { it.album == a.id } }
                said += when {
                    albums.isEmpty() -> tr("This music can't be kept: it isn't in a game of yours")
                    todo.isEmpty() -> if (chosen != null) tr("Those songs are kept already") else tr("Its music is kept already")
                    SoundKeep.start(app, todo, chosen) -> if (chosen != null) trPlural(chosen.size, "Keeping {1} song", "Keeping {1} songs", chosen.size)
                        else trPlural(todo.size, "Keeping the music of {1} game", "Keeping the music of {1} games", todo.size)
                    else -> tr("Wait until the other music is kept")
                }
            }
            android.os.Handler(android.os.Looper.getMainLooper()).post { toast(app, said.joinToString("  ·  ")) }
        }
    }
}

/** Shown over any page while something asked for Export. */
@Composable
fun ExportHost() {
    val ask = Export.asked ?: return
    ExportDialog(ask, onClose = { Export.close() })
}

@Composable
private fun ExportDialog(ask: Export.Ask, onClose: () -> Unit) {
    val c = LocalContext.current
    val view = LocalView.current
    val keys = LocalPadMode.current || remember { !view.isInTouchMode }
    val first = remember { FocusRequester() }
    if (keys) LaunchedEffect(Unit) { delay(150); runCatching { first.requestFocus() } }
    var picked by remember { mutableStateOf(SongFiles.kinds(c)) }
    // How many songs, and whether any of their games' music can be kept (it is in a game of yours that is still there).
    val facts by produceState<Pair<Int, Boolean>?>(null, ask) {
        value = withContext(Dispatchers.IO) {
            runCatching {
                val db = Soundtracks.db(c)
                val albums = ask.albums.ifEmpty { ask.songs.map { it.album }.distinct().mapNotNull { db.album(it) } }
                (if (ask.songs.isNotEmpty()) ask.songs.size else Export.musicOf(c, ask.albums).size) to albums.any { SoundKeep.can(it) }
            }.getOrDefault(ask.songs.size to false)
        }
    }
    val canKeep = facts?.second == true
    val shown = ExportKind.entries.filter { it != ExportKind.KEEP || canKeep }
    val chosen = picked.filter { it in shown }.toSet()
    val title = when {
        ask.songs.isNotEmpty() -> trPlural(ask.songs.size, "Export {1} song", "Export {1} songs", ask.songs.size)
        ask.albums.size == 1 -> tr("Export {1}", ask.albums.first().title)
        else -> trPlural(ask.albums.size, "Export {1} soundtrack", "Export {1} soundtracks", ask.albums.size)
    }
    // (The phone's storage said plainly: "Download/MP3", not "/storage/emulated/0/Download/MP3".)
    fun where(f: File) = f.path.removePrefix("/storage/emulated/0/").removePrefix("/sdcard/")
    fun detail(k: ExportKind): String = when (k) {
        ExportKind.SOUND -> tr("The games' own music files (VGM, SPC, ADX…), or FLAC where there are none. In {1}", where(SongFiles.soundFolder(c)))
        ExportKind.MP3 -> tr("Plays everywhere, with the box art as the cover. In {1}", where(SongFiles.folderOf(c, ExportKind.MP3)))
        ExportKind.FLAC -> tr("Every detail kept, about four times the room of MP3. In {1}", where(SongFiles.folderOf(c, ExportKind.FLAC)))
        ExportKind.KEEP -> tr("A small copy, so the songs play without the game. About 1 MB for a cartridge, 20 to " +
            "900 MB for a disc.")
    }
    CompositionLocalProvider(LocalPadMode provides keys) {
        AlertDialog(onDismissRequest = onClose, title = { Text(title, maxLines = 2, overflow = TextOverflow.Ellipsis) },
            text = {
                Column(Modifier.verticalScroll(rememberScrollState())) {
                    if (ask.albums.isNotEmpty()) facts?.let { (n, _) ->
                        Text(trPlural(n, "{1} song", "{1} songs", n), Modifier.padding(start = 12.dp, bottom = 6.dp),
                            style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                    shown.forEachIndexed { i, k ->
                        val shape = RoundedCornerShape(8.dp)
                        val on = k in chosen
                        Row(Modifier.fillMaxWidth().then(if (i == 0) Modifier.focusRequester(first) else Modifier).focusRing(shape, zoom = false)
                            .clip(shape).toggleable(on, role = Role.Checkbox) { picked = if (on) picked - k else picked + k }.padding(horizontal = 4.dp, vertical = 6.dp),
                            verticalAlignment = Alignment.CenterVertically) {
                            Checkbox(on, null, Modifier.padding(end = 4.dp).focusProperties { canFocus = false })
                            Column(Modifier.weight(1f)) {
                                Text(tr(k.label), style = MaterialTheme.typography.bodyLarge, fontWeight = FontWeight.SemiBold)
                                Text(detail(k), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                            }
                        }
                    }
                }
            },
            confirmButton = {
                TextButton({ onClose(); Export.start(c, ask, chosen) }, Modifier.focusRing(RoundedCornerShape(20.dp), zoom = false), enabled = chosen.isNotEmpty()) { Text(tr("Export")) }
            },
            dismissButton = { TextButton(onClose, Modifier.focusRing(RoundedCornerShape(20.dp), zoom = false)) { Text(tr("Cancel")) } })
    }
}
