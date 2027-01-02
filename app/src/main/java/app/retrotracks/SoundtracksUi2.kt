package app.retrotracks

import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Favorite
import androidx.compose.material.icons.filled.FavoriteBorder
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material3.Button
import androidx.compose.material3.Checkbox
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.focusProperties
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalFontFamilyResolver
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import coil.imageLoader
import coil.request.ImageRequest
import androidx.lifecycle.repeatOnLifecycle
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import android.view.KeyEvent as AKey
import java.io.File

// ---- Now playing ----------------------------------------------------------------------------------------------------

/** A few bars that move with the music. */
@Composable
private fun LevelBars(modifier: Modifier, colour: Color) {
    var level by remember { mutableFloatStateOf(0f) }
    val playing = SoundtrackPlayer.playing
    val owner = androidx.lifecycle.compose.LocalLifecycleOwner.current
    LaunchedEffect(playing, owner) {
        if (!playing) { level = 0f; return@LaunchedEffect }
        // (Only while they are seen: with the screen off this woke the phone sixteen times a second.)
        owner.lifecycle.repeatOnLifecycle(androidx.lifecycle.Lifecycle.State.STARTED) { while (isActive) { delay(60); level = SoundtrackPlayer.level } }
    }
    val parts = remember { floatArrayOf(0.55f, 0.9f, 1f, 0.75f, 0.45f) }
    Canvas(modifier) {
        val w = size.width / (parts.size * 2 - 1)
        parts.forEachIndexed { i, p ->
            val h = (size.height * (0.12f + 0.88f * (level * 1.5f).coerceAtMost(1f) * p)).coerceAtMost(size.height)
            drawRoundRect(colour, Offset(i * 2 * w, size.height - h), Size(w, h), CornerRadius(w / 2))
        }
    }
}

@Composable
internal fun RoundButton(icon: ImageVector, label: String, size: Dp, modifier: Modifier = Modifier, on: Boolean = false, filled: Boolean = false,
                         outlined: Boolean = false, enabled: Boolean = true, /** Its colour in a look that has a controller's (while it is [on], for those that switch). */ color: ButtonColor? = null, run: () -> Unit) {
    val scheme = MaterialTheme.colorScheme
    val own = buttonColor(color)?.takeIf { filled || outlined || on }
    val faint = if (enabled) 1f else 0.38f
    // (A filled button is the ring's own colour: its highlight is drawn in the text colour instead, or it could not be seen.)
    var focused by remember { mutableStateOf(false) }
    val ring = (filled || own != null) && focused
    Box(modifier.size(size).onFocusChanged { focused = it.isFocused }.focusRing(CircleShape).clip(CircleShape)
        .background(if (own != null) own.copy(alpha = if (enabled) 1f else 0.38f) else if (filled) scheme.primary else if (on) scheme.primary.copy(alpha = 0.22f) else Color.Transparent)
        .border(if (ring) 5.dp else if (outlined && own == null) 1.dp else 0.dp, if (ring) own?.let { Color(contrast(it.toArgb())) } ?: scheme.onSurface else if (outlined) scheme.outline.copy(alpha = faint) else Color.Transparent, CircleShape)
        .clickable(enabled, role = Role.Button, onClick = run),
        contentAlignment = Alignment.Center) {
        Icon(icon, label, Modifier.size(size * 0.55f), tint = (if (own != null) Color(contrast(own.toArgb())) else if (filled) scheme.onPrimary else if (on || outlined) scheme.primary else LocalContentColor.current).copy(alpha = faint))
    }
}

/**
 * Now playing: the box art, the song, where it is in it, and the buttons: shuffle, previous, play / pause, next,
 * repeat, favourite; then what plays next. With a controller: LB / RB previous / next, LT / RT back / on 10 seconds,
 * X favourite, Y shuffle, Select repeat.
 */
@Composable
fun NowPlayingScreen(shell: Shell) {
    val c = shell.activity
    val db = remember { Soundtracks.db(c) }
    val scope = rememberCoroutineScope()
    LaunchedEffect(Unit) { SoundtrackPlayer.restore(c) }
    val now = SoundtrackPlayer.now
    if (now == null) {
        Column(Modifier.fillMaxSize()) {
            TopBar(tr("Now playing"), shell::back)
            Text(tr("Nothing is playing. Pick a song in Soundtracks."), Modifier.padding(20.dp))
        }
        return
    }
    val pos = rememberSongPosition()
    // While the song's bar can be dragged, all of the song is made ready for it.
    DisposableEffect(Unit) {
        runCatching { app.retrotracks.music.MusicNative.bar(true) }
        onDispose { runCatching { app.retrotracks.music.MusicNative.bar(false) } }
    }
    val length = now.song.seconds.coerceAtLeast(1.0)
    var dragging by remember { mutableStateOf<Float?>(null) }
    val ids = SoundtrackPlayer.queue
    // Each song with its place in the queue: some may be gone from the library since. Of a very long queue only what is near.
    val near = if (ids.size <= 2000) 0 else SoundtrackPlayer.at / 500
    val first = if (ids.size <= 2000) 0 else (near * 500 - 200).coerceAtLeast(0)
    val queue by produceState(emptyList<Pair<Int, Song>>(), ids, near) {
        value = withContext(Dispatchers.IO) {
            val part = if (ids.size <= 2000) ids else ids.subList(first, (first + 1400).coerceAtMost(ids.size))
            val songs = db.songs(part.distinct()).associateBy { it.id }
            part.mapIndexedNotNull { i, id -> songs[id]?.let { first + i to it } }
        }
    }
    val games by produceState(emptyMap<Long, String>(), queue) {
        value = withContext(Dispatchers.IO) { queue.map { it.second.album }.distinct().mapNotNull { id -> db.album(id)?.let { id to it.title } }.toMap() }
    }
    var listing by remember { mutableStateOf(false) }
    var naming by remember { mutableStateOf(false) }
    val playFocus = remember { FocusRequester() }
    fun favourite() { scope.launch { withContext(Dispatchers.IO) { db.setFavorite(now.song.id, !now.song.favorite) }; Soundtracks.changed(); SoundtrackPlayer.reread() } }
    DisposableEffect(Unit) {
        val h: () -> Unit = { SoundtrackPlayer.nextRepeat(c) }
        PadSelect.handler = h
        onDispose { if (PadSelect.handler === h) PadSelect.handler = null }
    }
    ScreenMenu(shell, tr("Now playing")) {
        PictureControl.menu() + listOf(
            // (Shuffle, repeat and favourite are buttons on the page; the game's name under the song opens its soundtrack.)
            NavItem("Add to a playlist", action = { listing = true }),
            NavItem("Export", action = { saveSongs(c, listOf(now.song)) }),
        ) + listOfNotNull(
            // (Only once it is over: moved at once, the song would be taken from under the listener.)
            when {
                now.song.id in SoundtrackPlayer.leaving -> NavItem("Don't move to Sounds", action = { SoundtrackPlayer.toSounds(c, now.song, false); toast(c, tr("It stays")) })
                now.song.kind == SOUND -> null
                else -> NavItem("Move to Sounds", action = { SoundtrackPlayer.toSounds(c, now.song, true); toast(c, tr("Goes to Sounds when it's over")) })
            },
            NavItem("Stop and close the player", action = { SoundtrackPlayer.close(); shell.back() }),
            NavItem("Visualizer settings", action = { shell.open(Screen.Visualizers) }),
        )
    }
    // The songs before and after this one are made ready while it plays: their console's look and their box art.
    val fonts = LocalFontFamilyResolver.current
    LaunchedEffect(now.song.id, queue) {
        delay(300)
        withContext(Dispatchers.Default) {
            val i = queue.indexOfFirst { it.first == SoundtrackPlayer.at }
            for (s in listOfNotNull(queue.getOrNull(i + 1), queue.getOrNull(i - 1)).map { it.second }) runCatching {
                val a = if (s.album == now.album.id) return@runCatching else db.album(s.album) ?: return@runCatching
                SoundLook.of(a.system)?.let { ReadyLooks.ready(it, fonts) }
                SoundtrackArt.file(c, a)?.let { c.imageLoader.enqueue(ImageRequest.Builder(c).data(it).size(1080).build()) }
            }
        }
    }
    // Every part has a place of its own size here, in every console's look: letters that would need more are made smaller, so
    // the picture, the bar and the buttons never move from one song to the next.
    val buttons: @Composable () -> Unit = {
        Column(Modifier.fillMaxWidth(), horizontalAlignment = Alignment.CenterHorizontally) {
            FitText(cased(now.song.title), 34.dp, MaterialTheme.typography.titleLarge.copy(fontWeight = FontWeight.Bold))
            // The game's name is a link to its soundtrack: heard one song while shuffling, want the rest.
            BoxWithConstraints(Modifier.fillMaxWidth().height(30.dp), contentAlignment = Alignment.Center) {
                val half = maxWidth * 0.45f
                Row(verticalAlignment = Alignment.CenterVertically) {
                    val link = RoundedCornerShape(8.dp)
                    FitText(cased(now.album.title), 30.dp, MaterialTheme.typography.bodyMedium.copy(fontWeight = FontWeight.SemiBold),
                        Modifier.weight(1f, fill = false).focusRing(link, zoom = false).clip(link)
                            .clickable(onClickLabel = tr("Open its soundtrack")) { shell.open(Screen.Soundtrack(albumId = now.album.id)) }.padding(horizontal = 8.dp),
                        color = MaterialTheme.colorScheme.primary, least = 0.75f)
                    consoleName(shell, now.album.system).ifEmpty { null }?.let {
                        FitText(cased("·  $it"), 30.dp, MaterialTheme.typography.bodyMedium, Modifier.widthIn(max = half), color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                }
            }
            Slider(value = dragging ?: (pos / length).toFloat().coerceIn(0f, 1f), onValueChange = { dragging = it },
                onValueChangeFinished = { dragging?.let { SoundtrackPlayer.seek(it * length) }; dragging = null },
                modifier = Modifier.fillMaxWidth().height(30.dp).focusProperties { canFocus = false },
                // (In a console's look the rest of the bar had the colour of what was played.)
                colors = SliderDefaults.colors(inactiveTrackColor = MaterialTheme.colorScheme.primary.copy(alpha = 0.28f)))
            val times = withinHeight(MaterialTheme.typography.labelSmall, 18.dp)
            Row(Modifier.fillMaxWidth().height(18.dp), verticalAlignment = Alignment.CenterVertically) {
                Text(songTime(dragging?.let { it * length } ?: pos), style = times, maxLines = 1)
                Spacer(Modifier.weight(1f))
                Text(if (SoundtrackPlayer.repeat == Repeat.ONE && now.song.loops) "∞" else songTime(length), style = times, maxLines = 1)
            }
            // Play in the middle; the others mirror each other around it at even steps (shuffle, previous | next, repeat),
            // the heart at the right end, balanced by an empty place of its size at the left end.
            Row(Modifier.widthIn(max = 560.dp).fillMaxWidth().padding(top = 4.dp), horizontalArrangement = Arrangement.SpaceEvenly,
                verticalAlignment = Alignment.CenterVertically) {
                Spacer(Modifier.size(44.dp))
                RoundButton(SongIcons.Shuffle, if (SoundtrackPlayer.shuffle) tr("Shuffle is on") else tr("Shuffle"), 44.dp, on = SoundtrackPlayer.shuffle, color = ButtonColor.SHUFFLE) {
                    SoundtrackPlayer.setShuffle(c, !SoundtrackPlayer.shuffle) }
                RoundButton(SongIcons.Previous, tr("Previous"), 50.dp) { SoundtrackPlayer.previous() }
                // (The ring's size, with or without it.)
                Box(Modifier.size(70.dp), contentAlignment = Alignment.Center) {
                    RoundButton(if (SoundtrackPlayer.playing) AppIcons.Pause else Icons.Filled.PlayArrow, if (SoundtrackPlayer.playing) tr("Pause") else tr("Play"),
                        62.dp, Modifier.startHere(true).focusRequester(playFocus), filled = true, color = ButtonColor.PLAY) { SoundtrackPlayer.toggle(c) }
                    if (SoundtrackPlayer.waiting) CircularProgressIndicator(Modifier.size(70.dp), strokeWidth = 3.dp)
                }
                RoundButton(SongIcons.Next, tr("Next"), 50.dp) { SoundtrackPlayer.next() }
                RoundButton(if (SoundtrackPlayer.repeat == Repeat.ONE) SongIcons.RepeatOne else SongIcons.Repeat, tr("Repeat: {1}", tr(SoundtrackPlayer.repeat.label)), 44.dp,
                    on = SoundtrackPlayer.repeat != Repeat.OFF, color = ButtonColor.OTHER) { SoundtrackPlayer.nextRepeat(c) }
                RoundButton(if (now.song.favorite) Icons.Filled.Favorite else Icons.Filled.FavoriteBorder, if (now.song.favorite) tr("Favourite") else tr("Add to favourites"),
                    44.dp, on = now.song.favorite, color = ButtonColor.HEART) { favourite() }
            }
            Spacer(Modifier.height(6.dp))
        }
    }
    // The picture: the box art, the game's video or a visualizer (a tap, or A, goes to the next). Sideways, down from it
    // goes to the buttons beside it (left / right change the visualizer there).
    val cover: @Composable (Modifier, Boolean) -> Unit = { m, wide ->
        NowPlayingPicture(now.album, now.song.id, m,
            (if (wide) Modifier.focusProperties { down = playFocus } else Modifier).focusRing(RoundedCornerShape(12.dp), zoom = false)) {
            SoundtrackCover(now.album, Modifier.fillMaxSize(), RoundedCornerShape(12.dp), frame = !Visualizers.hideBars(c))
            LevelBars(Modifier.align(Alignment.BottomEnd).padding(8.dp).size(34.dp, 26.dp), MaterialTheme.colorScheme.primary)
        }
    }
    val list = rememberLazyListState(initialFirstVisibleItemIndex = (SoundtrackPlayer.at - first - 1).coerceAtLeast(0))
    val upNext: @Composable (Modifier) -> Unit = { m ->
        Column(m) {
            Text(cased(tr("Up next") + "  ·  " + tr("{1} of {2}", SoundtrackPlayer.at + 1, ids.size)), Modifier.padding(start = 10.dp).height(22.dp),
                style = withinHeight(MaterialTheme.typography.labelMedium, 20.dp), color = MaterialTheme.colorScheme.primary, maxLines = 1)
            val name = withinHeight(MaterialTheme.typography.bodyMedium, 22.dp); val under = withinHeight(MaterialTheme.typography.labelSmall, 17.dp)
            WrapColumn(Modifier.fillMaxSize(), state = list) {
                items(queue, key = { (i, s) -> "$i/${s.id}" }) { (i, s) ->
                    val on = i == SoundtrackPlayer.at
                    val shape = lookShape(8.dp)
                    val words = rowInk(on)
                    val plain = LocalConsoleTheme.current == null
                    Row(Modifier.fillMaxWidth().focusRing(shape, zoom = false).clip(shape).picked(on, shape)
                        .then(if (on && plain) Modifier.background(MaterialTheme.colorScheme.primary.copy(alpha = 0.16f)) else Modifier)
                        .clickable { SoundtrackPlayer.jump(i) }.height(48.dp).padding(horizontal = 10.dp), verticalAlignment = Alignment.CenterVertically) {
                        if (words.arrow) PickArrow(Modifier.padding(end = 8.dp).size(12.dp))
                        Column(Modifier.weight(1f)) {
                            Text(cased(s.title), color = words.ink, style = name, fontWeight = if (on) FontWeight.SemiBold else null, maxLines = 1,
                                overflow = TextOverflow.Ellipsis)
                            Text(cased(games[s.album].orEmpty()), style = under, color = words.dim, maxLines = 1,
                                overflow = TextOverflow.Ellipsis)
                        }
                        Text(songTime(s.seconds), style = under, color = words.dim, maxLines = 1)
                    }
                }
            }
        }
    }
    SoundPage {
        Column(Modifier.fillMaxSize().onPreviewKeyEvent { e ->
            val code = e.nativeKeyEvent.keyCode
            if (code !in setOf(AKey.KEYCODE_BUTTON_L1, AKey.KEYCODE_BUTTON_R1, AKey.KEYCODE_BUTTON_L2, AKey.KEYCODE_BUTTON_R2, AKey.KEYCODE_BUTTON_X, AKey.KEYCODE_BUTTON_Y))
                return@onPreviewKeyEvent false
            if (e.type == KeyEventType.KeyDown && e.nativeKeyEvent.repeatCount == 0) when (code) {
                AKey.KEYCODE_BUTTON_L1 -> SoundtrackPlayer.previous()
                AKey.KEYCODE_BUTTON_R1 -> SoundtrackPlayer.next()
                AKey.KEYCODE_BUTTON_L2 -> SoundtrackPlayer.seek(SoundtrackPlayer.position - 10)
                AKey.KEYCODE_BUTTON_R2 -> SoundtrackPlayer.seek((SoundtrackPlayer.position + 10).coerceAtMost(length - 1))
                AKey.KEYCODE_BUTTON_X -> favourite()
                AKey.KEYCODE_BUTTON_Y -> SoundtrackPlayer.setShuffle(c, !SoundtrackPlayer.shuffle)
            }
            true
        }) {
            // (Each look heads its pages its own way; here they all take the same room, their buttons at one height.)
            val look = LocalConsoleTheme.current
            Box(Modifier.fillMaxWidth().height(62.dp).padding(top = if (look == null) 3.dp else if (look.head == RoomThemes.Head.BAR) 0.dp else 4.dp)) {
                TopBar(tr("Now playing"), shell::back)
            }
            BoxWithConstraints(Modifier.weight(1f).fillMaxWidth()) {
                if (maxWidth > maxHeight * 1.15f) Row(Modifier.fillMaxSize().padding(start = 16.dp, end = 12.dp, bottom = 6.dp)) {
                    cover(Modifier.fillMaxHeight().aspectRatio(1f, matchHeightConstraintsFirst = true), true)
                    Column(Modifier.weight(1f).padding(start = 18.dp)) {
                        buttons()
                        upNext(Modifier.weight(1f).fillMaxWidth().padding(top = 6.dp))
                    }
                } else Column(Modifier.fillMaxSize().padding(horizontal = 16.dp), horizontalAlignment = Alignment.CenterHorizontally) {
                    cover(Modifier.weight(1.1f).aspectRatio(1f, matchHeightConstraintsFirst = true).padding(bottom = 8.dp), false)
                    buttons()
                    upNext(Modifier.weight(0.9f).fillMaxWidth().padding(top = 8.dp))
                }
            }
        }
    }
    if (listing) {
        val lists = remember { db.lists() }
        fun add(to: Long) { scope.launch { withContext(Dispatchers.IO) { db.addToList(to, listOf(now.song.id)) }; Soundtracks.changed() } }
        ChoiceDialog(tr("Add to a playlist"), listOf<Pair<String, () -> Unit>>(tr("＋ New playlist") to { naming = true }) +
            lists.map { l -> (l.name + "  ·  " + songsText(l.count)) to { add(l.id) } }) { listing = false }
    }
    if (naming) NameDialog(tr("New playlist"), newListName(), onDone = { n ->
        naming = false
        if (n.isNotBlank()) scope.launch { withContext(Dispatchers.IO) { db.addToList(db.createList(n), listOf(now.song.id)) }; Soundtracks.changed() }
    }, onCancel = { naming = false })
}

// ---- settings -------------------------------------------------------------------------------------------------------

/** The rows about how the music pages look: whose colours, and how the consoles are listed. */
fun LazyListScope.lookRows(shell: Shell) {
    val c = shell.activity
    item {
        val values = remember { listOf(SoundLook.CUSTOM to "Custom", SoundLook.EACH to "Per console") + shell.systems.filter { RoomThemes.has(it.id) }.flatMap {
            listOfNotNull(it.id to it.name, (it.id + RoomThemes.OLD).takeIf(RoomThemes::has)?.to(tr("{1} (old)", it.name))) } }
        ChoiceRow(tr("Theme"), values, SoundLook.theme, default = SoundLook.EACH, inset = false,
            note = when (SoundLook.theme) { SoundLook.CUSTOM -> tr("Your own colors everywhere."); SoundLook.EACH -> tr("Each console's games in its own colors."); else -> tr("One console's colors everywhere.") },
            dress = { id, name ->
                LookSample(if (RoomThemes.has(id)) RoomThemes.of(id) else null, name,
                    when (id) { SoundLook.CUSTOM -> tr("Your own colors everywhere"); SoundLook.EACH -> tr("Each console's games in its own colors"); else -> null })
            }) { SoundLook.setTheme(c, it) }
    }
    item {
        ChoiceRow(tr("Consoles"), listOf("list" to tr("List"), "grid" to tr("Grid")), if (SoundLook.grid) "grid" else "list", default = "list", inset = false) { SoundLook.setGrid(c, it == "grid") }
    }
    item {
        ChoiceRow(tr("Console pictures"), listOf("logos" to tr("Logos"), "models" to tr("3D models")), if (SoundLook.models) "models" else "logos", default = "logos", inset = false) { SoundLook.setModels(c, it == "models") }
    }
}

/** The settings. */
@Composable
fun SoundtrackSettingsScreen(shell: Shell) {
    val c = LocalContext.current
    val p = remember { Soundtracks.prefs(c) }
    val scope = rememberCoroutineScope()
    var saveFolder by remember { mutableStateOf(SongFiles.folder(c).path) }
    var ownSaveFolder by remember { mutableStateOf(p.contains("save_folder")) }
    var square by remember { mutableStateOf(p.getBoolean("cover_square", true)) }
    var even by remember { mutableStateOf(p.getBoolean("even", true)) }
    var restWarm by remember { mutableStateOf(p.getBoolean("rest_when_warm", true)) }
    var folder by remember { mutableStateOf(Soundtracks.folder(c).path) }
    var note by remember { mutableStateOf<String?>(null) }
    val look by Soundtracks.progress.collectAsState()
    val rest by Cool.note.collectAsState()
    val looking = look?.ended == false
    val pickSave = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        uri?.let(Prefs::treeUriToPath)?.let { SongFiles.setFolder(c, it); saveFolder = it; ownSaveFolder = true }
    }
    val pickFolder = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        uri?.let(Prefs::treeUriToPath)?.let { Soundtracks.setFolder(c, it); folder = it }
    }
    var finds by remember { mutableStateOf<SoundFinds.Counts?>(null) }
    var forgetShown by remember { mutableStateOf(false) }
    var tracked by remember { mutableStateOf<SoundTracker.Counts?>(null) }
    var trackerOpen by remember { mutableStateOf(false) }
    var awayShown by remember { mutableStateOf(false) }
    var forgetting by remember { mutableStateOf(false) }
    if (forgetting) ConfirmDialog(tr("Forget removed games?"), tr("Their song names, favourites and playlist places go for good. If they are only on a memory card that is out, put it back first."),
        tr("Forget"), tr("Cancel"), onYes = {
            forgetting = false
            scope.launch { tracked = withContext(Dispatchers.IO) { runCatching { SoundTracker.forgetAway(c); SoundTracker.counts(c) }.getOrNull() } }
        }, onNo = { forgetting = false })
    LaunchedEffect(tracked) { if ((tracked?.waiting ?: 0) > 0) awayShown = true }
    LaunchedEffect(looking) { tracked = withContext(Dispatchers.IO) { runCatching { SoundTracker.remember(c); SoundTracker.counts(c) }.getOrNull() } }
    LaunchedEffect(finds) { if ((finds?.others ?: 0) > 0) forgetShown = true }
    LaunchedEffect(looking) { finds = withContext(Dispatchers.IO) { runCatching { SoundFinds.load(c); SoundFinds.counts(c) }.getOrNull() } }
    val pickFinds = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) scope.launch {
            val n = withContext(Dispatchers.IO) { runCatching { SoundFinds.add(c, uri) }.getOrNull() }
            finds = withContext(Dispatchers.IO) { SoundFinds.counts(c) }
            toast(c, when (n) {
                null -> tr("That file holds no music finds")
                0 -> tr("Nothing new in it: all of it was known")
                else -> trPlural(n, "{1} game added. Look for its music to use it.", "{1} games added. Look for their music to use them.", n)
            })
        }
    }
    fun onOff(v: Boolean) = if (v) "on" else "off"
    val switch = listOf("off" to tr("Off"), "on" to tr("On"))
    Column(Modifier.fillMaxSize()) {
        TopBar(tr("Settings"), shell::back)
        WrapColumn(contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp)) {
            item { SettingsGroup(tr("Updates")) }
            item {
                val due by SoundUpdates.due.collectAsState()
                SettingRow(tr("Check for updates"), due?.takeIf { it > 0 }?.let { trPlural(it, "{1} game to rescan", "{1} games to rescan", it) } ?: tr("The app and its music database")) { shell.open(Screen.SoundUpdates) }
            }
            if (NewVersions.address(c).isNotEmpty()) item {
                var ask by remember { mutableStateOf(NewVersions.asks(c)) }
                ChoiceRow(tr("Check when the app opens"), switch, onOff(ask), default = "on", inset = false,
                    note = tr("Asks before anything is downloaded.")) { ask = it == "on"; NewVersions.setAsks(c, ask) }
            }
            item {
                val t = tracked
                SettingRow(tr("Scan tracker"), t?.let { trPlural(it.games, "{1} game scanned", "{1} games scanned", it.games) + "  ·  " + tr("{1} new to the database", it.new) } ?: tr("Counting…"),
                    value = if (trackerOpen) tr("Close") else tr("Show")) { trackerOpen = !trackerOpen }
            }
            if (trackerOpen) item {
                Text(tr("Your scans, song names, favourites and playlists. They come back after an update, a new install, or when a game returns.") + "\n" +
                    tr("Copy: {1}", SoundTracker.copyFile(c).path), Modifier.padding(horizontal = 10.dp, vertical = 4.dp), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            if (awayShown) item {
                SettingRow(tr("Forget removed games"), if ((tracked?.waiting ?: 0) > 0) trPlural(tracked!!.waiting, "Names, favourites and playlists of {1} game that isn't here", "Names, favourites and playlists of {1} games that aren't here", tracked!!.waiting)
                    else tr("Forgotten")) { if ((tracked?.waiting ?: 0) > 0) forgetting = true }
            }
            item { SettingsGroup(tr("Your games")) }
            item { SettingRow(tr("Game folders"), tr("Where your games are, and which console each folder is for")) { shell.open(Screen.Folders) } }
            item { SettingRow(tr("Keys"), tr("Your own files, for the consoles that need them")) { shell.open(Screen.KeyFiles) } }
            item { SettingsGroup(tr("Box art and videos")) }
            if (Scraper.available) {
                item { SettingRow(tr("Scrape games"), tr("Box art and videos from ScreenScraper, console by console")) { shell.open(Screen.Scrape) } }
                item { SettingRow(tr("ScreenScraper Settings"), accountText(shell)) { shell.open(Screen.Account) } }
            }
            item {
                var any by remember { mutableStateOf(BoxArt.anyNetwork(c)) }
                ChoiceRow(tr("Scrape on mobile data"), switch, onOff(any), default = "off", inset = false, note = tr("Off: only on Wi-Fi.")) { any = it == "on"; BoxArt.setAnyNetwork(c, any) }
            }
            item {
                var art by remember { mutableStateOf(BoxArt.on(c)) }
                ChoiceRow(tr("Automatic box art"), switch, onOff(art), default = "on", inset = false, note = tr("Fetched from the libretro collection when a game is shown.")) { art = it == "on"; BoxArt.setOn(c, art) }
            }
            item { SettingsGroup(tr("Look")) }
            lookRows(shell)
            item {
                ChoiceRow(tr("Games in a row"), listOf("2", "3", "4").map { it to it }, "${Look.columns}", default = "2", inset = false) { Look.setColumns(c, it.toInt()) }
            }
            // (The app's own colours: of no use while one console's look is everywhere.)
            if (SoundLook.theme == SoundLook.CUSTOM || SoundLook.theme == SoundLook.EACH) {
                item {
                    ChoiceRow(tr("Light or dark"), listOf("dark" to tr("Dark"), "light" to tr("Light"), "phone" to tr("As the phone")), Look.mode, default = "dark", inset = false) { Look.set(c, it) }
                }
                item { AccentRow(tr("Main color"), tr("Buttons, bars and check marks"), Look.main) { Look.setMain(c, it) } }
                item { AccentRow(tr("Second color"), tr("The chosen tab"), Look.second) { Look.setSecond(c, it) } }
            }
            item { ChoiceRow(tr("Retro CRT"), switch, onOff(Look.crt), default = "on", inset = false, note = tr("Scan lines over the whole app, like an old TV.")) { Look.setCrt(c, it == "on") } }
            item { SettingsGroup(tr("Exporting songs")) }
            item {
                SettingRow(tr("Export MP3 and FLAC to"), saveFolder + "  ·  " + tr("a folder for each format and " +
                    "game, with box art."),
                    value = tr("Change")) { pickSave.launch(null) }
            }
            if (ownSaveFolder) item {
                SettingRow(tr("Export to the phone's Download folder again")) { SongFiles.setFolder(c, null); saveFolder = SongFiles.folder(c).path; ownSaveFolder = false }
            }
            item {
                ChoiceRow(tr("Square covers"), switch, onOff(square), default = "on", inset = false,
                    note = tr("The whole box on a square picture, never cut off.")) {
                    square = it == "on"; p.edit().putBoolean("cover_square", square).apply()
                }
            }
            item { SettingsGroup(tr("Playing")) }
            item {
                ChoiceRow(tr("Normalized game volume"), switch, onOff(even), default = "on", inset = false,
                    note = tr("Quiet and loud games play (and are saved) about equally loud.")) {
                    even = it == "on"; p.edit().putBoolean("even", even).apply(); MusicEngine.even = even
                }
            }
            item { PictureOrderRow() }
            item {
                SettingRow(tr("Visualizers"), tr("Tap the picture on Now playing for the next one"), value = tr(Visualizers.kind(Visualizers.chosen(c))?.name ?: "")) {
                    shell.open(Screen.Visualizers) }
            }
            item { SettingsGroup(tr("Music from your games")) }
            item {
                var hideHacks by remember { mutableStateOf(p.getBoolean("hide_hacks", false)) }
                ChoiceRow(tr("Hide ROM hacks"), switch, onOff(hideHacks), default = "off", inset = false,
                    note = tr("On: only official games in the lists.")) {
                    hideHacks = it == "on"; p.edit().putBoolean("hide_hacks", hideHacks).apply(); Soundtracks.changed()
                }
            }
            item {
                var dbNames by remember { mutableStateOf(p.getBoolean("db_names", true)) }
                ChoiceRow(tr("Real song names"), switch, onOff(dbNames), default = "on", inset = false,
                    note = tr("From the app's own list. Off: as in the game's files.")) {
                    dbNames = it == "on"; p.edit().putBoolean("db_names", dbNames).apply(); Soundtracks.changed()
                }
            }
            item {
                var charger by remember { mutableStateOf(p.getBoolean("scan_on_charger", false)) }
                ChoiceRow(tr("Scan only while charging"), switch, onOff(charger), default = "off", inset = false,
                    note = tr("On: a scan waits for the charger.")) {
                    charger = it == "on"; p.edit().putBoolean("scan_on_charger", charger).apply()
                }
            }
            item {
                ChoiceRow(tr("Rest when the phone gets warm"), switch, onOff(restWarm), default = "on", inset = false,
                    note = tr("On: waits while the phone is warm.")) {
                    restWarm = it == "on"; p.edit().putBoolean("rest_when_warm", restWarm).apply()
                }
            }
            item {
                SettingRow(if (looking) tr("Stop scanning") else tr("Scan games"),
                    if (looking) rest ?: tr("{1} of {2}  ·  {3}", minOf(look!!.done + 1, look!!.total), look!!.total, look!!.now)
                    else look?.let {
                        trPlural(it.found, "Found music in {1} game", "Found music in {1} games", it.found) +
                            (if (it.skipped > 0) "  ·  " + trPlural(it.skipped, "{1} game took too long and was left out", "{1} games took too long and were left out", it.skipped) else "") +
                            (if (it.idle > 0) "  ·  " + trPlural(it.idle, "{1} game without music skipped", "{1} games without music skipped", it.idle) else "")
                    } ?: tr("Which consoles, and whether to scan games again")) {
                    if (looking) Soundtracks.stop() else shell.open(Screen.SoundtrackScan)
                }
            }
            item { SettingsGroup(tr("Shared music finds")) }
            item {
                var share by remember { mutableStateOf(SoundShare.on(c)) }
                ChoiceRow(tr("Share my scans"), switch, onOff(share), default = "off", inset = false,
                    note = tr("Sends what your scans found in games the database doesn't know yet, and song names you typed. It fills the database for everyone.")) {
                    share = it == "on"; SoundShare.set(c, share)
                }
            }
            item {
                val sent by SoundShare.sent.collectAsState()
                val shared = remember(sent) { p.getInt("shared_games", 0) }
                Text(tr("Nothing personal is sent: no file names, folders, playlists or play counts, and nothing about you or your phone. Only on Wi-Fi.") +
                    (if (SoundShare.address(c).isEmpty()) "\n" + tr("Sending starts with the first release.") else if (shared > 0) "\n" + trPlural(shared, "{1} game shared so far", "{1} games shared so far", shared) else ""),
                    Modifier.padding(horizontal = 10.dp, vertical = 4.dp), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            item {
                Text(tr("Or as a file, to give to someone: it says where the music lies in the games you scanned. No music is in it."),
                    Modifier.padding(horizontal = 10.dp, vertical = 4.dp), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            item {
                val n = finds
                SettingRow(tr("Share as a file"), n?.let {
                    if (it.mine == 0 && it.moves == 0) tr("Nothing yet. {1} games are on the list.", it.built)
                    else listOfNotNull(trPlural(it.mine, "{1} game found", "{1} games found", it.mine).takeIf { _ -> it.mine > 0 },
                        trPlural(it.moves, "{1} song moved", "{1} songs moved", it.moves).takeIf { _ -> it.moves > 0 }).joinToString("  ·  ")
                } ?: tr("Counting…"), enabled = n != null && n.mine + n.moves > 0) {
                    scope.launch { withContext(Dispatchers.IO) { SoundFinds.write(c) }?.let { f -> toast(c, tr("Saved in Download: {1}", f.name)); runCatching { SoundFinds.share(c, f) } } }
                }
            }
            item {
                SettingRow(tr("Add someone's finds"), finds?.let { if (it.others > 0) trPlural(it.others, "{1} game from others", "{1} games from others", it.others) else null }
                    ?: tr("Choose a file another person shared with you")) { pickFinds.launch(arrayOf("text/plain", "*/*")) }
            }
            // (Once there it stays until the page is left: the highlight must not lose its row.)
            if (forgetShown) item {
                SettingRow(tr("Forget the finds of others"), if ((finds?.others ?: 0) > 0) tr("Songs already found with them stay") else tr("Forgotten")) {
                    scope.launch { finds = withContext(Dispatchers.IO) { SoundFinds.forgetOthers(c); SoundFinds.counts(c) } }
                }
            }
            item { SettingsGroup(tr("Your soundtracks")) }
            item {
                Text(tr("Put a folder or zip named like the game (“Super Mario 64”) in a folder named like its " +
                    "console (“n64”). MP3, FLAC, OGG, M4A and the consoles' own music files (NSF, SPC, GBS, VGM, " +
                    "USF) work."),
                    Modifier.padding(horizontal = 10.dp, vertical = 4.dp), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            item { SettingRow(tr("Soundtracks folder"), folder, value = tr("Change")) { pickFolder.launch(null) } }
            item {
                SettingRow(tr("Read the folder again"), note ?: tr("After adding or taking out music")) {
                    scope.launch {
                        note = tr("Reading…")
                        val n = withContext(Dispatchers.IO) { runCatching { Soundtracks.readFolder(c, shell.systems, shell.db) }.getOrDefault(0) }
                        note = trPlural(n, "{1} soundtrack in the folder", "{1} soundtracks in the folder", n)
                    }
                }
            }
            item { SettingsGroup(tr("Your files")) }
            item { DataFolderRow(shell) }
            item { SettingRow(tr("Manage data"), tr("Exported songs, kept music, soundtracks, box art and videos: how much there is, and a recycle bin")) { shell.open(Screen.Data) } }
            item {
                SettingRow(tr("Export favorites, playlists and track names"), tr("To the Retro Tracks folder, for a new phone or a new install")) {
                    scope.launch {
                        val dir = Prefs(c).dataDir
                        val ok = withContext(Dispatchers.IO) { runCatching { dir.mkdirs(); Soundtracks.exportTo(c, dir, keep = true); File(dir, Soundtracks.LISTS).isFile }.getOrDefault(false) }
                        toast(c, if (ok) tr("Saved in {1}", dir.name) else tr("Nothing to save yet"))
                    }
                }
            }
            item {
                SettingRow(tr("Import them"), tr("After scanning the same games")) {
                    scope.launch {
                        val there = withContext(Dispatchers.IO) { Prefs(c).dataDir.let { d -> listOf(Soundtracks.LISTS, "soundtracks.json").any { File(d, it).isFile }.also { if (it) Soundtracks.importFrom(c, d) } } }
                        toast(c, if (there) tr("Imported") else tr("Nothing was saved"))
                    }
                }
            }
            item { SettingsGroup(tr("App")) }
            item { SettingRow(tr("About"), tr("Version, log, licences")) { shell.open(Screen.About) } }
        }
    }
}

// ---- Scan games ----------------------------------------------------------------------------------------------

/** A row of the Scan games page: a tick, its name and a line under it. A (a tap) ticks and unticks. */
@Composable
internal fun ScanRow(title: String, summary: String?, checked: Boolean, onClick: () -> Unit) {
    val shape = RoundedCornerShape(10.dp)
    // (A tick box to Read aloud and to the phone's own reader too, not only a row that can be pressed.)
    Row(Modifier.fillMaxWidth().rememberedRow(title).focusRing(shape, zoom = false).clip(shape)
        .toggleable(value = checked, role = androidx.compose.ui.semantics.Role.Checkbox, onValueChange = { onClick() })
        .padding(end = 10.dp, top = 2.dp, bottom = 2.dp), verticalAlignment = Alignment.CenterVertically) {
        Checkbox(checked, null, Modifier.padding(end = 2.dp))
        Column(Modifier.weight(1f)) {
            Text(title, style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.Bold)
            if (!summary.isNullOrEmpty()) Text(summary, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant,
                maxLines = 2, overflow = TextOverflow.Ellipsis)
        }
    }
}

/**
 * Scan games: which consoles' games are looked through for their music. Rescan on: every game of the ticked consoles
 * again; off: only the games not scanned yet. Select all ticks every console. Scan now starts it in the background and goes back; the bar on the
 * soundtrack pages shows how far it is. What is ticked stays for the next time; a console new to the library comes ticked.
 */
@Composable
fun SoundtrackScanScreen(shell: Shell) {
    val c = shell.activity
    val p = remember { Soundtracks.prefs(c) }
    class Counts(val all: Map<String, List<Game>>, val waiting: Map<String, Int>)
    val libraryVersion by shell.library.version.collectAsState()
    // (Which games there are is looked at here, and not at each start of the app.)
    val reading by shell.library.reading.collectAsState()
    LaunchedEffect(Unit) { shell.library.refresh(c) }
    val counts by produceState<Counts?>(null, libraryVersion) {
        value = withContext(Dispatchers.IO) {
            val games = shell.db.everything().filter { !it.missing }
            val own = games.filter { it.system in Soundtracks.OWN }
            Counts(own.groupBy { it.system }, Soundtracks.waiting(c, own).groupingBy { it.system }.eachCount())
        }
    }
    var rescan by remember { mutableStateOf(p.getBoolean("scan_again", false)) }
    var off by remember { mutableStateOf(p.getStringSet("scan_off", null)?.toSet().orEmpty()) }
    val look by Soundtracks.progress.collectAsState()
    val looking = look?.ended == false
    val k = counts
    val consoles = if (k == null) emptyList() else shell.systems.filter { k.all[it.id] != null }
    val picked = consoles.filter { it.id !in off }
    fun setOff(v: Set<String>) { off = v; p.edit().putStringSet("scan_off", v).apply() }
    fun scan() {
        if (looking) { Soundtracks.stop(); return }
        if (reading) return
        if (k == null) return
        if (picked.isEmpty()) { toast(c, tr("Select the consoles to scan first")); return }
        val games = picked.flatMap { k.all[it.id].orEmpty() }
        val again = rescan
        // (Once: next time only the new ones again, unless it is ticked anew.)
        p.edit().remove("scan_again").apply()
        // Not tied to this page, which is gone a moment later.
        kotlin.concurrent.thread(name = "scan-start") {
            val n = Soundtracks.lookThrough(c, games, again)
            if (n == 0 && !Soundtracks.running) c.runOnUiThread {
                toast(c, if (again) tr("Nothing to scan") else tr("Every game has been scanned already: turn on Rescan to scan them again"))
            }
        }
        shell.back()
    }
    Column(Modifier.fillMaxSize()) {
        TopBar(tr("Scan games"), shell::back)
        if (k == null) { Text(tr("Looking…"), Modifier.padding(20.dp)); return@Column }
        WrapColumn(contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp)) {
            item {
                ScanRow(tr("Rescan"), tr("Every game again. Those that didn't work wait for the next update. Off: only new games."), rescan) {
                    rescan = !rescan; p.edit().putBoolean("scan_again", rescan).apply()
                }
            }
            item {
                ScanRow(tr("Select all"), null, consoles.isNotEmpty() && picked.size == consoles.size) {
                    setOff(if (picked.size == consoles.size) consoles.map { it.id }.toSet() else emptySet())
                }
            }
            item {
                val count = if (rescan) picked.sumOf { k.all[it.id].orEmpty().size } else picked.sumOf { k.waiting[it.id] ?: 0 }
                Column(Modifier.fillMaxWidth().padding(vertical = 8.dp), horizontalAlignment = Alignment.CenterHorizontally) {
                    Button({ scan() }, Modifier.fillMaxWidth().focusRing(RoundedCornerShape(24.dp))) {
                        Text(if (looking) tr("Stop scanning") else tr("Scan now"))
                    }
                    Text(when {
                        reading && !looking -> tr("Reading your folders…")
                        looking -> look?.let { tr("{1} of {2}  ·  {3}", minOf(it.done + 1, it.total), it.total, it.now) }.orEmpty()
                        picked.isEmpty() -> tr("No console selected")
                        count == 0 -> tr("Every game of these consoles has been scanned. Turn on Rescan to scan them again.")
                        else -> trPlural(count, "{1} game to scan", "{1} games to scan", count)
                    }, Modifier.padding(top = 4.dp), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
            }
            item { RescanUpdated(shell) { shell.back() } }
            items(consoles, key = { it.id }) { s ->
                val games = k.all[s.id].orEmpty().size
                val new = k.waiting[s.id] ?: 0
                val text = listOfNotNull(
                    if (games > 0) trPlural(games, "{1} game", "{1} games", games) else null,
                    if (games > 0) (if (new > 0) tr("{1} not scanned yet", new) else tr("all scanned")) else null,
                ).joinToString("  ·  ")
                ScanRow(consoleName(shell, s.id), text, s.id !in off) { setOff(if (s.id in off) off - s.id else off + s.id) }
            }
        }
    }
}
