package app.retrotracks

import android.content.Context
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import android.widget.Toast
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.focusGroup
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.foundation.lazy.grid.GridItemSpan
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.LazyGridState
import androidx.compose.foundation.lazy.grid.items
import androidx.compose.foundation.lazy.grid.itemsIndexed
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.pager.HorizontalPager
import androidx.compose.foundation.pager.rememberPagerState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material.icons.filled.Favorite
import androidx.compose.material.icons.filled.FavoriteBorder
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.outlined.Search
import androidx.compose.material.icons.outlined.Settings
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.FilterChip
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.runtime.snapshotFlow
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusDirection
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusProperties
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.graphics.vector.addPathNodes
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.onKeyEvent
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.layout.layout
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.lifecycle.repeatOnLifecycle
import coil.compose.AsyncImage
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.drop
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File
import android.view.KeyEvent as AKey
import androidx.compose.foundation.layout.widthIn
import androidx.compose.ui.semantics.Role
import androidx.compose.runtime.compositionLocalOf
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.border

// ---- shared pieces --------------------------------------------------------------------------------------------------

/** What the button hints say on the soundtrack pages. */
object SoundtrackPages {
    /** The Soundtracks page's tab (0 consoles, 1 games, 2 tracks, 3 playlists), kept while the app runs. */
    var tab by mutableIntStateOf(0)
    /** Songs are being ticked in the list on the screen: the buttons do other things then. */
    var selecting by mutableStateOf(false)
    /** Hidden tracks are shown (greyed), so they can be brought back. */
    var showHidden by mutableStateOf(false)
    /** The favourites, as the first of the playlists. */
    const val FAVOURITES = -1L

}

object SongIcons {
    private fun icon(name: String, vararg paths: String): ImageVector =
        ImageVector.Builder(name, 24.dp, 24.dp, 24f, 24f).apply { for (d in paths) addPath(addPathNodes(d), fill = SolidColor(Color.Black)) }.build()
    val Note by lazy { icon("Note", "M12 3v10.55c-.59-.34-1.27-.55-2-.55-2.21 0-4 1.79-4 4s1.79 4 4 4 4-1.79 4-4V7h4V3h-6z") }
    val Next by lazy { icon("Next", "M6 18l8.5-6L6 6v12zM16 6v12h2V6h-2z") }
    val Previous by lazy { icon("Previous", "M6 6h2v12H6zm3.5 6l8.5 6V6z") }
    val Export by lazy { icon("Export", "M16 5l-1.42 1.42-1.59-1.59V16h-1.98V4.83L9.42 6.42 8 5l4-4 4 4z", "M20 10v11c0 1.1-.9 2-2 2H6c-1.11 0-2-.9-2-2V10c0-1.11.89-2 2-2h3v2H6v11h12V10h-3V8h3c1.1 0 2 .89 2 2z") }
    val Shuffle by lazy { icon("Shuffle", "M10.59 9.17L5.41 4 4 5.41l5.17 5.17 1.42-1.41zM14.5 4l2.04 2.04L4 18.59 5.41 20 17.96 7.46 20 9.5V4h-5.5zm.33 9.41l-1.41 1.41 3.13 3.13L14.5 20H20v-5.5l-2.04 2.04-3.13-3.13z") }
    val Repeat by lazy { icon("Repeat", "M7 7h10v3l4-4-4-4v3H5v6h2V7zm10 10H7v-3l-4 4 4 4v-3h12v-6h-2v4z") }
    val RepeatOne by lazy { icon("RepeatOne", "M7 7h10v3l4-4-4-4v3H5v6h2V7zm10 10H7v-3l-4 4 4 4v-3h12v-6h-2v4z", "M13 15V9h-1l-2 1v1h1.5v4H13z") }
}

internal fun toast(c: Context, text: String) = Toast.makeText(c, text, Toast.LENGTH_SHORT).show()

/** "1 h 12 min", "42 min". */
fun lengthText(seconds: Double): String {
    val m = (seconds / 60).toInt()
    return if (m >= 60) tr("{1} h {2} min", m / 60, m % 60) else tr("{1} min", m.coerceAtLeast(1))
}

fun songsText(n: Int) = trPlural(n, "{1} song", "{1} songs", n)

/** A name for a new playlist, so a controller can press OK straight away: "Playlist 3". */
@Composable
fun newListName(): String {
    val c = LocalContext.current
    return remember { tr("Playlist {1}", (runCatching { Soundtracks.db(c).lists().size }.getOrDefault(0) + 1).toString()) }
}

/** X is a song's favourite button: anywhere else on the page it does nothing (left alone, Android turns it into a press). */
fun Modifier.swallowX(): Modifier = onKeyEvent { it.nativeKeyEvent.keyCode == AKey.KEYCODE_BUTTON_X }

/** With a controller, the highlight starts here. */
@Composable
fun Modifier.startHere(on: Boolean): Modifier {
    // The same modifiers whether it starts here or not (a chain that changes shape as the highlight moves loses it), and
    // asked for once only: when it comes on the screen, or when a controller is picked up.
    val req = remember { FocusRequester() }
    val pad = LocalPadMode.current
    val wanted by rememberUpdatedState(on)
    LaunchedEffect(pad) {
        if (!pad || !wanted) return@LaunchedEffect
        delay(60); runCatching { req.requestFocus() }
        delay(160); if (wanted) runCatching { req.requestFocus() }
    }
    return focusRequester(req)
}

/** How far into the song the player is, read a few times a second while it plays. */
@Composable
fun rememberSongPosition(): Double {
    var pos by remember { mutableStateOf(SoundtrackPlayer.position) }
    val playing = SoundtrackPlayer.playing
    val song = SoundtrackPlayer.now?.song?.id
    val owner = LocalLifecycleOwner.current
    LaunchedEffect(playing, song, owner) {
        pos = SoundtrackPlayer.position
        // (Only while the page is seen: with the screen off this woke the phone four times a second.)
        if (playing) owner.repeatOnLifecycle(Lifecycle.State.STARTED) { while (isActive) { pos = SoundtrackPlayer.position; delay(250) } }
    }
    return pos
}

/** A soundtrack's picture: the game's box art, whole. Without [frame] nothing is drawn around it. */
@Composable
fun SoundtrackCover(a: Soundtrack, modifier: Modifier = Modifier, shape: Shape = lookShape(8.dp), frame: Boolean = true) {
    val c = LocalContext.current
    var looked by remember { mutableStateOf(false) }
    val pictures by BoxArt.version.collectAsState()
    val file by produceState<File?>(null, a.id, pictures) { value = withContext(Dispatchers.IO) { runCatching { SoundtrackArt.file(c, a) }.getOrNull() }; looked = true }
    // (A game without a picture keeps the frame for its note; until that is known there is neither.)
    val bare = !frame && (file != null || !looked)
    Box(modifier.clip(shape).then(if (bare) Modifier else Modifier.background(MaterialTheme.colorScheme.surfaceVariant)), contentAlignment = Alignment.Center) {
        if (file != null) AsyncImage(file, a.title, Modifier.fillMaxSize(), contentScale = ContentScale.Fit)
        else if (!bare) Icon(SongIcons.Note, null, Modifier.fillMaxSize(0.5f), tint = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}

/** A list of things to do, in a window: the first has the highlight with a controller. */
@Composable
fun ChoiceDialog(title: String, options: List<Pair<String, () -> Unit>>, onClose: () -> Unit) {
    val view = LocalView.current
    val keys = LocalPadMode.current || remember { !view.isInTouchMode }
    val first = remember { FocusRequester() }
    if (keys) LaunchedEffect(Unit) { delay(150); runCatching { first.requestFocus() } }
    CompositionLocalProvider(LocalPadMode provides keys) {
        AlertDialog(onDismissRequest = onClose, title = { Text(title, maxLines = 2, overflow = TextOverflow.Ellipsis) },
            text = {
                Column(Modifier.verticalScroll(rememberScrollState())) {
                    options.forEachIndexed { i, (label, run) ->
                        val shape = RoundedCornerShape(8.dp)
                        Text(label, Modifier.fillMaxWidth().then(if (i == 0) Modifier.focusRequester(first) else Modifier).focusRing(shape, zoom = false)
                            .clip(shape).clickable { onClose(); run() }.padding(horizontal = 12.dp, vertical = 11.dp), style = MaterialTheme.typography.bodyLarge)
                    }
                }
            },
            confirmButton = { TextButton(onClose, Modifier.focusRing(RoundedCornerShape(20.dp), zoom = false)) { Text(tr("Close")) } })
    }
}

@Composable
private fun TabChip(text: String, on: Boolean, onClick: () -> Unit) {
    // With a controller LB / RB change the tab, so the highlight never needs to go up to the chips.
    val pad = LocalPadMode.current
    val shape = lookShape(8.dp)
    FilterChip(selected = on, onClick = onClick, label = { Text(cased(text)) }, shape = shape,
        modifier = Modifier.focusProperties { canFocus = !pad }.focusRing(shape, zoom = false))
}

/**
 * The tabs side by side, all of them always in view: each its name, and under it how much it holds. The names share one size
 * of letters, as large as the longest of them allows.
 */
@Composable
private fun TabStrip(tabs: List<Pair<String, String>>, on: Int, onPick: (Int) -> Unit) {
    val pad = LocalPadMode.current
    val shape = lookShape(8.dp)
    val scheme = MaterialTheme.colorScheme
    val names = tabs.map { cased(it.first) }
    val style = withinHeight(MaterialTheme.typography.labelLarge, 22.dp)
    val small = withinHeight(MaterialTheme.typography.labelSmall, 16.dp)
    val ruler = rememberTextMeasurer()
    BoxWithConstraints(Modifier.fillMaxWidth().padding(horizontal = 12.dp, vertical = 4.dp)) {
        val room = with(LocalDensity.current) { ((maxWidth - 6.dp * (tabs.size - 1)) / tabs.size - 8.dp).toPx() }
        val widest = remember(names, style) { names.maxOf { ruler.measure(it, style, softWrap = false, maxLines = 1).size.width }.coerceAtLeast(1) }
        val fit = style.copy(fontSize = style.fontSize * (room / widest * 0.98f).coerceIn(0.4f, 1f))
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            tabs.forEachIndexed { i, (_, much) ->
                val mine = i == on
                Column(Modifier.weight(1f).height(44.dp).focusProperties { canFocus = !pad }.focusRing(shape, zoom = false).clip(shape)
                    .then(if (mine) Modifier.background(scheme.secondaryContainer) else Modifier.border(1.dp, scheme.outlineVariant, shape))
                    .selectable(mine, role = Role.Tab) { onPick(i) },
                    horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.Center) {
                    Text(names[i], style = fit, color = if (mine) scheme.onSecondaryContainer else scheme.onSurface, maxLines = 1, softWrap = false)
                    if (much.isNotEmpty()) Text(much, style = small, color = if (mine) scheme.onSecondaryContainer else scheme.onSurfaceVariant, maxLines = 1, softWrap = false)
                }
            }
        }
    }
}

/** Asks how to export [songs] (sound files, MP3, FLAC, kept in Retro Tracks): the Export window. */
fun saveSongs(@Suppress("UNUSED_PARAMETER") c: Context, songs: List<Song>) = Export.songs(songs)

/** The player's bar along the bottom of the soundtrack pages: tap for Now playing (Y with a controller). */
@Composable
fun MiniPlayer(shell: Shell) {
    val c = shell.activity
    // After a restart the last song waits here, paused where it was.
    LaunchedEffect(Unit) { SoundtrackPlayer.restore(c) }
    val now = SoundtrackPlayer.now ?: return
    val pos = rememberSongPosition()
    Column(Modifier.fillMaxWidth().background(MaterialTheme.colorScheme.surfaceContainerHigh).focusProperties { canFocus = false }
        .clickable { shell.open(Screen.NowPlaying) }) {
        LinearProgressIndicator({ (pos / now.song.seconds.coerceAtLeast(1.0)).toFloat().coerceIn(0f, 1f) }, Modifier.fillMaxWidth().height(2.dp))
        Row(Modifier.padding(horizontal = 12.dp, vertical = 5.dp), verticalAlignment = Alignment.CenterVertically) {
            SoundtrackCover(now.album, Modifier.size(40.dp), lookShape(5.dp))
            Column(Modifier.weight(1f).padding(horizontal = 10.dp)) {
                Text(cased(now.song.title), style = MaterialTheme.typography.bodyMedium, fontWeight = FontWeight.SemiBold, maxLines = 1, overflow = TextOverflow.Ellipsis)
                Text(cased(now.album.title), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1,
                    overflow = TextOverflow.Ellipsis)
            }
            @Composable fun button(icon: ImageVector, label: String, run: () -> Unit) = Icon(icon, label,
                Modifier.padding(horizontal = 4.dp).size(38.dp).clip(CircleShape).focusProperties { canFocus = false }.clickable(onClick = run).padding(6.dp))
            button(SongIcons.Previous, tr("Previous")) { SoundtrackPlayer.previous() }
            // (A game that takes its time to open: a ring around it, as on Now playing.)
            Box(contentAlignment = Alignment.Center) {
                button(if (SoundtrackPlayer.playing) AppIcons.Pause else Icons.Filled.PlayArrow, if (SoundtrackPlayer.playing) tr("Pause") else tr("Play")) { SoundtrackPlayer.toggle(c) }
                if (SoundtrackPlayer.waiting) CircularProgressIndicator(Modifier.size(38.dp), strokeWidth = 2.dp)
            }
            button(SongIcons.Next, tr("Next")) { SoundtrackPlayer.next() }
        }
    }
}

/** Rows for a page's Start menu that end the jobs going on: a controller doesn't reach the Stop beside their bars. */
fun stopRows(scan: Boolean): List<NavItem> = listOfNotNull(
    NavItem("Stop scanning", action = { Soundtracks.stop() }).takeIf { scan && Soundtracks.running },
    NavItem("Stop exporting", action = { SongFiles.stop() }).takeIf { SongFiles.progress.value?.ended == false },
    NavItem("Stop cutting tracks", action = { Splits.stop() }).takeIf { Splits.running },
    NavItem("Stop keeping music", action = { SoundKeep.stop() }).takeIf { SoundKeep.running })

/** How long a game has been read, once that is long enough to wonder whether anything happens ("  ·  1:20"). */
@Composable
private fun lasting(since: Long): String {
    var seconds by remember(since) { mutableIntStateOf(0) }
    LaunchedEffect(since) { while (since > 0L) { seconds = ((Soundtracks.ms() - since) / 1000).toInt(); delay(1000) } }
    return if (seconds < 15) "" else "  ·  " + songTime(seconds.toDouble())
}

/** Long jobs (looking through games, saving songs), with Stop. */
@Composable
fun SoundtrackJobs() {
    val look by Soundtracks.progress.collectAsState()
    val scrape by Scraper.progress.collectAsState()
    val save by SongFiles.progress.collectAsState()
    val rest by Cool.note.collectAsState()
    val split by Splits.progress.collectAsState()
    val keep by SoundKeep.progress.collectAsState()
    @Composable fun bar(title: String, text: String, part: Float, stop: () -> Unit) {
        Row(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 4.dp), verticalAlignment = Alignment.CenterVertically) {
            Column(Modifier.weight(1f)) {
                Text(title + (if (text.isNotEmpty()) "  ·  $text" else ""), style = MaterialTheme.typography.bodySmall, maxLines = 1, overflow = TextOverflow.Ellipsis)
                if (part >= 0f) LinearProgressIndicator({ part.coerceIn(0f, 1f) }, Modifier.fillMaxWidth().padding(top = 3.dp))
                else LinearProgressIndicator(Modifier.fillMaxWidth().padding(top = 3.dp))
            }
            Text(tr("Stop"), Modifier.padding(start = 10.dp).clip(RoundedCornerShape(16.dp)).focusProperties { canFocus = false }.clickable(onClick = stop)
                .padding(horizontal = 10.dp, vertical = 6.dp), color = MaterialTheme.colorScheme.primary, style = MaterialTheme.typography.labelLarge)
        }
    }
    look?.takeIf { !it.ended }?.let { bar(it.title, rest ?: (tr("{1} of {2}", minOf(it.done + 1, it.total), it.total) + lasting(it.since) + "  ·  " + it.now), (it.done + it.part) / it.total) { Soundtracks.stop() } }
    scrape?.takeIf { !it.ended }?.let { bar(tr("Scraping"), tr("{1} of {2}", (it.done + 1).coerceAtMost(it.total), it.total) + "  ·  " + it.now, it.done / it.total.toFloat()) { Scraper.stop() } }
    split?.takeIf { !it.ended }?.let { bar(it.title, rest ?: (tr("{1} of {2}", minOf(it.done + 1, it.total), it.total) + "  ·  " + it.now), if (it.total > 0) (it.done + it.part) / it.total else -1f) { Splits.stop() } }
    keep?.let { s ->
        if (!s.ended) bar(tr("Keeping music"), rest ?: ((if (s.total > 1) tr("{1} of {2}", s.done + 1, s.total) + "  ·  " else "") + s.now), (s.done + s.part) / s.total) { SoundKeep.stop() }
        else if (s.failed > 0) Text((if (s.done > 0) trPlural(s.done, "The music of {1} game is kept ({2}): it plays without the game", "The music of {1} games is kept ({2}): it plays without the games", s.done, bytesText(s.bytes)) else tr("No music was kept")) +
            (if (s.failed > 0) "  ·  " + trPlural(s.failed, "{1} game could not be kept", "{1} games could not be kept", s.failed) + (if (s.why.isNotEmpty()) " (${s.why})" else "") else ""),
            Modifier.padding(horizontal = 16.dp, vertical = 4.dp), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.primary)
    }
    save?.takeIf { !it.ended }?.let { s -> bar(tr("Exporting songs"), tr("{1} of {2}", s.done + 1, s.total) + "  ·  " + s.now, (s.done + s.part) / s.total) { SongFiles.stop() } }
}

// ---- a list of songs ------------------------------------------------------------------------------------------------

/** What is ticked on a page that shows more than songs (Search): the page has the bar above its list then, and knows what is done with it all. */
class Ticks {
    /** The songs; null: nothing is being ticked. */
    val songs = mutableStateOf<Set<Long>?>(null)
    /** The games, by their soundtrack. */
    var games by mutableStateOf<Set<Long>>(emptySet())
    val on get() = songs.value != null
    val count get() = games.size + songs.value.orEmpty().size
    fun game(id: Long) { games = if (id in games) games - id else games + id; if (!on) songs.value = emptySet() }
    fun end() { songs.value = null; games = emptySet() }
    /** Select, before the list of songs does something with it: true when that was all. */
    var onSelect: () -> Boolean = { false }
}

/**
 * Songs in a list: A (a tap) plays from that song on ([name] is where they are from) or tries a sound, X is a favourite,
 * Select (⋮ by touch) has the rest; a long press ticks songs, to save several at once. [playlist]: its songs can be moved and taken out. [header] is the list's first row.
 * [sectionOf]: which disc or copy of the game a song is from; a small heading stands before each when there are several.
 * [before], [after]: other rows of the page's own; [begin]: the highlight may start on a song; [onPlay]: what a tap on a song does.
 * [ticks]: the page's own, which then has the bar with what to do.
 */
@OptIn(ExperimentalFoundationApi::class)
@Composable
fun SongListBody(shell: Shell, songs: List<Song>, name: String, modifier: Modifier = Modifier, showGame: Boolean = false, playlist: Long? = null,
                 /** How often each was played stands in its line. */ showPlays: Boolean = false, empty: String? = null, sectionOf: ((Song) -> String)? = null,
                 before: (LazyListScope.() -> Unit)? = null, after: (LazyListScope.() -> Unit)? = null, begin: Boolean = true, onFocused: (Long) -> Unit = {}, onPlay: ((Song) -> Unit)? = null,
                 ticks: Ticks? = null, header: (@Composable () -> Unit)? = null) {
    val c = shell.activity
    val db = remember { Soundtracks.db(c) }
    val scope = rememberCoroutineScope()
    var menuFor by remember { mutableStateOf<Song?>(null) }
    var listFor by remember { mutableStateOf<List<Long>?>(null) }
    var renaming by remember { mutableStateOf<Song?>(null) }
    var naming by remember { mutableStateOf<List<Long>?>(null) }
    var focused by rememberSaveable { mutableStateOf<Long?>(null) }
    val games by produceState(emptyMap<Long, String>(), songs, showGame) {
        if (showGame) value = withContext(Dispatchers.IO) { songs.map { it.album }.distinct().mapNotNull { id -> db.album(id)?.let { id to it.title } }.toMap() }
    }
    // Hidden tracks are left out, unless Start → Show hidden tracks is on (they are greyed then, and never played along).
    val showHidden = SoundtrackPages.showHidden
    @Suppress("NAME_SHADOWING") val songs = remember(songs, showHidden) { if (showHidden) songs else songs.filter { !it.hidden } }
    val music = remember(songs) { songs.filter { it.music && !it.hidden } }
    fun act(block: () -> Unit) { scope.launch {
        // (A full phone can't write anything down: said, rather than the app closing.)
        withContext(Dispatchers.IO) { runCatching(block) }.onFailure { android.util.Log.w("Soundtracks", "not written: $it"); toast(c, tr("That could not be saved. Is the storage full?")) }
        Soundtracks.changed(); SoundtrackPlayer.reread()
    } }
    fun favourite(s: Song) = act { db.setFavorite(s.id, !s.favorite) }
    fun play(s: Song) {
        if (!s.music) SoundtrackPlayer.sound(c, s)
        else if (s.hidden) SoundtrackPlayer.play(c, listOf(s), 0, name)
        else if (onPlay != null) onPlay(s)
        else SoundtrackPlayer.play(c, music, music.indexOfFirst { it.id == s.id }, name)
    }
    // Ticking: a long press ticks a song (with a controller: Select → Select). From then on a tap or A ticks and
    // unticks, and the ticked songs are saved together (X, or the bar above the list). B, or the bar's ✕, ends it.
    val ownTicks = remember { mutableStateOf<Set<Long>?>(null) }
    var ticked by ticks?.songs ?: ownTicks
    var tickMenu by remember { mutableStateOf(false) }
    if (ticks == null) DisposableEffect(ticked != null) { SoundtrackPages.selecting = ticked != null; onDispose { SoundtrackPages.selecting = false } }
    BackHandler(enabled = ticks == null && ticked != null) { ticked = null }
    fun tick(s: Song) { ticked = (ticked ?: emptySet()).let { if (s.id in it) it - s.id else it + s.id } }
    fun withTicked(then: (List<Song>) -> Unit) {
        val chosen = songs.filter { it.id in (ticked ?: emptySet()) }
        if (chosen.isEmpty()) toast(c, tr("Select some songs first")) else { then(chosen); ticked = null }
    }
    fun saveTicked() = withTicked { saveSongs(c, it) }
    // To another tab: Music, Jingles or Sounds.
    var moving by remember { mutableStateOf<List<Song>?>(null) }
    fun moveTicked() = withTicked { moving = it }
    fun hideTicked() = withTicked { l ->
        val hide = l.any { !it.hidden }
        act { db.setHidden(l, hide) }
        toast(c, if (hide) tr("Hidden. Start → Show hidden tracks brings them back.") else tr("Shown again"))
    }
    val tickedSongs = ticked?.let { t -> songs.filter { it.id in t } }.orEmpty()
    val moveLabel = tr("Move to…")
    val hideLabel = if (tickedSongs.isNotEmpty() && tickedSongs.all { it.hidden }) tr("Show again") else tr("Hide")
    // Select: the highlighted song's menu (while ticking: what to do with the ticked ones).
    val onSelect by rememberUpdatedState { if (ticks?.onSelect?.invoke() == true) Unit else if (ticked != null) tickMenu = true else songs.firstOrNull { it.id == focused }?.let { menuFor = it }; Unit }
    DisposableEffect(Unit) {
        val h: () -> Unit = { onSelect() }
        PadSelect.handler = h
        onDispose { if (PadSelect.handler === h) PadSelect.handler = null }
    }
    val now = SoundtrackPlayer.now?.song?.id
    val sounding = SoundtrackPlayer.sounding
    // A long list (Smash Bros. Ultimate's 1,130 songs) gets a bar on the right to grab and drag through it, the song's
    // number and name shown beside it; the rows keep clear of the bar.
    val listState = rememberListPlace()
    val lead = (if (header != null) 1 else 0) + (if (songs.isEmpty() && empty != null) 1 else 0)
    // The rows: a song's place in [songs], or the heading of the disc or copy that begins there.
    val rows = remember(songs, sectionOf != null) {
        val names = sectionOf?.let { f -> songs.map(f) }
        if (names == null || names.distinct().size < 2) songs.indices.map { it to null }
        else buildList<Pair<Int, String?>> { songs.indices.forEach { i -> if (i == 0 || names[i] != names[i - 1]) add(i to names[i]); add(i to null) } }
    }
    val long = songs.size >= 40
    // (Each made when it is shown: the Tracks tab may have a hundred thousand.)
    val labels = remember(rows, lead) {
        object : AbstractList<String>() {
            override val size = lead + rows.size
            override fun get(index: Int): String = if (index < lead) "" else rows[index - lead].let { (i, name) -> name ?: "${i + 1}  ${songs[i].title}" }
        }
    }
    Column(modifier) {
    if (ticks == null) ticked?.let { t -> TickBar(t.size, (if (t.size >= songs.size) tr("Unselect all") else tr("Select all")) to { ticked = if (t.size >= songs.size) emptySet() else songs.map { it.id }.toSet() },
        listOf(tr("Export") to { saveTicked() }, moveLabel to { moveTicked() }, hideLabel to { hideTicked() },
        tr("Playlist") to { if (t.isNotEmpty()) listFor = songs.filter { it.id in t }.map { it.id } }), onDone = { ticked = null }) }
    Box(Modifier.weight(1f).fillMaxWidth()) {
    WrapColumn(Modifier.fillMaxSize(), state = listState, bar = !long, contentPadding = PaddingValues(start = 12.dp, end = if (long) 44.dp else 12.dp, bottom = 16.dp)) {
        before?.invoke(this)
        if (header != null) item(key = "header") { CompositionLocalProvider(LocalBarSide provides (if (long) 32.dp else 0.dp), content = header) }
        if (songs.isEmpty() && empty != null) item(key = "empty") {
            Text(empty, Modifier.padding(16.dp), color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
        itemsIndexed(rows, key = { _, (i, name) -> if (name != null) "section $i" else songs[i].id }, contentType = { _, r -> r.second != null }) { _, (i, name) ->
            val s = songs[i]
            if (name != null) Text(name, Modifier.fillMaxWidth().padding(start = 10.dp, end = 10.dp, top = if (i == 0) 6.dp else 18.dp, bottom = 4.dp),
                style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.SemiBold, color = MaterialTheme.colorScheme.primary, maxLines = 2, overflow = TextOverflow.Ellipsis)
            else SongRow(s, i + 1, listOfNotNull(tr("Hidden").takeIf { s.hidden }, if (showPlays && s.plays > 0) trPlural(s.plays, "Played once", "Played {1} times", s.plays) else null,
                if (showGame) listOfNotNull(games[s.album], s.sect.ifEmpty { null }).joinToString("  ·  ") else s.artist.ifEmpty { null }).joinToString("  ·  "),
                s.id == now || s.id == sounding,
                start = begin && (if (focused != null) focused == s.id else header == null && i == 0),
                onFocus = { focused = s.id; onFocused(s.id) }, onPlay = { if (ticked != null) tick(s) else play(s) }, onMenu = { focused = s.id; menuFor = s },
                onFavourite = { favourite(s) }, ticked = ticked?.contains(s.id), onLong = { focused = s.id; tick(s) },
                onX = { if (ticked != null) saveTicked() else favourite(s) })
        }
        after?.invoke(this)
    }
    if (long) FastScroller(lead + rows.size, first = { listState.firstVisibleItemIndex },
        visible = { listState.layoutInfo.visibleItemsInfo.size }, scrollTo = { listState.scrollToItem(it) }, labels = labels, bubbleWidth = 330.dp)
    }
    }
    if (tickMenu) ticked?.let { t ->
        ChoiceDialog(trPlural(t.size, "{1} song selected", "{1} songs selected", t.size), listOf(
            tr("Export") to { saveTicked() },
            moveLabel to { moveTicked() },
            hideLabel to { hideTicked() },
            tr("Select all") to { ticked = songs.map { it.id }.toSet() },
            tr("Unselect all") to { ticked = emptySet() },
            tr("Add to a playlist") to { if (t.isNotEmpty()) listFor = songs.filter { it.id in t }.map { it.id } },
            tr("Done") to { ticked = null },
        )) { tickMenu = false }
    }
    menuFor?.let { s ->
        ChoiceDialog(s.title, buildList {
            if (s.music) {
                add(tr("Play next") to { SoundtrackPlayer.playNext(c, s, name) })
                add(tr("Add to the queue") to { SoundtrackPlayer.addToQueue(c, listOf(s), name) })
            }
            add(tr("Add to a playlist") to { listFor = listOf(s.id) })
            if (playlist != null) add(tr("Take out of this playlist") to { act { db.removeFromList(playlist, s.id) } })
            add((if (s.hidden) tr("Show this track again") else tr("Hide this track")) to {
                act { db.setHidden(s.id, !s.hidden) }
                if (!s.hidden) toast(c, tr("Hidden. Start → Show hidden tracks brings it back."))
            })
            add(tr("Rename") to { renaming = s })
            add(tr("Move to…") to { moving = listOf(s) })
            add(tr("Export") to { saveSongs(c, listOf(s)) })
            // Several songs in one long track: cut at the quiet gaps, or by hand where it is playing.
            if (!s.cut && s.seconds >= 120) add(tr("Cut into its songs (at the quiet gaps)") to {
                if (Splits.start(c, listOf(s)) == 0) toast(c, tr("Wait until the other work is done."))
            })
            val at = if (SoundtrackPlayer.now?.song?.id == s.id) SoundtrackPlayer.position else 0.0
            if (at >= 1.0 && at <= s.seconds - 1.0) add(tr("Cut in two here ({1})", songTime(at)) to {
                act { Splits.cutAt(c, s, at) }
                toast(c, tr("Cut in two. Either piece's menu joins them again."))
            })
            if (s.cut) add(tr("Join the pieces again") to { act { Splits.join(c, s) } })
            if (ticked == null) add(tr("Select") to { ticked = setOf(s.id) })
            if (showGame) add(tr("Open its soundtrack") to { shell.open(Screen.Soundtrack(albumId = s.album)) })
        }) { menuFor = null }
    }
    moving?.let { l -> MoveDialog(c, scope, l) { moving = null } }
    listFor?.let { ids ->
        val lists = remember { db.lists() }
        ChoiceDialog(tr("Add to a playlist"), listOf<Pair<String, () -> Unit>>(tr("＋ New playlist") to { naming = ids }) + lists.map { l ->
            (l.name + "  ·  " + songsText(l.count)) to { act { db.addToList(l.id, ids) }; toast(c, tr("Added to {1}", l.name)) }
        }) { listFor = null }
    }
    naming?.let { ids ->
        NameDialog(tr("New playlist"), newListName(), onDone = { n -> naming = null; if (n.isNotBlank()) act { db.addToList(db.createList(n), ids) } }, onCancel = { naming = null })
    }
    renaming?.let { s ->
        NameDialog(tr("Rename"), s.title, onDone = { n -> renaming = null; act { db.rename(s.id, n) } }, onCancel = { renaming = null })
    }
}

@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun SongRow(s: Song, place: Int, sub: String?, playing: Boolean, start: Boolean, onFocus: () -> Unit, onPlay: () -> Unit, onMenu: () -> Unit,
                    onFavourite: () -> Unit, /** Ticked or not while songs are being ticked; null otherwise. */ ticked: Boolean? = null,
                    onLong: () -> Unit = onMenu, onX: () -> Unit = onFavourite) {
    val shape = lookShape()
    val pad = LocalPadMode.current
    // In a console's look the chosen line stands out as in its game list: the one with the highlight, by touch the one that plays.
    val look = LocalConsoleTheme.current
    var focused by remember { mutableStateOf(false) }
    val chosen = look != null && (if (pad) focused else playing && ticked == null)
    val words = rowInk(chosen)
    Row(Modifier.fillMaxWidth().startHere(start).focusRing(shape, zoom = false, ring = look == null).onFocusChanged { focused = it.isFocused; if (it.isFocused) onFocus() }.clip(shape)
        .picked(chosen, shape)
        .then(if (!chosen && (playing || ticked == true)) Modifier.background(MaterialTheme.colorScheme.primary.copy(alpha = 0.16f)) else Modifier)
        .onKeyEvent { e ->
            if (e.nativeKeyEvent.keyCode != AKey.KEYCODE_BUTTON_X) false
            else { if (e.type == KeyEventType.KeyUp) onX(); true }
        }
        .combinedClickable(onClick = onPlay, onLongClick = onLong).padding(horizontal = 8.dp, vertical = 7.dp), verticalAlignment = Alignment.CenterVertically) {
        Box(Modifier.width(34.dp), contentAlignment = Alignment.Center) {
            val mark = if (chosen) words.ink else MaterialTheme.colorScheme.primary
            if (ticked == true) Icon(Icons.Filled.CheckCircle, tr("Selected"), Modifier.size(22.dp), tint = mark)
            else if (ticked == false) Box(Modifier.size(20.dp).clip(CircleShape).background(words.dim.copy(alpha = 0.28f)))
            else if (words.arrow) PickArrow(Modifier.size(13.dp))
            else if (playing) Icon(SongIcons.Note, tr("Playing"), Modifier.size(18.dp), tint = mark)
            else Text("$place", style = MaterialTheme.typography.labelMedium, color = words.dim)
        }
        Column(Modifier.weight(1f)) {
            Text(cased(s.title), style = MaterialTheme.typography.bodyLarge, fontWeight = if (playing) FontWeight.SemiBold else null, maxLines = 1,
                overflow = TextOverflow.Ellipsis, color = if (s.hidden) words.dim.copy(alpha = 0.55f) else if (chosen) words.ink else Color.Unspecified)
            if (!sub.isNullOrEmpty()) Text(cased(sub), style = MaterialTheme.typography.bodySmall, color = words.dim, maxLines = 1,
                overflow = TextOverflow.Ellipsis)
        }
        Text(songTime(s.seconds), Modifier.padding(start = 8.dp), style = MaterialTheme.typography.labelMedium, color = words.dim)
        Icon(if (s.favorite) Icons.Filled.Favorite else Icons.Filled.FavoriteBorder, if (s.favorite) tr("Favourite") else tr("Add to favourites"),
            Modifier.padding(start = 8.dp).size(34.dp).clip(CircleShape).focusProperties { canFocus = false }.clickable(onClick = onFavourite).padding(6.dp),
            tint = if (s.favorite) (if (chosen) words.ink else buttonColor(ButtonColor.HEART) ?: MaterialTheme.colorScheme.primary) else words.dim.copy(alpha = 0.6f))
        if (!pad) Icon(Icons.Filled.MoreVert, tr("More"), Modifier.size(34.dp).clip(CircleShape).focusProperties { canFocus = false }.clickable(onClick = onMenu).padding(6.dp),
            tint = words.dim)
    }
}

/** Where to move songs: to Music, Jingles or Sounds. */
@Composable
internal fun MoveDialog(c: Context, scope: CoroutineScope, l: List<Song>, onClose: () -> Unit) {
    fun move(kind: Int) {
        scope.launch {
            withContext(Dispatchers.IO) { runCatching { Soundtracks.db(c).setKinds(l, kind) } }
                .onSuccess { toast(c, when (kind) { MUSIC -> tr("Moved to Music"); JINGLE -> tr("Moved to Jingles"); else -> tr("Moved to Sounds") }) }
                .onFailure { android.util.Log.w("Soundtracks", "not written: $it"); toast(c, tr("That could not be saved. Is the storage full?")) }
            Soundtracks.changed(); SoundtrackPlayer.reread()
        }
    }
    // (Where all of them are already is left out.)
    ChoiceDialog(if (l.size == 1) l.first().title else trPlural(l.size, "{1} song selected", "{1} songs selected", l.size),
        listOf(MUSIC to tr("Move to Music"), JINGLE to tr("Move to Jingles"), SOUND to tr("Move to Sounds")).filter { (k, _) -> l.any { it.kind != k } }
            .map { (k, label) -> label to { move(k) } }, onClose)
}

/** Exports the music of whole games: those that have some, and whose file is there (or whose music is kept). */
internal fun exportGames(c: Context, l: List<Soundtrack>) {
    val able = canExport(l)
    if (able.isEmpty()) toast(c, tr("No music to export")) else Export.albums(able)
}
internal fun canExport(l: List<Soundtrack>) = l.filter { it.tunes > 0 && (!it.own || SoundKeep.alone(it) || File(it.path).exists()) }

/** Looks for the games' own music again; not tied to a page. (A ready-made soundtrack stays as it is.) */
internal fun rescanGames(shell: Shell, l: List<Soundtrack>) {
    val c = shell.activity
    kotlin.concurrent.thread(name = "scan-start") {
        val games = l.flatMap { Soundtracks.db(c).group(it.id) }.mapNotNull { a -> a.game.takeIf { it.isNotEmpty() }?.let { shell.db.gameByPath(it) } }.filter { it.system in Soundtracks.OWN }
        val n = if (games.isEmpty() || Soundtracks.running) 0 else Soundtracks.lookThrough(c, games, again = true, fresh = true)
        if (n == 0) c.runOnUiThread { toast(c, if (Soundtracks.running) tr("Wait until the other work is done.") else tr("Nothing to scan")) }
    }
}

/** Above a list while its songs or games are being ticked: how many, and what to do with them. [back]: B does something else first. */
@Composable
internal fun TickBar(count: Int, all: Pair<String, () -> Unit>, actions: List<Pair<String, () -> Unit>>, back: Boolean = false, onDone: () -> Unit) {
    val pad = LocalPadMode.current
    Column(Modifier.fillMaxWidth().background(MaterialTheme.colorScheme.primary.copy(alpha = 0.14f)).padding(start = 14.dp, end = 6.dp, top = 4.dp, bottom = 4.dp)) {
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            Text(tr("{1} selected", count), fontWeight = FontWeight.SemiBold, maxLines = 1)
            if (pad) Text(if (back) tr("X: export  ·  Select: more  ·  B: back") else tr("X: export  ·  Select: more  ·  B: done"), Modifier.weight(1f), style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
            else {
                Spacer(Modifier.weight(1f))
                TabChip(all.first, false, all.second)
                TabChip("✕", false, onDone)
            }
        }
        if (!pad) Row(Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            actions.forEachIndexed { i, (label, run) -> TabChip(label, i == 0, run) }
        }
    }
}

/** The size of the round buttons beside the box art. */
private val ROUND = 46.dp

/** How much farther a song list's rows stay from the right edge (its scroll bar) than from the left: what is centred on the page starts that much later. */
private val LocalBarSide = compositionLocalOf { 0.dp }

/** The parts of a page side by side, all as wide as each other and in the middle: Music, Jingles, Sounds. Each: its name, how many, whether it is open, what a tap does. */
private class Part(val label: String, val count: Int, val open: Boolean, val run: () -> Unit)

@Composable
private fun PartTabs(parts: List<Part>, modifier: Modifier = Modifier) {
    // (With a controller LB / RB change the tab: nothing to land on here, as with TabChip.)
    val pad = LocalPadMode.current
    val scheme = MaterialTheme.colorScheme
    val shape = lookShape(8.dp)
    Box(modifier.fillMaxWidth().padding(start = LocalBarSide.current), contentAlignment = Alignment.Center) {
        Row(Modifier.widthIn(max = 520.dp).fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            for (p in parts) Row(Modifier.weight(1f).height(36.dp).focusProperties { canFocus = !pad }.focusRing(shape, zoom = false).clip(shape)
                .background(if (p.open) scheme.secondaryContainer else Color.Transparent).border(1.dp, if (p.open) Color.Transparent else scheme.outline, shape)
                .selectable(p.open, role = Role.Tab, onClick = p.run).padding(horizontal = 6.dp),
                horizontalArrangement = Arrangement.Center, verticalAlignment = Alignment.CenterVertically) {
                val ink = if (p.open) scheme.onSecondaryContainer else scheme.onSurfaceVariant
                Text(cased(p.label), Modifier.weight(1f, fill = false), color = ink, style = MaterialTheme.typography.labelLarge, maxLines = 1, overflow = TextOverflow.Ellipsis)
                Text("${p.count}", Modifier.padding(start = 7.dp), color = ink.copy(alpha = 0.7f), style = MaterialTheme.typography.labelLarge, maxLines = 1)
            }
        }
    }
}

/** Play and Shuffle for a list of songs (Shuffle plays music only), as round buttons; [more] adds others. */
@Composable
private fun PlayButtons(shell: Shell, music: List<Song>, name: String, start: Boolean, more: @Composable () -> Unit = {}) {
    val c = shell.activity
    Row(Modifier.padding(top = 2.dp), horizontalArrangement = Arrangement.spacedBy(10.dp), verticalAlignment = Alignment.CenterVertically) {
        RoundButton(Icons.Filled.PlayArrow, tr("Play"), ROUND, Modifier.startHere(start), filled = true, enabled = music.isNotEmpty(), color = ButtonColor.PLAY) { SoundtrackPlayer.play(c, music, 0, name, mix = false) }
        RoundButton(SongIcons.Shuffle, tr("Shuffle"), ROUND, outlined = true, enabled = music.size > 1, color = ButtonColor.SHUFFLE) { SoundtrackPlayer.play(c, music, 0, name, mix = true) }
        more()
    }
}

// ---- Soundtracks: games, favourites, playlists ----------------------------------------------------------------------

/** The makers, in the order their consoles are listed. */
private val MAKERS = listOf("Nintendo", "Sony", "Sega", "Microsoft", "NEC", "Arcade")

/** A console on the Consoles tab. */
private const val BARE_ROW = "consoles-without-music"
internal class ConsoleRow(val id: String, val name: String, val maker: String, val games: Int, val songs: Int, val without: Int = 0, val tunes: Int = 0)

/**
 * Soundtracks, laid out as a music app is: Consoles (each opens its games), Games, Tracks (every piece of music) and
 * Playlists (Favourites first). LB / RB change the tab, Y opens Now playing, Start has the sorting and the rest. The tab
 * is kept while the app runs, and so is the page that was open under it ([SoundtrackPages.open]).
 */
@Composable
fun SoundtracksScreen(shell: Shell) {
    val c = shell.activity
    val db = remember { Soundtracks.db(c) }
    val v by Soundtracks.version.collectAsState()
    val scope = rememberCoroutineScope()
    val tab = SoundtrackPages.tab
    val prefs = remember { Soundtracks.prefs(c) }
    var consoleSort by remember { mutableIntStateOf(prefs.getInt("console_sort", 0)) }
    var trackSort by remember { mutableIntStateOf(prefs.getInt("track_sort", SORT_NEW)) }
    var naming by remember { mutableStateOf(false) }
    var lastConsole by rememberSaveable { mutableStateOf<String?>(null) }
    var showBare by rememberSaveable { mutableStateOf(false) }
    val padMode = LocalPadMode.current
    val looking = Soundtracks.progress.collectAsState().value?.ended == false
    LaunchedEffect(Unit) { Soundtracks.learnNames(c) }
    LaunchedEffect(v) { SoundGroups.refresh(c) }
    // One tile a game: its own music, else a ready-made soundtrack.
    val withHidden = SoundtrackPages.showHidden
    val albums by produceState(SoundLists.last(null, withHidden), v, withHidden) { value = withContext(Dispatchers.IO) { SoundLists.games(c, null, withHidden) } }
    val showHidden = SoundtrackPages.showHidden
    // (Read once the Tracks are in view, also while they are being swiped in.)
    var inTracks by remember { mutableStateOf(tab == 2) }
    val tracks by produceState(if (inTracks) SoundLists.tracks(trackSort, showHidden) else null, v, trackSort, inTracks, showHidden) {
        if (inTracks) value = withContext(Dispatchers.IO) { SoundLists.tracks(c, trackSort, showHidden) }
    }
    val favourites by produceState(0, v) { value = withContext(Dispatchers.IO) { db.favorites().count { !it.hidden } } }
    val lists by produceState(emptyList<SongList>(), v) { value = withContext(Dispatchers.IO) { db.lists() } }
    val libraryVersion by shell.library.version.collectAsState()
    val games by produceState(emptyList<Game>(), libraryVersion) { value = withContext(Dispatchers.IO) { shell.db.everything().filter { !it.missing } } }
    val readable = remember(games) { games.count { it.system in Soundtracks.OWN } }
    // The Soundtracks folder is read again each visit (its files only). Games are never scanned by themselves: only when
    // a scan is started.
    LaunchedEffect(libraryVersion) {
        withContext(Dispatchers.IO) { runCatching { Soundtracks.readFolder(c, shell.systems, shell.db) } }
    }
    fun lookThrough() {
        scope.launch {
            val n = withContext(Dispatchers.IO) { Soundtracks.lookThrough(c, shell.library.now(c)) }
            if (n == 0 && !Soundtracks.running) toast(c, tr("Every game has been looked through already"))
        }
    }
    fun shuffleAll() = scope.launch {
        val all = withContext(Dispatchers.IO) { db.allMusic() }
        if (all.isEmpty()) toast(c, tr("No music yet")) else SoundtrackPlayer.shuffleAll(c, all, tr("All music"))
    }
    // (How many games each console has in the library: a console with games and no music yet is listed last.)
    // (Null until they are counted: the list is shown whole or not at all. Shown without its last part, the place it had
    // been scrolled to was not there yet, and Back ended at the top of "Consoles without music".)
    val counted by produceState(SoundLists.owned, v, libraryVersion) {
        value = withContext(Dispatchers.IO) { runCatching { shell.db.everything().filter { !it.missing }.groupingBy { it.system }.eachCount() }.getOrDefault(emptyMap()) }.also { SoundLists.owned = it }
    }
    val owned = counted.orEmpty()
    val consoles = remember(albums, consoleSort, owned) {
        val rows = albums.orEmpty().groupBy { it.system }.map { (id, l) -> consoleRow(shell, id, l) }
        fun sorted(rows: List<ConsoleRow>) = when (consoleSort) {
            1 -> rows.sortedBy { it.name.lowercase() }
            2 -> rows.sortedByDescending { it.songs }
            else -> rows.sortedWith(compareBy({ MAKERS.indexOf(it.maker).let { i -> if (i < 0) 99 else i } }, { it.maker }, { shell.system(it.id)?.place ?: 999 }))
        }
        val have = rows.map { it.id }.toSet()
        val none = if (rows.isEmpty()) emptyList() else owned.filter { (id, n) ->
            n > 0 && id !in have && id in Soundtracks.OWN
        }.map { (id, n) -> ConsoleRow(id, shell.system(id)?.name ?: id, shell.system(id)?.group.orEmpty(), 0, 0, n) }
        sorted(rows) + sorted(none)
    }
    // The tabs are pages side by side: a swipe goes to the next one. (With a controller LB / RB do, and the highlight stays on its page.)
    val pager = rememberPagerState(initialPage = tab) { 4 }
    LaunchedEffect(tab) { if (pager.currentPage != tab) pager.scrollToPage(tab) }
    LaunchedEffect(pager) { snapshotFlow { pager.settledPage }.drop(1).collect { SoundtrackPages.tab = it } }
    ScreenMenu(shell, tr("Retro Tracks")) {
        buildList {
            // (What has a button or a key on the page is not in the menu as well: Y is Now playing; on Tracks, shuffle is at
            // the top right. With a controller the top bar's buttons are not shown and X is Favourite there, so it stays.)
            if (padMode) add(NavItem("Search", icon = Icons.Outlined.Search, action = { shell.open(Screen.SoundtrackSearch) }))
            if (tab != 2 || padMode) add(NavItem("Shuffle all music", action = { shuffleAll() }))
            if (tab == 0 && consoles.size > 1) add(navChoice("Sort", listOf(0, 1, 2), consoleSort,
                { when (it) { 0 -> tr("Maker"); 1 -> tr("Name"); else -> tr("Most songs") } }) { consoleSort = it; prefs.edit().putInt("console_sort", it).apply() })
            if (tab == 2) {
                add(navChoice("Sort", listOf(SORT_NEW, SORT_NAME, SORT_GAME, SORT_PLAYED), trackSort, { sortName(it, tr("Newest first")) }) {
                    trackSort = it; prefs.edit().putInt("track_sort", it).apply() })
                add(NavItem("Show hidden tracks", checked = showHidden, action = { SoundtrackPages.showHidden = !showHidden }))
            }
            if (tab == 1) add(NavItem("Show hidden games", checked = showHidden, action = { SoundtrackPages.showHidden = !showHidden }))
            add(if (looking) NavItem("Stop scanning", action = { Soundtracks.stop() })
                else NavItem("Scan games", action = { shell.open(Screen.SoundtrackScan) }))
            addAll(stopRows(scan = false))
            if (Scraper.available) add(if (Scraper.running) NavItem("Stop scraping", action = { Scraper.stop() }) else NavItem("Scrape games", action = { shell.open(Screen.Scrape) }))
            add(NavItem("Game folders", action = { shell.open(Screen.Folders) }))
            add(NavItem("Settings", icon = Icons.Outlined.Settings, action = { shell.open(Screen.SoundtrackSettings) }))
        }
    }
    SoundPage {
        Column(Modifier.fillMaxSize().swallowX().onPreviewKeyEvent { e ->
            val code = e.nativeKeyEvent.keyCode
            if (code != AKey.KEYCODE_BUTTON_L1 && code != AKey.KEYCODE_BUTTON_R1 && code != AKey.KEYCODE_BUTTON_Y) return@onPreviewKeyEvent false
            if (e.type == KeyEventType.KeyUp) when (code) {
                AKey.KEYCODE_BUTTON_Y -> if (SoundtrackPlayer.now != null) shell.open(Screen.NowPlaying)
                AKey.KEYCODE_BUTTON_L1 -> SoundtrackPages.tab = (tab + 3) % 4
                else -> SoundtrackPages.tab = (tab + 1) % 4
            }
            true
        }) {
            TopBar(tr("Retro Tracks"), null) {
                // Shuffle is where there is something to shuffle: all music on Tracks, a console's or a game's on its own page.
                if (tab == 2) BarIcon(SongIcons.Shuffle, tr("Shuffle all music")) { shuffleAll() }
                BarIcon(Icons.Outlined.Search, tr("Search")) { shell.open(Screen.SoundtrackSearch) }
                BarIcon(Icons.Outlined.Settings, tr("Settings")) { shell.open(Screen.SoundtrackSettings) }
            }
            TabStrip(listOf(
                tr("Consoles") to consoles.count { it.tunes > 0 }.let { if (it > 0) "$it" else "" },
                tr("Games") to (albums?.size?.takeIf { it > 0 }?.toString() ?: ""),
                tr("Tracks") to (albums?.sumOf { it.music }?.takeIf { it > 0 }?.toString() ?: ""),
                tr("Playlists") to "${lists.size + 1}"), pager.targetPage) { SoundtrackPages.tab = it }
            SoundtrackJobs()
            // (While songs or games are being ticked the page stays: leaving it would lose the ticks.)
            HorizontalPager(pager, Modifier.weight(1f).fillMaxWidth(), userScrollEnabled = !padMode && !SoundtrackPages.selecting, key = { it }) { page ->
                Box(Modifier.fillMaxSize().focusProperties {
                    onExit = { if (requestedFocusDirection == FocusDirection.Left || requestedFocusDirection == FocusDirection.Right) cancelFocusChange() }
                }.focusGroup()) {
                when (page) {
                    // Nothing yet: the first-time words, as on Games.
                    0 -> if (albums.isNullOrEmpty()) GamesTab(shell, albums, albums != null, readable, looking, look = ::lookThrough)
                    else if (counted == null) Text(tr("Looking…"), Modifier.padding(20.dp))
                    else if (SoundLook.grid) ConsoleGrid(consoles, showBare, { showBare = !showBare }, lastConsole, { lastConsole = it }) { lastConsole = it; shell.open(Screen.SoundtrackConsole(it)) }
                    else WrapColumn(Modifier.fillMaxSize(), contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp)) {
                        // Consoles with music first; the ones without wait behind a closed row, as a console's games without music do.
                        // (A console whose games gave sounds only, "0 songs", has no music either.)
                        val with = consoles.filter { it.tunes > 0 }
                        val bare = consoles.filter { it.tunes == 0 }
                        val shown = with + if (showBare) bare else emptyList()
                        val known = lastConsole != null && (lastConsole == BARE_ROW && bare.isNotEmpty() || shown.any { it.id == lastConsole })
                        itemsIndexed(with, key = { _, r -> r.id }) { i, r ->
                            ConsoleLine(r, start = if (known) lastConsole == r.id else i == 0,
                                onFocus = { lastConsole = r.id }) { lastConsole = r.id; shell.open(Screen.SoundtrackConsole(r.id)) }
                        }
                        if (bare.isNotEmpty()) item(key = BARE_ROW) {
                            BareRow(bare.size, showBare, if (known) lastConsole == BARE_ROW else with.isEmpty(), { lastConsole = BARE_ROW }) { showBare = !showBare }
                        }
                        if (showBare) itemsIndexed(bare, key = { _, r -> r.id }) { _, r ->
                            ConsoleLine(r, start = known && lastConsole == r.id,
                                onFocus = { lastConsole = r.id }) { lastConsole = r.id; shell.open(Screen.SoundtrackConsole(r.id)) }
                        }
                    }
                    1 -> GamesTab(shell, albums, albums.isNullOrEmpty(), readable, looking, look = ::lookThrough)
                    2 -> {
                        DisposableEffect(Unit) { inTracks = true; onDispose { inTracks = false } }
                        SongListBody(shell, tracks.orEmpty(), tr("All music"), Modifier.fillMaxSize(), showGame = true, showPlays = trackSort == SORT_PLAYED,
                            empty = if (tracks == null) tr("Looking…") else tr("No music yet. Start → Scan games finds the music in your games."))
                    }
                    else -> WrapColumn(Modifier.fillMaxSize(), contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp)) {
                        item(key = "favourites") {
                            Box(Modifier.startHere(true)) {
                                SettingRow(tr("♥ Favourites"), if (favourites == 0) tr("Press X on a song (or tap its heart) to keep it here") else songsText(favourites)) {
                                    shell.open(Screen.SongList(SoundtrackPages.FAVOURITES))
                                }
                            }
                        }
                        itemsIndexed(lists, key = { _, l -> l.id }) { _, l ->
                            SettingRow(l.name, songsText(l.count) + (if (l.count > 0) "  ·  " + lengthText(l.seconds) else "")) { shell.open(Screen.SongList(l.id)) }
                        }
                        item(key = "new") {
                            SettingRow(tr("＋ New playlist"), tr("Add songs to it from any song's menu (Select, or ⋮)")) { naming = true }
                        }
                    }
                }
                }
            }
            MiniPlayer(shell)
        }
    }
    if (naming) NameDialog(tr("New playlist"), newListName(), onDone = { n ->
        naming = false
        if (n.isNotBlank()) scope.launch { withContext(Dispatchers.IO) { db.createList(n) }; Soundtracks.changed() }
    }, onCancel = { naming = false })
}

fun jinglesText(n: Int) = trPlural(n, "{1} jingle", "{1} jingles", n)

/** What a sorting is called ([newest]: the words for [SORT_NEW], which differ from list to list). */
fun sortName(sort: Int, newest: String) = when (sort) { SORT_NAME -> tr("Song name"); SORT_GAME -> tr("Game name"); SORT_PLAYED -> tr("Most played"); else -> newest }

/** The console [id] with its games [l]. */
internal fun consoleRow(shell: Shell, id: String, l: List<Soundtrack>): ConsoleRow {
    val c = shell.activity
    return ConsoleRow(id, shell.system(id)?.name ?: id, shell.system(id)?.group.orEmpty(), l.size, l.sumOf { it.music }, tunes = l.sumOf { it.tunes })
}

/** What a console holds: its maker, its games and its songs. */
private fun consoleSum(r: ConsoleRow): String = (if (r.games == 0) listOfNotNull(r.maker.ifEmpty { null }, tr("No music yet"), trPlural(r.without, "{1} game", "{1} games", r.without))
    else listOfNotNull(r.maker.ifEmpty { null }, trPlural(r.games, "{1} game", "{1} games", r.games), songsText(r.songs))).joinToString("  ·  ")

/** The closed row over the consoles without music. */
@Composable
private fun BareRow(n: Int, open: Boolean, start: Boolean, onFocus: () -> Unit, onClick: () -> Unit) {
    val line = lookShape()
    Row(Modifier.fillMaxWidth().padding(top = 10.dp).startHere(start).focusRing(line, zoom = false).onFocusChanged { if (it.isFocused) onFocus() }.clip(line)
        .background(MaterialTheme.colorScheme.surfaceContainerHigh.copy(alpha = 0.7f)).clickable(onClick = onClick)
        .padding(horizontal = 12.dp, vertical = 10.dp), verticalAlignment = Alignment.CenterVertically) {
        Column(Modifier.weight(1f)) {
            Text(cased(tr("Consoles without music") + "  ·  " + n), style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.Bold)
            Text(cased(tr("Their games are in your folders, with no music found yet")), style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
        Text(if (open) "▾" else "▸", style = MaterialTheme.typography.titleLarge, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}

/** Down from above a short last row of tiles goes to the row's last tile (nothing is straight below). [at]: this tile's place of [n]. */
private fun Modifier.downToLast(grid: LazyGridState, scope: CoroutineScope, at: Int, n: Int, last: () -> FocusRequester?): Modifier = onPreviewKeyEvent { e ->
    if (e.nativeKeyEvent.keyCode != AKey.KEYCODE_DPAD_DOWN) return@onPreviewKeyEvent false
    val cols = (grid.layoutInfo.visibleItemsInfo.maxOfOrNull { it.column } ?: 0) + 1
    if (at < 0 || at + cols < n || at / cols >= (n - 1) / cols) return@onPreviewKeyEvent false
    if (e.type == KeyEventType.KeyDown) scope.launch { grid.scrollToItem(n - 1); delay(40); runCatching { last()?.requestFocus() } }
    true
}

/** The consoles as tiles (Soundtrack settings → Look): those with music, then the closed row over the others. */
@Composable
private fun ConsoleGrid(consoles: List<ConsoleRow>, showBare: Boolean, onBare: () -> Unit, last: String?, onFocus: (String) -> Unit, onOpen: (String) -> Unit) {
    val with = consoles.filter { it.tunes > 0 }
    val bare = consoles.filter { it.tunes == 0 }
    val known = last != null && (last == BARE_ROW && bare.isNotEmpty() || (with + if (showBare) bare else emptyList()).any { it.id == last })
    val grid = rememberGridPlace()
    val scope = rememberCoroutineScope()
    val spots = remember { HashMap<String, FocusRequester>() }
    fun spot(id: String) = spots.getOrPut(id) { FocusRequester() }
    LazyVerticalGrid(gameCells(), Modifier.fillMaxSize(), state = grid, contentPadding = PaddingValues(start = 12.dp, end = 12.dp, top = 10.dp, bottom = 16.dp),
        horizontalArrangement = Arrangement.spacedBy(10.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
        itemsIndexed(with, key = { _, r -> r.id }) { i, r ->
            ConsoleTile(r, if (known) last == r.id else i == 0, Modifier.focusRequester(spot(r.id)).downToLast(grid, scope, i, with.size) { spots[with.last().id] }, { onFocus(r.id) }) { onOpen(r.id) }
        }
        if (bare.isNotEmpty()) item(key = BARE_ROW, span = { GridItemSpan(maxLineSpan) }) { BareRow(bare.size, showBare, if (known) last == BARE_ROW else with.isEmpty(), { onFocus(BARE_ROW) }, onBare) }
        if (showBare) itemsIndexed(bare, key = { _, r -> r.id }) { _, r -> ConsoleTile(r, known && last == r.id, Modifier, { onFocus(r.id) }) { onOpen(r.id) } }
    }
}

@Composable
private fun ConsoleTile(r: ConsoleRow, start: Boolean, modifier: Modifier, onFocus: () -> Unit, onClick: () -> Unit) {
    val shape = lookShape(12.dp)
    Column(Modifier.startHere(start).then(modifier).focusRing(shape).onFocusChanged { if (it.isFocused) onFocus() }.clip(shape)
        .background(MaterialTheme.colorScheme.surfaceContainerHigh.copy(alpha = 0.6f)).clickable(onClick = onClick).padding(10.dp), horizontalAlignment = Alignment.CenterHorizontally) {
        Box(Modifier.fillMaxWidth().aspectRatio(if (SoundLook.models) 4f / 3f else 2f), contentAlignment = Alignment.Center) {
            ConsolePicture(r.id, r.maker, if (SoundLook.models) Modifier.fillMaxSize() else Modifier.fillMaxSize().padding(horizontal = 6.dp, vertical = 12.dp))
        }
        // Name and counts sit a little into the empty edge under the picture, so the tile is no higher for having two lines of counts.
        Column(Modifier.fillMaxWidth().raised(if (SoundLook.models) 3.dp else 7.dp), horizontalAlignment = Alignment.CenterHorizontally) {
            // (A tile is narrow: "Genesis / Mega Drive" is "Genesis" here.)
            FitText(cased(if (r.id == "nes") "NES" else r.name.substringBefore(" / ")), 20.dp, MaterialTheme.typography.bodyMedium.copy(fontWeight = FontWeight.SemiBold), Modifier.fillMaxWidth())
            Row(Modifier.fillMaxWidth().padding(top = 2.dp)) {
                TileCount(tr("Games"), if (r.games > 0) r.games else r.without, Modifier.weight(1f))
                TileCount(tr("Songs"), r.songs, Modifier.weight(1f))
            }
        }
    }
}

/** One of a tile's two counts: what is counted, and under it how many. */
@Composable
private fun TileCount(what: String, n: Int, modifier: Modifier) {
    Column(modifier, horizontalAlignment = Alignment.CenterHorizontally) {
        FitText(cased(what), 12.dp, MaterialTheme.typography.labelSmall, Modifier.fillMaxWidth(), color = MaterialTheme.colorScheme.onSurfaceVariant)
        FitText(java.text.NumberFormat.getIntegerInstance().format(n), 15.dp, MaterialTheme.typography.labelMedium, Modifier.fillMaxWidth().padding(horizontal = 1.dp))
    }
}

/** Moved up by [by], over the end of what is above it; what is below follows. */
private fun Modifier.raised(by: Dp): Modifier = layout { measurable, constraints ->
    val p = measurable.measure(constraints)
    val up = by.roundToPx()
    layout(p.width, (p.height - up).coerceAtLeast(0)) { p.place(0, -up) }
}

@Composable
internal fun ConsoleLine(r: ConsoleRow, start: Boolean, onFocus: () -> Unit, onClick: () -> Unit) {
    val shape = lookShape()
    Row(Modifier.fillMaxWidth().startHere(start).focusRing(shape, zoom = false).onFocusChanged { if (it.isFocused) onFocus() }.clip(shape)
        .clickable(onClick = onClick).padding(horizontal = 10.dp, vertical = 9.dp), verticalAlignment = Alignment.CenterVertically) {
        if (SoundLook.models) ConsolePicture(r.id, r.maker, Modifier.size(88.dp, 62.dp))
        else Box(Modifier.width(104.dp).height(34.dp), contentAlignment = Alignment.CenterStart) { ConsolePicture(r.id, r.maker, Modifier.fillMaxSize(), alignment = Alignment.CenterStart) }
        Column(Modifier.weight(1f).padding(start = 14.dp)) {
            Text(cased(r.name), style = MaterialTheme.typography.bodyLarge, fontWeight = FontWeight.SemiBold, maxLines = 1, overflow = TextOverflow.Ellipsis)
            Text(cased(consoleSum(r)),
                style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
        }
        Text("›", color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}

/** One console's games, by name (from the Consoles tab). X, or the button at the top right, shuffles all their music. */
@Composable
fun SoundtrackConsoleScreen(shell: Shell, system: String) {
    val c = shell.activity
    val db = remember { Soundtracks.db(c) }
    val v by Soundtracks.version.collectAsState()
    val scope = rememberCoroutineScope()
    val name = consoleName(shell, system)
    LaunchedEffect(v) { SoundGroups.refresh(c) }
    val withHidden = SoundtrackPages.showHidden
    val albums by produceState(SoundLists.last(system, withHidden), v, system, withHidden) { value = withContext(Dispatchers.IO) { SoundLists.games(c, system, withHidden) } }
    // The console's games that have no music, for whatever reason: listed below the others, to be searched for by hand.
    val listed by produceState(SoundLists.bare(system), v, system, shell.resumeTick) {
        value = withContext(Dispatchers.IO) { runCatching { Soundtracks.without(c, shell.db.everything(), system) }.getOrDefault(emptyList()) }.also { SoundLists.bare(system, it) }
    }
    val without = listed.orEmpty()
    fun shuffle() = scope.launch {
        val all = withContext(Dispatchers.IO) { db.musicOf(albums.orEmpty().map { it.id }) }
        if (all.isEmpty()) toast(c, tr("No music yet")) else SoundtrackPlayer.play(c, all, 0, name, mix = true)
    }
    // This console's games only: those not looked through yet, or ([again]) all of them once more.
    fun lookHere(again: Boolean) = scope.launch {
        val n = withContext(Dispatchers.IO) { Soundtracks.lookThrough(c, shell.library.now(c).filter { it.system == system }, again) }
        if (n == 0 && !Soundtracks.running) toast(c, tr("Every {1} game has been looked through already", name))
    }
    val padMode = LocalPadMode.current
    ScreenMenu(shell, name) {
        buildList {
            if (padMode) add(NavItem("Search", icon = Icons.Outlined.Search, action = { shell.open(Screen.SoundtrackSearch) }))
            if (system in Soundtracks.OWN) {
                if (Soundtracks.running) add(NavItem("Stop scanning", action = { Soundtracks.stop() }))
                else {
                    add(NavItem(tr("Scan new {1} games", name), action = { lookHere(false) }))
                    add(NavItem(tr("Rescan every {1} game", name), action = { lookHere(true) }))
                }
            }
            add(NavItem("Show hidden games", checked = withHidden, action = { SoundtrackPages.showHidden = !withHidden }))
            addAll(stopRows(scan = false))
            // Export: every soundtrack of the console with music that plays (sound files, MP3, FLAC, kept in Retro Tracks).
            albums.orEmpty().filter { it.tunes > 0 && (!it.own || SoundKeep.alone(it) || File(it.path).exists()) }.takeIf { it.isNotEmpty() }?.let { l ->
                add(NavItem(trPlural(l.size, "Export {1} soundtrack", "Export {1} soundtracks", l.size), action = { Export.albums(l) }))
            }
            add(NavItem("Settings", icon = Icons.Outlined.Settings, action = { shell.open(Screen.SoundtrackSettings) }))
        }
    }
    SoundPage {
        Column(Modifier.fillMaxSize().onPreviewKeyEvent { e ->
            val code = e.nativeKeyEvent.keyCode
            if (code != AKey.KEYCODE_BUTTON_X && code != AKey.KEYCODE_BUTTON_Y) return@onPreviewKeyEvent false
            if (e.type == KeyEventType.KeyUp) { if (code == AKey.KEYCODE_BUTTON_X) shuffle() else if (SoundtrackPlayer.now != null) shell.open(Screen.NowPlaying) }
            true
        }) {
            // (In a console's look the page is headed as its game list in the Game Room is.)
            val look = LocalConsoleTheme.current
            TopBar(look?.title ?: name, shell::back, sub = look?.let { name + (albums?.size?.let { n -> "  ·  $n" } ?: "") }) {
                BarIcon(SongIcons.Shuffle, tr("Shuffle {1} music", name)) { shuffle() }
                BarIcon(Icons.Outlined.Search, tr("Search")) { shell.open(Screen.SoundtrackSearch) }
            }
            SoundtrackJobs()
            Box(Modifier.weight(1f).fillMaxWidth()) { GamesTab(shell, albums.takeIf { listed != null }, false, 0, false, without) {} }
            MiniPlayer(shell)
        }
    }
}

@Composable
private fun GamesTab(shell: Shell, albums: List<Soundtrack>?, none: Boolean, readable: Int, looking: Boolean,
                     without: List<Pair<Game, String>> = emptyList(), look: () -> Unit) {
    var last by rememberSaveable { mutableStateOf<Long?>(null) }
    // Games without music (a console's page): closed until asked for; the game opened from it is where one comes back to.
    var showWithout by rememberSaveable { mutableStateOf(false) }
    var lastWithout by rememberSaveable { mutableStateOf<Long?>(null) }
    val grid = rememberGridPlace()
    val c = shell.activity
    val scope = rememberCoroutineScope()
    val spots = remember { HashMap<Long, FocusRequester>() }
    var menu by remember { mutableStateOf<Soundtrack?>(null) }
    // Ticking, as with songs: a long press ticks a game (with a controller: Select → Select). From then on a tap or A
    // ticks and unticks; B or the bar's ✕ ends it.
    var ticked by remember { mutableStateOf<Set<Long>?>(null) }
    var tickMenu by remember { mutableStateOf(false) }
    DisposableEffect(ticked != null) { SoundtrackPages.selecting = ticked != null; onDispose { SoundtrackPages.selecting = false } }
    BackHandler(enabled = ticked != null) { ticked = null }
    fun tick(a: Soundtrack) { ticked = (ticked ?: emptySet()).let { if (a.id in it) it - a.id else it + a.id } }
    fun hideGames(l: List<Soundtrack>) {
        val hide = l.any { !it.hidden }
        scope.launch { withContext(Dispatchers.IO) { val db = Soundtracks.db(c); db.setAlbumsHidden(l.flatMap { a -> db.group(a.id) }.map { it.id }, hide) }; Soundtracks.changed() }
        toast(c, if (hide) tr("Hidden. Start → Show hidden games brings them back.") else tr("Shown again"))
    }
    val chosen = ticked?.let { t -> albums.orEmpty().filter { it.id in t } }.orEmpty()
    fun withChosen(then: (List<Soundtrack>) -> Unit) { if (chosen.isEmpty()) toast(c, tr("Select some games first")) else { then(chosen); ticked = null } }
    val hideLabel = if (chosen.isNotEmpty() && chosen.all { it.hidden }) tr("Show again") else tr("Hide")
    // The music of the ticked games, game after game, into a playlist.
    var listFor by remember { mutableStateOf<List<Soundtrack>?>(null) }
    var naming by remember { mutableStateOf<List<Soundtrack>?>(null) }
    fun addTo(l: List<Soundtrack>, list: (SoundtrackDb) -> Pair<Long, String>) {
        scope.launch {
            val (added, name) = withContext(Dispatchers.IO) {
                val db = Soundtracks.db(c)
                val ids = l.flatMap { a -> db.musicOf(listOf(a.id), jingles = a.music == 0).map { it.id } }
                val (id, name) = list(db)
                db.addToList(id, ids) to name
            }
            Soundtracks.changed()
            toast(c, trPlural(added, "{1} song added to {2}", "{1} songs added to {2}", added, name))
        }
    }
    listFor?.let { l ->
        val lists = remember { Soundtracks.db(c).lists() }
        ChoiceDialog(tr("Add to a playlist"), listOf<Pair<String, () -> Unit>>(tr("＋ New playlist") to { naming = l }) + lists.map { p ->
            (p.name + "  ·  " + songsText(p.count)) to { addTo(l) { p.id to p.name } }
        }) { listFor = null }
    }
    naming?.let { l ->
        NameDialog(tr("New playlist"), if (l.size == 1) l.first().title else newListName(), onDone = { n -> naming = null; if (n.isNotBlank()) addTo(l) { it.createList(n) to n.trim() } }, onCancel = { naming = null })
    }
    val actions = listOf(tr("Export") to { withChosen { exportGames(c, it) } }, tr("Rescan") to { withChosen { rescanGames(shell, it) } }, hideLabel to { withChosen { hideGames(it) } },
        tr("Playlist") to { withChosen { l -> listFor = l.filter { it.tunes > 0 }.ifEmpty { toast(c, tr("No music in these")); null } } })
    val all = (if (chosen.isNotEmpty() && chosen.size == albums?.size) tr("Unselect all") else tr("Select all")) to { ticked = if (chosen.size == albums?.size) emptySet() else albums.orEmpty().map { it.id }.toSet() }
    // Select on a game: its menu (by touch: ⋯ on the bar while it is the only one ticked).
    val onSelect by rememberUpdatedState { if (ticked != null) tickMenu = true else albums?.firstOrNull { it.id == last }?.let { menu = it }; Unit }
    DisposableEffect(albums) {
        val h: () -> Unit = { onSelect() }
        if (albums != null && !none) PadSelect.handler = h
        onDispose { if (PadSelect.handler === h) PadSelect.handler = null }
    }
    if (tickMenu) ChoiceDialog(trPlural(chosen.size, "{1} game selected", "{1} games selected", chosen.size), actions + listOf(all,
        tr("Done") to { ticked = null })) { tickMenu = false }
    menu?.let { a ->
        fun songs(then: (List<Song>) -> Unit) {
            scope.launch { val all = withContext(Dispatchers.IO) { Soundtracks.db(c).musicOf(listOf(a.id), jingles = a.music == 0) }; if (all.isNotEmpty()) then(all) }
        }
        ChoiceDialog(a.title, listOf(
            tr("Play") to { songs { SoundtrackPlayer.play(c, it, 0, a.title, mix = false) } },
            tr("Shuffle") to { songs { SoundtrackPlayer.play(c, it, 0, a.title, mix = true) } },
            tr("Add to the queue") to { songs { SoundtrackPlayer.addToQueue(c, it, a.title) } },
            tr("Open") to { shell.open(Screen.Soundtrack(albumId = a.id)) },
        ).let { if (a.tunes > 0) it else it.takeLast(1) } + listOf(
            tr("Add to a playlist") to { listFor = listOf(a) },
            tr("Export") to { exportGames(c, listOf(a)) },
            tr("Rescan") to { rescanGames(shell, listOf(a)) },
            (if (a.hidden) tr("Show again") else tr("Hide")) to { hideGames(listOf(a)) },
            tr("Select") to { ticked = setOf(a.id) },
        )) { menu = null }
    }
    when {
        albums == null -> Text(tr("Looking…"), Modifier.padding(20.dp))
        none -> Column(Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(20.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
            Text(tr("Music from your own games"), style = MaterialTheme.typography.titleLarge, fontWeight = FontWeight.Bold)
            Text(tr("Retro Tracks finds the music inside your games. Nothing in them is changed."))
            if (readable > 0) Button(look, Modifier.startHere(true).focusRing(RoundedCornerShape(24.dp)), enabled = !looking) {
                Text(if (looking) tr("Looking…") else trPlural(readable, "Look through {1} game", "Look through {1} games", readable))
            }
            else if (shell.library.reading.collectAsState().value) Text(tr("Reading your folders…"))
            else {
                Text(tr("No games were recognised in your folders. Each folder's name should say which console it is for, or you say it yourself:"))
                androidx.compose.material3.OutlinedButton({ shell.open(Screen.Folders) }, Modifier.startHere(true).focusRing(RoundedCornerShape(24.dp))) { Text(tr("Game folders")) }
            }
            Text(tr("Some games hold no music that can be read yet. A soundtrack of your own can go in the Soundtracks folder."),
                style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
        else -> Column(Modifier.fillMaxSize()) {
            ticked?.let { t -> TickBar(t.size, all, actions + (if (chosen.size == 1) listOf("⋯" to { menu = chosen.first(); ticked = null }) else emptyList()), onDone = { ticked = null }) }
            Box(Modifier.weight(1f).fillMaxWidth()) {
            val line = lookShape()
            LazyVerticalGrid(gameCells(), Modifier.fillMaxSize().onPreviewKeyEvent { e ->
                // X exports the ticked games (unticked, X shuffles: the page's own).
                if (ticked == null || e.nativeKeyEvent.keyCode != AKey.KEYCODE_BUTTON_X) return@onPreviewKeyEvent false
                if (e.type == KeyEventType.KeyUp) withChosen { exportGames(c, it) }
                true
            }, state = grid,
            contentPadding = PaddingValues(start = 12.dp, end = 16.dp, top = 10.dp, bottom = 16.dp),
            horizontalArrangement = Arrangement.spacedBy(if (Look.columns > 3) 6.dp else 10.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
            itemsIndexed(albums, key = { _, a -> a.id }) { at, a ->
                val shape = lookShape()
                Column(Modifier.startHere(lastWithout == null && (if (last != null) last == a.id else a.id == albums.first().id))
                    .focusRequester(remember(a.id) { spots.getOrPut(a.id) { FocusRequester() } })
                    .downToLast(grid, scope, at, albums.size) { spots[albums.last().id] }
                    .focusRing(shape).onFocusChanged { if (it.isFocused) { last = a.id; lastWithout = null } }.clip(shape)
                    .combinedClickable(onLongClick = { last = a.id; tick(a) }) { last = a.id; if (ticked != null) tick(a) else shell.open(Screen.Soundtrack(albumId = a.id)) }.padding(4.dp)) {
                    Box {
                        SoundtrackCover(a, Modifier.fillMaxWidth().aspectRatio(1f).then(if (a.hidden) Modifier.alpha(0.45f) else Modifier))
                        ticked?.let { t ->
                            Box(Modifier.align(Alignment.TopEnd).padding(6.dp).size(26.dp).clip(CircleShape).background(Color.Black.copy(alpha = 0.55f)), contentAlignment = Alignment.Center) {
                                if (a.id in t) Icon(Icons.Filled.CheckCircle, tr("Selected"), Modifier.size(26.dp), tint = MaterialTheme.colorScheme.primary)
                            }
                        }
                    }
                    Text(cased(a.title), Modifier.padding(top = 4.dp), style = if (Look.columns > 3) MaterialTheme.typography.labelMedium else MaterialTheme.typography.bodyMedium, fontWeight = FontWeight.SemiBold, maxLines = 2,
                        overflow = TextOverflow.Ellipsis)
                    Text(cased(consoleName(shell, a.system)), style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1,
                        overflow = TextOverflow.Ellipsis)
                    Text(cased(if (a.music > 0) songsText(a.music) + "  ·  " + lengthText(a.seconds) else if (a.jingles > 0) jinglesText(a.jingles) else trPlural(a.sounds, "{1} sound", "{1} sounds", a.sounds)),
                        style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
                }
            }
            if (without.isNotEmpty()) {
                item(key = "without", span = { GridItemSpan(maxLineSpan) }) {
                    Row(Modifier.fillMaxWidth().padding(top = 10.dp).startHere(albums.isEmpty() && lastWithout == null).focusRing(line, zoom = false).clip(line)
                        .background(MaterialTheme.colorScheme.surfaceContainerHigh.copy(alpha = 0.7f)).clickable { showWithout = !showWithout }
                        .padding(horizontal = 12.dp, vertical = 10.dp), verticalAlignment = Alignment.CenterVertically) {
                        Column(Modifier.weight(1f)) {
                            Text(cased(tr("Games without music") + "  ·  " + without.size), style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.Bold)
                            Text(cased(tr("Open one to see why, or to rescan it")), style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant)
                        }
                        Text(if (showWithout) "▾" else "▸", style = MaterialTheme.typography.titleLarge, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                }
                if (showWithout) items(without, key = { "w${it.first.id}" }, span = { GridItemSpan(maxLineSpan) }) { (g, why) ->
                    Row(Modifier.fillMaxWidth().startHere(lastWithout == g.id).focusRing(line, zoom = false)
                        .onFocusChanged { if (it.isFocused) lastWithout = g.id }.clip(line)
                        .clickable { lastWithout = g.id; shell.open(Screen.Soundtrack(gameId = g.id)) }.padding(horizontal = 12.dp, vertical = 8.dp),
                        verticalAlignment = Alignment.CenterVertically) {
                        Column(Modifier.weight(1f)) {
                            Text(g.displayTitle, style = MaterialTheme.typography.bodyLarge, fontWeight = FontWeight.SemiBold, maxLines = 1, overflow = TextOverflow.Ellipsis)
                            Text(why, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1,
                                overflow = TextOverflow.Ellipsis)
                        }
                        Text("›", style = MaterialTheme.typography.labelLarge, color = MaterialTheme.colorScheme.primary)
                    }
                }
            }
            }
            ListBar(grid)
            }
        }
    }
}

// ---- one game's soundtrack ------------------------------------------------------------------------------------------

/**
 * A game's soundtrack ([gameId]) or one soundtrack ([albumId]): its music, its jingles and its sounds on tabs (LB / RB), Play,
 * Shuffle and Export.
 */
@Composable
fun SoundtrackScreen(shell: Shell, gameId: Long?, albumId: Long?) {
    val c = shell.activity
    val db = remember { Soundtracks.db(c) }
    val v by Soundtracks.version.collectAsState()
    val scope = rememberCoroutineScope()
    var picked by rememberSaveable { mutableStateOf(albumId) }
    var tab by rememberSaveable { mutableIntStateOf(MUSIC) }
    var lookPart by remember { mutableFloatStateOf(-1f) }
    var removing by remember { mutableStateOf(false) }
    // The game and every soundtrack known for it: the music in the game itself first.
    val found by produceState<Pair<Game?, List<Soundtrack>>?>(null, v, gameId, albumId) {
        value = withContext(Dispatchers.IO) {
            // (A hack or another region of a game is shown on that game's page.)
            fun shown(a: Soundtrack?): Soundtrack? = a?.lead?.takeIf { it != 0L }?.let { db.album(it) } ?: a
            val asked = gameId?.let { shell.db.game(it) }
            val first = shown(albumId?.let { db.album(it) } ?: asked?.let { Soundtracks.ofGame(c, it) })
            val game = first?.game?.ifEmpty { null }?.let { shell.db.gameByPath(it) } ?: asked
            if (game != null) Soundtracks.ofGame(c, game)
            // A fetched soundtrack whose files are gone (deleted by hand, or a download cut short) is dropped.
            game to (if (game != null) db.albumsOf(game.path) else listOfNotNull(first)).filter { a -> a.own || File(a.path).exists() ||
                // (Only when its folder is there to look in: on a card that is out nothing is deleted.)
                (File(a.path).parentFile?.let { it.isDirectory && Soundtracks.mayRead(c, it) } == true && a.state != 0).let { gone -> if (gone) db.remove(a.id); false } }
        }
    }
    val game = found?.first
    val all = found?.second.orEmpty()
    val album = all.firstOrNull { it.id == picked } ?: all.firstOrNull { it.tunes > 0 } ?: all.firstOrNull { it.sounds > 0 } ?: all.firstOrNull()
    // The other copies of the game (regions, revisions, hacks): what each has that was not there before comes after its own.
    val copies by produceState<List<Soundtrack>>(emptyList(), album?.id, v) { value = album?.let { a -> withContext(Dispatchers.IO) { db.group(a.id) } }.orEmpty() }
    val songs by produceState<List<Song>?>(null, album?.id, copies, v) {
        value = album?.let { a -> withContext(Dispatchers.IO) { byGame(db.songs(a.id)) + copies.filter { it.id != a.id }.flatMap { byGame(db.ownSongs(it.id)) } } }
    }
    LaunchedEffect(v) { SoundGroups.refresh(c) }
    // Not looked at yet: looked through now.
    LaunchedEffect(album?.id, album?.state) {
        val a = album ?: return@LaunchedEffect
        if (a.state != 0 || Soundtracks.running) return@LaunchedEffect
        lookPart = 0f
        withContext(Dispatchers.IO) { runCatching { Soundtracks.look(c, a) { p -> lookPart = p; isActive } } }
        lookPart = -1f
        Soundtracks.changed()
    }
    val title = game?.displayTitle ?: album?.title ?: tr("Soundtrack")
    // Is the game's own file there, and how much of it is kept to play without it (0: nothing)?
    // (Some songs can be kept on their own: with the game gone only those are shown.)
    val place by produceState(Triple(true, 0L, emptySet<String>()), album?.id, v) {
        value = album?.let { a -> withContext(Dispatchers.IO) {
            val bytes = if (a.own) SoundKeep.bytes(c, a) else 0L
            Triple(!SoundKeep.alone(a) && File(a.path).exists(), bytes, if (bytes > 0) SoundKeep.keptSongs(c, a) else emptySet())
        } } ?: Triple(true, 0L, emptySet())
    }
    val (there, kept, keptSongs) = place
    val partly = kept > 0 && album != null && songs.orEmpty().any { (it.music || it.cut) && SoundKeep.key(it) !in keptSongs }
    var dropping by remember { mutableStateOf(false) }
    // A picture of the user's own for the game, or the collection's again.
    var picturing by remember { mutableStateOf(false) }
    val pickPicture = rememberLauncherForActivityResult(ActivityResultContracts.GetContent()) { uri ->
        val a = album
        if (uri != null && a != null) scope.launch {
            val ok = withContext(Dispatchers.IO) { BoxArt.setOwn(c, a.system, a.game.ifEmpty { a.path }, uri) }
            if (!ok) toast(c, tr("That isn't a picture"))
        }
    }
    if (picturing && album != null) ChoiceDialog(tr("Select box art"), listOf(
        tr("Choose a picture") to { pickPicture.launch("image/*") },
        tr("Use the box art again") to { scope.launch(Dispatchers.IO) { BoxArt.setOwn(c, album.system, album.game.ifEmpty { album.path }, null) }; Unit },
    )) { picturing = false }
    val showHidden = SoundtrackPages.showHidden
    val playable = songs.orEmpty().filter { there || it.album != album?.id || keptSongs.isEmpty() || SoundKeep.key(it) in keptSongs }
    val music = playable.filter { it.kind == MUSIC && (showHidden || !it.hidden) }
    val jingles = playable.filter { it.kind == JINGLE && (showHidden || !it.hidden) }
    val noises = playable.filter { it.kind == SOUND && (showHidden || !it.hidden) }
    val tabs = listOfNotNull(MUSIC, JINGLE.takeIf { jingles.isNotEmpty() }, SOUND)
    val shown = if (tab in tabs) tab else MUSIC
    // What Play and Shuffle are for: the jingles on their tab, or when there is nothing else.
    val toPlay = if (shown == JINGLE || music.isEmpty()) jingles else music
    var unnaming by remember { mutableStateOf(false) }
    // Songs found by their sound alone don't say how fast they run.
    var speeding by remember { mutableStateOf(false) }
    val guessed = remember(songs) { songs.orEmpty().firstNotNullOfOrNull { Soundtracks.guessedSpeed(it) } ?: 0 }
    fun lookAgain() {
        val a = album ?: return
        if (Soundtracks.running) { toast(c, tr("Wait until the other work is done.")); return }
        scope.launch {
            lookPart = 0f
            withContext(Dispatchers.IO) { runCatching { Soundtracks.look(c, a, fresh = true) { p -> lookPart = p; isActive } } }
            lookPart = -1f
            Soundtracks.changed()
        }
    }
    val padMode = LocalPadMode.current
    ScreenMenu(shell, title) {
        buildList {
            if (padMode) add(NavItem("Search", icon = Icons.Outlined.Search, action = { shell.open(Screen.SoundtrackSearch) }))
            addAll(stopRows(scan = true))
            add(NavItem("Show hidden tracks", checked = showHidden, action = { SoundtrackPages.showHidden = !showHidden }))
            if (album != null && songs.orEmpty().any { it.named }) add(NavItem("Go back to the names found", action = { unnaming = true }))
            val long = songs.orEmpty().filter { Splits.worth(it) && !it.hidden }
            if (long.isNotEmpty()) add(NavItem("Cut long tracks into their songs", action = {
                if (Splits.start(c, long) == 0) toast(c, tr("Wait until the other work is done."))
            }))
            val cut = songs.orEmpty().filter { it.cut }
            if (cut.isNotEmpty()) add(NavItem("Join cut tracks again", action = {
                kotlin.concurrent.thread {
                    cut.distinctBy { Triple(it.part, it.file, it.sub) }.forEach { runCatching { Soundtracks.db(c).join(it) } }
                    Soundtracks.changed(); SoundtrackPlayer.reread()
                }
            }))
            if (guessed > 0 && there) add(NavItem("Songs too fast or too slow?", action = { speeding = true }))
            if (album != null && album.tunes > 0 && (there || kept > 0)) add(NavItem("Export", action = { Export.albums(listOf(album)) }))
            if (album != null && album.own && there && kept > 0) add(NavItem(tr("Remove the kept music") + "  ·  " + bytesText(kept), action = { dropping = true }))
            if (album != null && there) add(NavItem("Rescan game", action = { lookAgain() }))
            if (album != null && (!album.own || !there)) add(NavItem("Remove this soundtrack", action = { removing = true }))
            if (album != null) add(NavItem("Select box art", action = { picturing = true }))
            if (game != null && Scraper.available && Scraper.covers(game.system)) add(NavItem("Scrape this game", action = {
                if (!Scraper.start(c, listOf(game), Soundtracks.prefs(c).getBoolean("scrape_videos", false), again = true)) toast(c, tr("Wait until the other work is done."))
            }))
            add(NavItem("Settings", icon = Icons.Outlined.Settings, action = { shell.open(Screen.SoundtrackSettings) }))
        }
    }
    SoundPage {
        Column(Modifier.fillMaxSize().swallowX().onPreviewKeyEvent { e ->
            val code = e.nativeKeyEvent.keyCode
            if (code != AKey.KEYCODE_BUTTON_L1 && code != AKey.KEYCODE_BUTTON_R1 && code != AKey.KEYCODE_BUTTON_Y) return@onPreviewKeyEvent false
            if (e.type == KeyEventType.KeyUp) {
                if (code == AKey.KEYCODE_BUTTON_Y) { if (SoundtrackPlayer.now != null) shell.open(Screen.NowPlaying) }
                else tab = tabs[(tabs.indexOf(shown) + (if (code == AKey.KEYCODE_BUTTON_L1) tabs.size - 1 else 1)) % tabs.size]
            }
            true
        }) {
            TopBar(title, shell::back) {
                val playable = toPlay.filter { !it.hidden }
                if (playable.size > 1) BarIcon(SongIcons.Shuffle, tr("Shuffle")) { SoundtrackPlayer.play(c, playable, 0, title, mix = true) }
                BarIcon(Icons.Outlined.Search, tr("Search")) { shell.open(Screen.SoundtrackSearch) }
            }
            SoundtrackJobs()
            val lacks = remember(album?.system, shell.resumeTick) { album?.takeIf { it.own }?.let { Soundtracks.lacks(c, it.system, toPlay.firstOrNull()?.file) } }
            val header: @Composable () -> Unit = {
                Column(Modifier.padding(bottom = 6.dp)) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        if (album != null) SoundtrackCover(album, Modifier.size(112.dp))
                        Column(Modifier.weight(1f).padding(start = 14.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                            Text(cased(title), style = MaterialTheme.typography.titleLarge, fontWeight = FontWeight.Bold, maxLines = 2, overflow = TextOverflow.Ellipsis)
                            Text(cased(listOfNotNull(consoleName(shell, album?.system ?: game?.system ?: "").ifEmpty { null },
                                if (music.isNotEmpty()) songsText(music.size) + ", " + lengthText(music.sumOf { it.seconds }) else null,
                                if (jingles.isNotEmpty()) jinglesText(jingles.size) else null,
                                if (noises.isNotEmpty()) trPlural(noises.size, "{1} sound", "{1} sounds", noises.size) else null).joinToString("  ·  ")),
                                style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                            PlayButtons(shell, toPlay, title, start = true) {
                                // Export: the whole soundtrack (sound files, MP3, FLAC, kept in Retro Tracks).
                                if (toPlay.isNotEmpty()) RoundButton(SongIcons.Export, tr("Export"), ROUND, outlined = true, color = ButtonColor.OTHER) { album?.let { Export.albums(listOf(it)) } ?: saveSongs(c, music + jingles) }
                            }
                        }
                    }
                    PartTabs(listOfNotNull(Part(tr("Music"), music.size, shown == MUSIC) { tab = MUSIC },
                        if (jingles.isNotEmpty()) Part(tr("Jingles"), jingles.size, shown == JINGLE) { tab = JINGLE } else null,
                        Part(tr("Sounds"), noises.size, shown == SOUND) { tab = SOUND }), Modifier.padding(top = 12.dp, bottom = 2.dp))
                    // Where the songs come from, when there is more than one soundtrack for the game.
                    if (all.size > 1) Row(Modifier.horizontalScroll(rememberScrollState()).padding(top = 4.dp), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        for (a in all) TabChip(if (a.own) tr("From the game") else a.credit.ifEmpty { File(a.path).name }, a.id == album?.id) { picked = a.id }
                    }
                    if (lookPart >= 0f) {
                        Text(tr("Looking for music in this game…"), Modifier.padding(top = 10.dp), style = MaterialTheme.typography.bodySmall)
                        LinearProgressIndicator({ lookPart }, Modifier.fillMaxWidth().padding(top = 4.dp))
                    } else if (album != null && album.state >= 2 && songs?.isEmpty() == true) {
                        Text(Soundtracks.whyText(album),
                            Modifier.padding(top = 10.dp), color = MaterialTheme.colorScheme.onSurfaceVariant)
                    } else if (lacks != null && songs?.isNotEmpty() == true) {
                        Text(lacks, Modifier.padding(top = 6.dp), style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.error)
                    } else if (album != null && album.own && (kept > 0 || !there))
                        Text(if (kept > 0) (if (!there) tr("The game isn't here any more. Its music was kept ({1}).", bytesText(kept))
                                else if (partly) trPlural(keptSongs.size, "{1} song kept ({2}): plays without the " +
                                    "game.", "{1}" +
                                    " songs kept ({2}): they play without the game.", keptSongs.size, bytesText(kept))
                                else tr("Its music is kept ({1}): it still plays when the game is deleted.", bytesText(kept)))
                            else tr("The game's file isn't there any more, so its songs can't be played."), Modifier.padding(top = 6.dp), style = MaterialTheme.typography.labelSmall,
                            color = if (kept > 0) MaterialTheme.colorScheme.onSurfaceVariant else MaterialTheme.colorScheme.error)
                    else if (album != null && !album.own && album.credit.isNotEmpty())
                        Text(tr("From {1}", album.credit), Modifier.padding(top = 6.dp), style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant)
                    else if (album == null && found != null)
                        Text(tr("This console's music can't be read yet. Put your own music in the Soundtracks folder."),
                            Modifier.padding(top = 10.dp), color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
            }
            if (found == null) Text(tr("Looking…"), Modifier.padding(20.dp))
            else SongListBody(shell, when (shown) { SOUND -> noises; JINGLE -> jingles; else -> music }, title, Modifier.weight(1f).fillMaxWidth(),
                empty = when {
                    songs == null || lookPart >= 0f || album?.state == 0 || (album != null && album.state >= 2) -> null
                    shown == SOUND -> tr("No sounds here.")
                    else -> tr("No music here. A short song may be under Jingles or Sounds.")
                }, sectionOf = remember(copies, songs) { val games = songs.orEmpty().any { it.sect.isNotEmpty() }; { s: Song ->
                    if (s.sect.isNotEmpty()) s.sect
                    // (The songs of the disc itself, beside the games on it.)
                    else if (games && copies.size < 2 && s.part.isEmpty()) title
                    else if (s.part.isNotEmpty() && (copies.size < 2 || s.album == album?.id)) discName(s.part)
                    else copies.firstOrNull { it.id == s.album }?.let { a -> discName(File(a.path).name) }.orEmpty()
                } }, header = header)
            MiniPlayer(shell)
        }
    }
    if (speeding && album != null) {
        val chosen = Soundtracks.speedOf(c, album.id)
        fun hz(r: Int) = "${r / 1000}" + (if (r % 1000 == 0) "" else ".${((r % 1000) / 10).toString().padStart(2, '0')}".trimEnd('0')) + " kHz"
        ChoiceDialog(tr("How fast the songs run"), Soundtracks.SPEEDS.map { r ->
            val now = r == (if (chosen > 0) chosen else guessed)
            (hz(r) + (if (r < guessed) "  ·  " + tr("slower") else if (r > guessed) "  ·  " + tr("faster") else "  ·  " + tr("as found")) + (if (now) "  ✓" else "")) to {
                scope.launch {
                    withContext(Dispatchers.IO) { Soundtracks.setSpeed(c, album.id, if (r == guessed) 0 else r) }
                    // What is playing from here starts again at its new speed.
                    if (SoundtrackPlayer.now?.song?.album == album.id) SoundtrackPlayer.jump(SoundtrackPlayer.at)
                }
                Unit
            }
        }) { speeding = false }
    }
    if (unnaming && album != null) ConfirmDialog(tr("Go back to the names found?"),
        tr("Your own names go; the first ones come back."),
        tr("Go back"), tr("Cancel"), onYes = {
            unnaming = false
            scope.launch {
                withContext(Dispatchers.IO) { val db = Soundtracks.db(c); songs.orEmpty().filter { it.named }.forEach { db.rename(it.id, null) } }
                Soundtracks.changed(); SoundtrackPlayer.reread()
            }
        }, onNo = { unnaming = false })
    if (removing && album != null) ConfirmDialog(tr("Remove this soundtrack?"),
        tr("“{1}” goes from Soundtracks, with its favourites and its places in playlists.", if (album.own) album.title else album.credit.ifEmpty { File(album.path).name }) + " " +
            (if (album.own) (if (kept > 0) tr("Its kept music goes to the recycle bin.") else "") else if (File(album.path).startsWith(Soundtracks.folder(c))) tr("Its files go to the recycle bin.") else tr("Its music files stay where they are.")),
        tr("Remove"), tr("Cancel"), onYes = {
            removing = false
            scope.launch {
                val stuck = withContext(Dispatchers.IO) { recycleMusic(c, listOfNotNull(SoundData.of(c, album))).also { if (it.isEmpty()) db.remove(album.id) } }
                if (stuck.isNotEmpty()) { toast(c, tr("Its files could not be moved to the recycle bin")); return@launch }
                picked = null; Soundtracks.changed()
                // (With its only soundtrack gone, a game that isn't in the library has no page any more.)
                if (game == null) shell.back()
            }
        }, onNo = { removing = false })
    if (dropping && album != null) ConfirmDialog(tr("Remove the kept music?"),
        tr("{1} go to the recycle bin. The songs still play from the game.", bytesText(kept)),
        tr("Remove"), tr("Cancel"), onYes = {
            dropping = false
            scope.launch {
                val stuck = withContext(Dispatchers.IO) { recycleMusic(c, listOfNotNull(SoundData.of(c, album))) }
                if (stuck.isNotEmpty()) toast(c, tr("Its files could not be moved to the recycle bin"))
                SoundtrackArt.forget(); Soundtracks.changed()
            }
        }, onNo = { dropping = false })
}

/** The songs of a disc with several games on it, those of one game together (in the order the games come), as each game gets one heading. */
private fun byGame(songs: List<Song>): List<Song> = if (songs.all { it.sect.isEmpty() }) songs else songs.groupBy { it.sect }.values.flatten()

/** What a disc or another copy of a game is called over its songs: "Disc 2", else its file's name. */
private fun discName(file: String): String {
    val name = File(file).nameWithoutExtension
    return Regex("""\((?:Disc|Disk|CD) ?([0-9A-Z]{1,2})\)""", RegexOption.IGNORE_CASE).find(name)?.let { tr("Disc {1}", it.groupValues[1]) } ?: name
}

// ---- a playlist -----------------------------------------------------------------------------------------------------

/** A playlist ([SoundtrackPages.FAVOURITES]: the favourites): the last song added first, or by name, or by game (Start → Sort). */
@Composable
fun SongListScreen(shell: Shell, id: Long) {
    val c = shell.activity
    val db = remember { Soundtracks.db(c) }
    val v by Soundtracks.version.collectAsState()
    val scope = rememberCoroutineScope()
    val fav = id == SoundtrackPages.FAVOURITES
    val prefs = remember { Soundtracks.prefs(c) }
    var sort by remember { mutableIntStateOf(prefs.getInt("list_sort", SORT_NEW)) }
    var renaming by remember { mutableStateOf(false) }
    var deleting by remember { mutableStateOf(false) }
    val list by produceState<SongList?>(null, v, id) { value = if (fav) null else withContext(Dispatchers.IO) { db.lists().firstOrNull { it.id == id } } }
    val songs by produceState<List<Song>?>(null, v, id, sort) { value = withContext(Dispatchers.IO) { if (fav) db.favorites(sort) else db.listSongs(id, sort) } }
    val name = if (fav) tr("Favourites") else list?.name ?: tr("Playlist")
    val showHidden = SoundtrackPages.showHidden
    val shown = songs.orEmpty().filter { showHidden || !it.hidden }
    val music = shown.filter { it.music && !it.hidden }
    val padMode = LocalPadMode.current
    ScreenMenu(shell, name) {
        buildList {
            if (padMode) add(NavItem("Search", icon = Icons.Outlined.Search, action = { shell.open(Screen.SoundtrackSearch) }))
            add(navChoice("Sort", listOf(SORT_NEW, SORT_NAME, SORT_GAME, SORT_PLAYED), sort, { sortName(it, tr("Last added first")) }) { sort = it; prefs.edit().putInt("list_sort", it).apply() })
            add(NavItem("Show hidden tracks", checked = showHidden, action = { SoundtrackPages.showHidden = !showHidden }))
            if (!fav) add(NavItem("Rename the playlist", action = { renaming = true }))
            if (music.isNotEmpty()) add(NavItem("Export its music", action = { saveSongs(c, music) }))
            if (!fav) add(NavItem("Delete the playlist", action = { deleting = true }))
        }
    }
    SoundPage {
        Column(Modifier.fillMaxSize().swallowX().onPreviewKeyEvent { e ->
            if (e.nativeKeyEvent.keyCode != AKey.KEYCODE_BUTTON_Y) return@onPreviewKeyEvent false
            if (e.type == KeyEventType.KeyUp && SoundtrackPlayer.now != null) shell.open(Screen.NowPlaying)
            true
        }) {
            TopBar(name, shell::back) {
                if (music.size > 1) BarIcon(SongIcons.Shuffle, tr("Shuffle")) { SoundtrackPlayer.play(c, music, 0, name, mix = true) }
                BarIcon(Icons.Outlined.Search, tr("Search")) { shell.open(Screen.SoundtrackSearch) }
            }
            SoundtrackJobs()
            if (songs == null) Text(tr("Looking…"), Modifier.padding(20.dp))
            else SongListBody(shell, songs.orEmpty(), name, Modifier.weight(1f).fillMaxWidth(), showGame = true, showPlays = sort == SORT_PLAYED, playlist = id.takeIf { !fav },
                empty = if (fav) tr("No favourites yet. Press X on a song, or tap its heart.")
                    else tr("Empty. A song's menu (Select, or ⋮) → Add to a playlist.")) {
                Column(Modifier.padding(vertical = 8.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text(songsText(shown.size) + (if (music.isNotEmpty()) "  ·  " + lengthText(music.sumOf { it.seconds }) else "") + "  ·  " + sortName(sort, tr("Last added first")),
                        style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    PlayButtons(shell, music, name, start = true)
                }
            }
            MiniPlayer(shell)
        }
    }
    if (renaming) NameDialog(tr("Rename the playlist"), name, onDone = { n ->
        renaming = false
        if (n.isNotBlank()) scope.launch { withContext(Dispatchers.IO) { db.renameList(id, n) }; Soundtracks.changed() }
    }, onCancel = { renaming = false })
    if (deleting) ConfirmDialog(tr("Delete “{1}”?", name), tr("Only the playlist goes; its songs stay in Soundtracks."), tr("Delete"), tr("Cancel"), onYes = {
        deleting = false
        scope.launch { withContext(Dispatchers.IO) { db.deleteList(id); runCatching { SoundTracker.deleted(shell.activity, name) } }; Soundtracks.changed(); shell.back() }
    }, onNo = { deleting = false })
}
