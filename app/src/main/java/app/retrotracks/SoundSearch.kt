package app.retrotracks

import android.content.Context
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.ime
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material.icons.outlined.Close
import androidx.compose.material.icons.outlined.Search
import androidx.compose.material.icons.outlined.Settings
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.SideEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.saveable.rememberSaveableStateHolder
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusDirection
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusProperties
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.input.nestedscroll.NestedScrollConnection
import androidx.compose.ui.input.nestedscroll.NestedScrollSource
import androidx.compose.ui.input.nestedscroll.nestedScroll
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.platform.LocalSoftwareKeyboardController
import androidx.compose.ui.text.TextRange
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.TextFieldValue
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.text.NumberFormat
import java.text.Normalizer
import android.view.KeyEvent as AKey

/**
 * The search of the music pages: consoles, games, tracks and playlists by name.
 *
 * Everything found has each word that was typed, at the beginning of a word of its own ("zel" finds Zelda, "64" finds Super Mario 64
 * but not Song 164). Accents, capitals and signs make no difference, 7 is VII, and a name written as one word is one written as
 * two (Mega Man). A song may have some of the words in its game's name instead ("zelda kakariko").
 */
object SoundSearch {
    /** A game that was found: its soundtrack [a], and the [name] found: its own, or that of a copy or hack shown with it or of a game it holds ([inside]). */
    class GameHit(val a: Soundtrack, val name: String, val inside: Boolean)

    /** What there is for [text]; the first few of the songs ([tracks]: all of them, as they are to be played) with it. */
    internal class Found(val text: String, val consoles: List<ConsoleRow>, val games: List<GameHit>, val tracks: List<Long>, val first: List<Song>, val lists: List<SongList>) {
        val none get() = consoles.isEmpty() && games.isEmpty() && tracks.isEmpty() && lists.isEmpty()
    }

    /** How many of each kind stand on the first page. */
    const val FEW = 5
    const val FEW_TRACKS = 8
    /** Of [size] things the first page shows this many: one or two more than that stand there too, not behind a "Show all". */
    fun first(size: Int, few: Int) = if (size <= few + 2) size else few

    /** The last answer: there at once for a page that is come back to. */
    @Volatile internal var last: Found? = null
        private set

    /** What is ticked on the page: it stays while another page is opened from there, and when something else is searched for. */
    internal val ticks = Ticks()

    /**
     * The music of the ticked [games], then the ticked [songs] that are not among it: each song once. [jingles]: the games' jingles
     * too (else only those of a game that has nothing else). Not for the screen's thread.
     */
    internal fun ticked(c: Context, games: List<Soundtrack>, songs: List<Long>, jingles: Boolean): List<Song> {
        val db = Soundtracks.db(c)
        val all = LinkedHashMap<Long, Song>()
        for (a in games) for (s in db.musicOf(listOf(a.id), jingles || a.music == 0)) all.putIfAbsent(s.id, s)
        for (s in db.songs(songs)) all.putIfAbsent(s.id, s)
        return all.values.toList()
    }

    // ---- comparing --------------------------------------------------------------------------------------------------

    /** [text] for comparing: small letters without accents, words apart by one space, a space before and after ("&" is "and"). */
    internal fun fold(text: String): String {
        val plain = if (text.all { it.code < 128 }) text else Normalizer.normalize(text, Normalizer.Form.NFKD)
        val b = StringBuilder(plain.length + 2).append(' ')
        for (ch in plain) when {
            ch == 'ß' -> b.append("ss")
            ch == 'æ' || ch == 'Æ' -> b.append("ae")
            ch == 'œ' || ch == 'Œ' -> b.append("oe")
            ch == 'ø' || ch == 'Ø' -> b.append('o')
            ch.isLetterOrDigit() -> b.append(ch.lowercaseChar())
            // (Link's is "links"; an accent that stands by itself is dropped.)
            ch == '\'' || ch == '’' || ch == '‘' || ch == '`' || Character.getType(ch) == Character.NON_SPACING_MARK.toInt() -> {}
            else -> {
                if (b.last() != ' ') b.append(' ')
                if (ch == '&') b.append("and ")
            }
        }
        if (b.last() != ' ') b.append(' ')
        return b.toString()
    }

    private val ROMAN = listOf("ii", "iii", "iv", "v", "vi", "vii", "viii", "ix", "x", "xi", "xii", "xiii", "xiv", "xv", "xvi", "xvii", "xviii", "xix", "xx")
        .mapIndexed { i, r -> r to "${i + 2}" }.toMap()
    private val NUMBERS = ROMAN.entries.associate { (r, n) -> n to r }
    /** Words that say nothing by themselves: not enough to make a song of a game that was typed. */
    private val SMALL = setOf("the", "of", "a", "an", "and", "in", "on", "to", "at", "for", "no", "de", "la", "le", "el", "s")

    /** The words that were typed. */
    internal class Words(text: String) {
        private val whole = fold(text)
        private val words = whole.trim().split(' ').filter { it.isNotEmpty() }.distinct().take(20)
        private val begins = words.map { " $it" }
        // The same number the other way: "7" is a whole "vii", "vii" a whole "7" (a single v or x is a letter as often as a number).
        private val numbers = words.map { w -> (NUMBERS[w] ?: ROMAN[w]?.takeIf { w.length > 1 })?.let { " $it " } }
        // (Japanese and Chinese have no spaces between their words.)
        private val anywhere = words.map { w -> w.any { it.code >= 0x2E80 } }
        private val pairs = words.zipWithNext { a, b -> " $a$b" }
        val every = (1 shl words.size) - 1
        private val telling = words.foldIndexed(0) { i, m, w -> if (w in SMALL) m else m or (1 shl i) }.let { if (it == 0) every else it }

        /** Which of the words the folded name [t] has (a bit for each). */
        fun hits(t: String): Int {
            var m = 0
            for (i in words.indices) if (t.contains(begins[i]) || anywhere[i] && t.contains(words[i]) || numbers[i]?.let { t.contains(it) } == true || words[i].length >= 4 && apart(t, words[i])) m = m or (1 shl i)
            // "mega man" for Megaman.
            if (m != every) for (i in pairs.indices) if ((m shr i) and 3 != 3 && t.contains(pairs[i])) m = m or (3 shl i)
            return m
        }

        /** "megaman" for Mega Man: whole words of [t], one after the other, make up [w]. */
        private fun apart(t: String, w: String): Boolean {
            var at = 0
            while (at in 0 until t.length - 1) {
                var p = at + 1; var k = 0
                while (k < w.length && p < t.length) if (t[p] == ' ') p++ else if (t[p] == w[k]) { p++; k++ } else break
                if (k == w.length && t.getOrNull(p) == ' ') return true
                at = t.indexOf(' ', at + 1)
            }
            return false
        }

        /** How well the folded name [t] fits by itself: 0 it is just that, 1 it begins with it, 2 it has it in one piece, 3 it has all the words, -1 it doesn't. */
        fun fit(t: String, hits: Int = hits(t)): Int = when {
            hits != every || words.isEmpty() -> -1
            t == whole -> 0
            t.startsWith(whole.dropLast(1)) -> 1
            t.contains(whole.dropLast(1)) -> 2
            else -> 3
        }

        /** The same for a song called [t] of a game called [game]: 4 when some of the words are the game's. */
        fun fit(t: String, game: String): Int {
            val own = hits(t)
            if (own == every) return fit(t, own)
            return if (own and telling != 0 && own or hits(game) == every) 4 else -1
        }
    }

    /** What people call the consoles beside their names. */
    private val CALLED = mapOf("nes" to "nes famicom fc", "fds" to "fds", "snes" to "snes sfc super famicom", "gb" to "gb", "gbc" to "gbc", "gba" to "gba", "vb" to "vb", "n64" to "n64",
        "n64dd" to "n64dd", "psx" to "psx ps1 psone ps one", "ps2" to "ps2", "ps3" to "ps3", "psp" to "psp", "psvita" to "vita", "sg1000" to "sg1000", "sms" to "sms mark iii", "gg" to "gg",
        "genesis" to "md megadrive", "segacd" to "scd megacd", "32x" to "32x sega", "saturn" to "ss", "dreamcast" to "dc", "neocd" to "neogeo", "neogeo" to "neogeo aes mvs", "pce" to "pce tg16 tg 16", "pcecd" to "pce tgcd",
        "ngp" to "ngp neogeo", "ngpc" to "ngpc neogeo", "ws" to "ws", "wsc" to "wsc", "nds" to "nds", "n3ds" to "3ds n3ds", "gc" to "gc ngc", "switch" to "ns", "switch2" to "ns2", "xbox360" to "x360",
        "arcade" to "mame fbneo", "coleco" to "coleco", "cd32" to "amiga", "cdtv" to "amiga",
        "c64" to "c64 cbm", "amiga" to "amiga", "a2600" to "a2600 vcs", "a5200" to "a5200", "a7800" to "a7800", "lynx" to "lynx", "jaguar" to "jaguar", "atari800" to "atari800 a800 800xl 130xe", "atarist" to "atari st", "vic20" to "vic20 vic-20", "arduboy" to "arduboy")

    // ---- what there is ----------------------------------------------------------------------------------------------

    /** The names of everything, ready to compare. */
    private class Index(val stamp: String, val games: List<GameHit>, val gameNames: List<String>, val ids: LongArray, val names: Array<String>, val from: Array<String>)
    private var index: java.lang.ref.SoftReference<Index>? = null

    @Synchronized
    private fun index(c: Context, stamp: String, hidden: Boolean): Index {
        index?.get()?.takeIf { it.stamp == stamp }?.let { return it }
        val db = Soundtracks.db(c)
        val shown = SoundLists.games(c, null, hidden)
        val byId = shown.associateBy { it.id }
        val games = shown.map { GameHit(it, it.title, false) } + (db.copies(hidden) + db.inner()).mapNotNull { (lead, title) -> byId[lead]?.takeIf { it.title != title }?.let { GameHit(it, title, true) } }.distinctBy { it.a.id to it.name }
        val titles = HashMap<Long, String>()
        for ((id, t) in db.titles()) titles[id] = fold(t)
        val ids = ArrayList<Long>(); val names = ArrayList<String>(); val from = ArrayList<String>()
        val inner = HashMap<String, String>()
        db.names(hidden) { id, album, name, sect ->
            ids += id; names += fold(name)
            val game = titles[album].orEmpty()
            from += if (sect.isEmpty()) game else inner.getOrPut("$album $sect") { game + fold(sect) }
        }
        return Index(stamp, games, games.map { fold(it.name) }, ids.toLongArray(), names.toTypedArray(), from.toTypedArray()).also { index = java.lang.ref.SoftReference(it) }
    }

    /** Everything called [text]. [version]: of the music ([Soundtracks.version]). Not for the screen's thread. */
    internal fun find(shell: Shell, text: String, version: Int, hidden: Boolean): Found {
        val c = shell.activity
        val all = index(c, "$version $hidden ${Soundtracks.prefs(c).getBoolean("hide_hacks", false)} ${Soundtracks.prefs(c).getBoolean("db_names", true)}", hidden)
        val words = Words(text)
        fun <T> best(l: List<T>, fit: (Int) -> Int): List<T> = l.indices.map { it to fit(it) }.filter { it.second >= 0 }.sortedBy { it.second }.map { l[it.first] }
        val rows = all.games.filter { !it.inside }.map { it.a }.groupBy { it.system }.map { (id, l) -> consoleRow(shell, id, l) }.filter { it.tunes > 0 }.sortedBy { it.name.lowercase() }
        val consoles = best(rows) { i -> rows[i].let { r -> words.fit(fold(r.name)).let { f -> if (f >= 0) f else if (words.fit(fold(r.name + " " + r.maker + " " + CALLED[r.id].orEmpty())) >= 0) 4 else -1 } } }
        // (A hack, another copy or a game inside only when the game it is shown with isn't found by its own name.)
        val games = best(all.games) { i -> words.fit(all.gameNames[i]).let { f -> if (f >= 0 && all.games[i].inside) 4 else f } }.distinctBy { it.a.id }
        val places = ArrayList<Int>(); val fits = ArrayList<Int>()
        for (i in all.names.indices) { val f = words.fit(all.names[i], all.from[i]); if (f >= 0) { places += i; fits += f } }
        val tracks = places.indices.sortedBy { fits[it] }.map { all.ids[places[it]] }
        val db = Soundtracks.db(c)
        val lists = db.lists()
        val favourites = db.favorites().filter { !it.hidden }
        val everyList = (if (favourites.isEmpty()) emptyList() else listOf(SongList(SoundtrackPages.FAVOURITES, tr("Favourites"), favourites.size, favourites.sumOf { it.seconds }))) + lists
        return Found(text, consoles, games, tracks, db.songs(tracks.take(first(tracks.size, FEW_TRACKS))), best(everyList) { words.fit(fold(everyList[it].name)) }).also { last = it }
    }

    // ---- searched before --------------------------------------------------------------------------------------------

    private const val KEPT = 12
    fun recent(c: Context): List<String> = Soundtracks.prefs(c).getString("searches", "").orEmpty().split('\n').filter { it.isNotBlank() }
    fun keep(c: Context, text: String) {
        val t = text.trim().replace('\n', ' ')
        if (t.length >= 2) Soundtracks.prefs(c).edit().putString("searches", (listOf(t) + recent(c).filter { !it.equals(t, ignoreCase = true) }).take(KEPT).joinToString("\n")).apply()
    }
    fun forget(c: Context) { Soundtracks.prefs(c).edit().remove("searches").apply() }
}

/** The kinds of things found, as the page shows all of one ([SoundSearch.Found]). */
private const val CONSOLES = 1
private const val GAMES = 2
private const val TRACKS = 3
private const val LISTS = 4

/**
 * Search: a line to type in, and under it what is found while typing: consoles, games, tracks, playlists, the first few of each with
 * the rest behind "Show all". Nothing typed: what was searched for before. A long press ticks games and tracks, to do something
 * with all of them at once.
 */
@Composable
fun SoundtrackSearchScreen(shell: Shell) {
    val c = shell.activity
    val v by Soundtracks.version.collectAsState()
    val scope = rememberCoroutineScope()
    val keys = LocalSoftwareKeyboardController.current
    val field = remember { FocusRequester() }
    var typed by rememberSaveable(stateSaver = TextFieldValue.Saver) { mutableStateOf(TextFieldValue("")) }
    // One kind only, all of it (0: the first few of each).
    var only by rememberSaveable { mutableIntStateOf(0) }
    // The row with the highlight, where one comes back to.
    var at by rememberSaveable { mutableStateOf<String?>(null) }
    var opened by rememberSaveable { mutableStateOf(false) }
    var recent by remember { mutableStateOf(SoundSearch.recent(c)) }
    val hidden = SoundtrackPages.showHidden
    val asked = typed.text.trim()
    val found by produceState(SoundSearch.last?.takeIf { it.text == asked }, asked, v, hidden) {
        if (asked.isEmpty()) { value = null; return@produceState }
        // (The words stand and only the music changed, as during a scan: no hurry.)
        delay(if (value?.text == asked) 400 else 90)
        value = withContext(Dispatchers.Default) { SoundSearch.find(shell, asked, v, hidden) }
    }
    val ticks = SoundSearch.ticks
    LaunchedEffect(Unit) { if (!opened) { opened = true; ticks.end(); delay(80); runCatching { field.requestFocus() } } }
    fun search(text: String) { typed = TextFieldValue(text, TextRange(text.length)); only = 0; at = null }
    fun used() { keys?.hide(); SoundSearch.keep(c, asked); recent = SoundSearch.recent(c) }
    fun go(key: String, to: Screen) { at = key; used(); shell.open(to) }
    BackHandler(enabled = only != 0) { only = 0 }

    // ---- what is ticked: games and tracks together
    BackHandler(enabled = ticks.on && only == 0) { ticks.end() }
    DisposableEffect(ticks.on) { SoundtrackPages.selecting = ticks.on; onDispose { SoundtrackPages.selecting = false } }
    var tickMenu by remember { mutableStateOf(false) }
    var menu by remember { mutableStateOf<Soundtrack?>(null) }
    var moving by remember { mutableStateOf<List<Song>?>(null) }
    // For a playlist: the games, and the songs beside them.
    var listFor by remember { mutableStateOf<Pair<List<Long>, List<Long>>?>(null) }
    var naming by remember { mutableStateOf<Pair<List<Long>, List<Long>>?>(null) }
    fun albums(ids: Iterable<Long>) = Soundtracks.db(c).let { db -> ids.mapNotNull { db.album(it) } }
    fun withTicked(then: suspend (List<Soundtrack>, List<Long>) -> Unit) {
        val games = ticks.games; val songs = ticks.songs.value.orEmpty().toList()
        if (games.isEmpty() && songs.isEmpty()) { toast(c, tr("Select some games or tracks first")); return }
        ticks.end()
        scope.launch { then(withContext(Dispatchers.IO) { albums(games) }, songs) }
    }
    fun export() = withTicked { games, songs ->
        if (songs.isEmpty()) exportGames(c, games)
        else Export.songs(withContext(Dispatchers.IO) { SoundSearch.ticked(c, canExport(games), songs, true) })
    }
    fun hide(games: List<Soundtrack>, songs: List<Long>) {
        scope.launch {
            val hide = withContext(Dispatchers.IO) {
                val db = Soundtracks.db(c)
                val ids = games.flatMap { db.group(it.id) }.map { it.id }.toSet()
                // (A game takes its songs along: shown again one day, it comes back with all of them.)
                val rest = db.songs(songs).filter { it.album !in ids }
                val hide = games.any { !it.hidden } || rest.any { !it.hidden }
                db.setAlbumsHidden(ids, hide); db.setHidden(rest, hide)
                hide
            }
            Soundtracks.changed(); SoundtrackPlayer.reread()
            toast(c, if (hide) tr("Hidden. Start → Show hidden tracks brings them back.") else tr("Shown again"))
        }
    }
    fun addTo(what: Pair<List<Long>, List<Long>>, list: (SoundtrackDb) -> Pair<Long, String>) {
        ticks.end()
        scope.launch {
            val r = withContext(Dispatchers.IO) {
                val ids = SoundSearch.ticked(c, albums(what.first), what.second, false).map { it.id }
                if (ids.isEmpty()) null else Soundtracks.db(c).let { db -> list(db).let { (id, name) -> db.addToList(id, ids) to name } }
            }
            Soundtracks.changed()
            toast(c, if (r == null) tr("No music in these") else trPlural(r.first, "{1} song added to {2}", "{1} songs added to {2}", r.first, r.second))
        }
    }
    // (Only while hidden ones are shown can all that is ticked be hidden already.)
    val allHidden by produceState(false, ticks.games, ticks.songs.value, v, hidden) {
        val games = ticks.games; val songs = ticks.songs.value.orEmpty()
        value = hidden && games.size + songs.size > 0 && withContext(Dispatchers.IO) { albums(games).all { it.hidden } && Soundtracks.db(c).songs(songs.toList()).all { it.hidden } }
    }
    val actions = buildList<Pair<String, () -> Unit>> {
        val songs = ticks.songs.value.orEmpty()
        add(tr("Export") to { export() })
        if (songs.isEmpty() && ticks.games.isNotEmpty()) add(tr("Rescan") to { withTicked { games, _ -> rescanGames(shell, games) } })
        if (ticks.games.isEmpty() && songs.isNotEmpty()) add(tr("Move to…") to { withTicked { _, s -> moving = withContext(Dispatchers.IO) { Soundtracks.db(c).songs(s) } } })
        add((if (allHidden) tr("Show again") else tr("Hide")) to { withTicked { games, s -> hide(games, s) } })
        add(tr("Playlist") to { if (ticks.count == 0) toast(c, tr("Select some games or tracks first")) else listFor = ticks.games.toList() to songs.toList() })
    }
    // Everything of the results on the page now.
    fun onPage(): Pair<Set<Long>, Set<Long>> = found?.let { f ->
        (when (only) { 0 -> f.games.take(SoundSearch.first(f.games.size, SoundSearch.FEW)); GAMES -> f.games; else -> emptyList() }).map { it.a.id }.toSet() to
            (when (only) { 0 -> f.first.map { it.id }; TRACKS -> f.tracks; else -> emptyList() }).toSet()
    } ?: (emptySet<Long>() to emptySet())
    val allTicked = ticks.on && ticks.count > 0 && onPage().let { (g, s) -> ticks.games.containsAll(g) && ticks.songs.value.orEmpty().containsAll(s) }
    val all: Pair<String, () -> Unit> = (if (allTicked) tr("Unselect all") else tr("Select all")) to {
        if (allTicked) { ticks.games = emptySet(); ticks.songs.value = emptySet() }
        else onPage().let { (g, s) -> ticks.games += g; ticks.songs.value = ticks.songs.value.orEmpty() + s }
    }
    // Select with a controller: what to do with the ticked ones, or the game's menu. (A song's own the list of songs has.)
    SideEffect {
        ticks.onSelect = {
            val row = at.orEmpty()
            if (ticks.on) tickMenu = true
            else if (row.startsWith("game:")) menu = found?.games?.firstOrNull { "game:" + it.a.id == row }?.a
            ticks.on || !row.startsWith("song:")
        }
    }
    if (tickMenu) ChoiceDialog(tr("{1} selected", ticks.count), actions + listOf(all, tr("Done") to { ticks.end() })) { tickMenu = false }
    menu?.let { a ->
        fun songs(then: (List<Song>) -> Unit) {
            scope.launch { val l = withContext(Dispatchers.IO) { Soundtracks.db(c).musicOf(listOf(a.id), jingles = a.music == 0) }; if (l.isNotEmpty()) then(l) }
        }
        ChoiceDialog(a.title, buildList {
            if (a.tunes > 0) {
                add(tr("Play") to { songs { SoundtrackPlayer.play(c, it, 0, a.title, mix = false) } })
                add(tr("Shuffle") to { songs { SoundtrackPlayer.play(c, it, 0, a.title, mix = true) } })
            }
            add(tr("Open") to { shell.open(Screen.Soundtrack(albumId = a.id)) })
            if (a.tunes > 0) add(tr("Add to a playlist") to { listFor = listOf(a.id) to emptyList() })
            add(tr("Export") to { exportGames(c, listOf(a)) })
            add(tr("Rescan") to { rescanGames(shell, listOf(a)) })
            add((if (a.hidden) tr("Show again") else tr("Hide")) to { hide(listOf(a), emptyList()) })
            add(tr("Select") to { if (a.id !in ticks.games) ticks.game(a.id) })
        }) { menu = null }
    }
    moving?.let { l -> MoveDialog(c, scope, l) { moving = null } }
    listFor?.let { what ->
        val lists = remember { Soundtracks.db(c).lists() }
        ChoiceDialog(tr("Add to a playlist"), listOf<Pair<String, () -> Unit>>(tr("＋ New playlist") to { naming = what }) + lists.map { p ->
            (p.name + "  ·  " + songsText(p.count)) to { addTo(what) { p.id to p.name } }
        }) { listFor = null }
    }
    naming?.let { what ->
        NameDialog(tr("New playlist"), newListName(), onDone = { n -> naming = null; if (n.isNotBlank()) addTo(what) { it.createList(n) to n.trim() } }, onCancel = { naming = null })
    }
    ScreenMenu(shell, tr("Search")) {
        buildList {
            add(NavItem("Show hidden tracks", checked = hidden, action = { SoundtrackPages.showHidden = !hidden }))
            if (recent.isNotEmpty()) add(NavItem("Clear recent searches", action = { SoundSearch.forget(c); recent = emptyList() }))
            add(NavItem("Settings", icon = Icons.Outlined.Settings, action = { shell.open(Screen.SoundtrackSettings) }))
        }
    }
    // The keyboard goes when the list is moved.
    val scrolling = remember(keys) {
        object : NestedScrollConnection {
            override fun onPreScroll(available: Offset, source: NestedScrollSource): Offset {
                if (source == NestedScrollSource.UserInput && available.y != 0f) keys?.hide()
                return Offset.Zero
            }
        }
    }
    val ime = WindowInsets.ime
    val density = LocalDensity.current
    val typing by remember(ime, density) { derivedStateOf { ime.getBottom(density) > 0 } }
    val holder = rememberSaveableStateHolder()
    SoundPage {
        Column(Modifier.fillMaxSize().imePadding().swallowX().onPreviewKeyEvent { e ->
            // (While ticking X exports, on whatever row.)
            if (e.nativeKeyEvent.keyCode == AKey.KEYCODE_BUTTON_X && ticks.on) { if (e.type == KeyEventType.KeyUp) export(); return@onPreviewKeyEvent true }
            if (e.nativeKeyEvent.keyCode != AKey.KEYCODE_BUTTON_Y) return@onPreviewKeyEvent false
            if (e.type == KeyEventType.KeyUp && SoundtrackPlayer.now != null) shell.open(Screen.NowPlaying)
            true
        }) {
            TopBar(tr("Search"), shell::back)
            SearchLine(typed, field, onDone = { used() }) { t -> if (t.text != typed.text) { only = 0; at = null }; typed = t }
            if (ticks.on) TickBar(ticks.count, all, actions + (if (ticks.games.size == 1 && ticks.count == 1) listOf("⋯" to {
                val id = ticks.games.first(); ticks.end()
                scope.launch { menu = withContext(Dispatchers.IO) { albums(listOf(id)) }.firstOrNull() }; Unit
            }) else emptyList()), back = only != 0) { ticks.end() }
            Box(Modifier.weight(1f).fillMaxWidth().nestedScroll(scrolling)) {
                val f = found
                if (asked.isEmpty()) Recent(recent, onUp = { field.requestFocus() }, onPick = { search(it); used() }) { SoundSearch.forget(c); recent = emptyList() }
                else if (f == null) Text(tr("Looking…"), Modifier.padding(20.dp))
                else if (f.none) { if (f.text == asked) Text(tr("Nothing found for “{1}”", asked), Modifier.padding(20.dp), color = MaterialTheme.colorScheme.onSurfaceVariant) }
                else holder.SaveableStateProvider("$only ${f.text}") {
                    val name = tr("Search: {1}", f.text)
                    // A song plays, and the other songs that were found after it.
                    fun play(s: Song) {
                        used()
                        scope.launch {
                            val all = withContext(Dispatchers.IO) { Soundtracks.db(c).songs(f.tracks) }
                            SoundtrackPlayer.play(c, all, all.indexOfFirst { it.id == s.id }.coerceAtLeast(0), name)
                        }
                    }
                    val few = only == 0
                    val firstKey = when { few && f.consoles.isNotEmpty() || only == CONSOLES -> "console:" + f.consoles.first().id
                        few && f.games.isNotEmpty() || only == GAMES -> "game:" + f.games.first().a.id
                        few && f.tracks.isNotEmpty() || only == TRACKS -> "song:" + f.tracks.first()
                        else -> "list:" + f.lists.first().id }
                    fun LazyListScope.consoles(n: Int) {
                        if (f.consoles.isEmpty()) return
                        head(tr("Consoles"), f.consoles.size, "consoles")
                        items(f.consoles.take(n), key = { "console:" + it.id }) { r -> ConsoleLine(r, at == "console:" + r.id, { at = "console:" + r.id }) { go("console:" + r.id, Screen.SoundtrackConsole(r.id)) } }
                        if (f.consoles.size > n) more(f.consoles.size, "consoles") { only = CONSOLES }
                    }
                    fun LazyListScope.games(n: Int) {
                        if (f.games.isEmpty()) return
                        head(tr("Games"), f.games.size, "games")
                        items(f.games.take(n), key = { "game:" + it.a.id }) { g ->
                            GameLine(shell, g, at == "game:" + g.a.id, { at = "game:" + g.a.id }, if (ticks.on) g.a.id in ticks.games else null,
                                onLong = { at = "game:" + g.a.id; keys?.hide(); ticks.game(g.a.id) }) { if (ticks.on) ticks.game(g.a.id) else go("game:" + g.a.id, Screen.Soundtrack(albumId = g.a.id)) }
                        }
                        if (f.games.size > n) more(f.games.size, "games") { only = GAMES }
                    }
                    fun LazyListScope.lists(n: Int) {
                        if (f.lists.isEmpty()) return
                        head(tr("Playlists"), f.lists.size, "lists")
                        items(f.lists.take(n), key = { "list:" + it.id }) { l ->
                            Box(Modifier.startHere(at == "list:" + l.id).onFocusChanged { if (it.hasFocus) at = "list:" + l.id }) {
                                SettingRow(l.name, songsText(l.count) + (if (l.count > 0) "  ·  " + lengthText(l.seconds) else "")) { go("list:" + l.id, Screen.SongList(l.id)) }
                            }
                        }
                        if (f.lists.size > n) more(f.lists.size, "lists") { only = LISTS }
                    }
                    val every by produceState(emptyList<Song>(), f, only) { if (only == TRACKS) value = withContext(Dispatchers.IO) { Soundtracks.db(c).songs(f.tracks) } }
                    // (Up from the first row goes back to the words: a list of its own would go round to its end.)
                    Box(Modifier.fillMaxSize().onPreviewKeyEvent { e ->
                        if (e.nativeKeyEvent.keyCode != AKey.KEYCODE_DPAD_UP || at != firstKey) return@onPreviewKeyEvent false
                        if (e.type == KeyEventType.KeyDown) field.requestFocus()
                        true
                    }) {
                        SongListBody(shell, if (few) f.first else if (only == TRACKS) every else emptyList(), name, Modifier.fillMaxSize(), showGame = true,
                            before = {
                                if (few || only == CONSOLES) consoles(if (few) SoundSearch.first(f.consoles.size, SoundSearch.FEW) else Int.MAX_VALUE)
                                if (few || only == GAMES) games(if (few) SoundSearch.first(f.games.size, SoundSearch.FEW) else Int.MAX_VALUE)
                                if ((few || only == TRACKS) && f.tracks.isNotEmpty()) head(tr("Tracks"), f.tracks.size, "tracks")
                            },
                            after = {
                                if (few && f.tracks.size > f.first.size) more(f.tracks.size, "tracks") { only = TRACKS }
                                if (few || only == LISTS) lists(if (few) SoundSearch.first(f.lists.size, SoundSearch.FEW) else Int.MAX_VALUE)
                            },
                            begin = at?.startsWith("song:") == true, onFocused = { at = "song:$it" }, onPlay = ::play, ticks = ticks)
                    }
                }
            }
            if (!typing) MiniPlayer(shell)
        }
    }
}

/** The line to type in. With a controller A opens the keyboard. */
@Composable
private fun SearchLine(text: TextFieldValue, field: FocusRequester, onDone: () -> Unit, onChange: (TextFieldValue) -> Unit) {
    val scheme = MaterialTheme.colorScheme
    val shape = lookShape(23.dp)
    val style = withinHeight(MaterialTheme.typography.bodyLarge, 30.dp)
    var on by remember { mutableStateOf(false) }
    val focus = LocalFocusManager.current
    val keys = LocalSoftwareKeyboardController.current
    Row(Modifier.fillMaxWidth().padding(horizontal = 12.dp, vertical = 4.dp).height(46.dp).clip(shape).background(scheme.surfaceContainerHigh)
        .border(if (on) 2.dp else 1.dp, if (on) scheme.primary else scheme.outlineVariant, shape).padding(start = 14.dp, end = 4.dp), verticalAlignment = Alignment.CenterVertically) {
        Icon(Icons.Outlined.Search, null, Modifier.size(20.dp), tint = scheme.onSurfaceVariant)
        Box(Modifier.weight(1f).padding(horizontal = 10.dp), contentAlignment = Alignment.CenterStart) {
            if (text.text.isEmpty()) Text(tr("Consoles, games, tracks, playlists"), style = style, color = scheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
            BasicTextField(text, onChange, Modifier.fillMaxWidth().focusRequester(field).padField().onFocusChanged { on = it.isFocused }.onPreviewKeyEvent { e ->
                // (Down goes to what was found, up to the buttons over it: a text field keeps both to itself.)
                val to = when (e.nativeKeyEvent.keyCode) { AKey.KEYCODE_DPAD_DOWN -> FocusDirection.Down; AKey.KEYCODE_DPAD_UP -> FocusDirection.Up; else -> return@onPreviewKeyEvent false }
                if (e.type == KeyEventType.KeyDown) { keys?.hide(); focus.moveFocus(to) }
                true
            }, singleLine = true,
                textStyle = style.copy(color = scheme.onSurface), cursorBrush = SolidColor(scheme.primary),
                keyboardOptions = KeyboardOptions(imeAction = ImeAction.Search), keyboardActions = KeyboardActions(onSearch = { onDone() }))
        }
        if (text.text.isNotEmpty()) Icon(Icons.Outlined.Close, tr("Clear"), Modifier.size(38.dp).clip(CircleShape).focusProperties { canFocus = false }
            .clickable { onChange(TextFieldValue("")); runCatching { field.requestFocus() } }.padding(9.dp), tint = scheme.onSurfaceVariant)
    }
}

/** Over each kind of things found: what they are, and how many. */
private fun LazyListScope.head(name: String, n: Int, key: String) = item(key = "head $key") {
    Text(cased(name) + "  ·  " + NumberFormat.getIntegerInstance().format(n), Modifier.fillMaxWidth().padding(start = 10.dp, end = 10.dp, top = 14.dp, bottom = 4.dp),
        style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.Bold, color = MaterialTheme.colorScheme.primary, maxLines = 1)
}

/** Under the first few: the rest. */
private fun LazyListScope.more(n: Int, key: String, open: () -> Unit) = item(key = "more $key") {
    val shape = lookShape()
    Text(tr("Show all ({1})", NumberFormat.getIntegerInstance().format(n)), Modifier.fillMaxWidth().focusRing(shape, zoom = false).clip(shape).clickable(onClick = open).padding(horizontal = 10.dp, vertical = 11.dp),
        style = MaterialTheme.typography.labelLarge, color = MaterialTheme.colorScheme.primary, maxLines = 1)
}

/** A game that was found. [ticked]: whether it is, while things are being ticked (null otherwise). */
@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun GameLine(shell: Shell, g: SoundSearch.GameHit, start: Boolean, onFocus: () -> Unit, ticked: Boolean?, onLong: () -> Unit, onClick: () -> Unit) {
    val shape = lookShape()
    val a = g.a
    Row(Modifier.fillMaxWidth().startHere(start).focusRing(shape, zoom = false).onFocusChanged { if (it.isFocused) onFocus() }.clip(shape)
        .then(if (ticked == true) Modifier.background(MaterialTheme.colorScheme.primary.copy(alpha = 0.16f)) else Modifier).combinedClickable(onLongClick = onLong, onClick = onClick)
        .padding(horizontal = 8.dp, vertical = 6.dp), verticalAlignment = Alignment.CenterVertically) {
        Box {
            SoundtrackCover(a, Modifier.size(46.dp), lookShape(6.dp))
            if (ticked != null) Box(Modifier.align(Alignment.Center).size(26.dp).clip(CircleShape).background(Color.Black.copy(alpha = 0.55f)), contentAlignment = Alignment.Center) {
                if (ticked) Icon(Icons.Filled.CheckCircle, tr("Selected"), Modifier.size(26.dp), tint = MaterialTheme.colorScheme.primary)
            }
        }
        Column(Modifier.weight(1f).padding(start = 12.dp)) {
            Text(cased(g.name), style = MaterialTheme.typography.bodyLarge, fontWeight = FontWeight.SemiBold, maxLines = 1, overflow = TextOverflow.Ellipsis)
            Text(cased(listOf(consoleName(shell, a.system), if (g.inside) tr("with {1}", a.title) else if (a.music > 0) songsText(a.music) else if (a.jingles > 0) jinglesText(a.jingles)
                else trPlural(a.sounds, "{1} sound", "{1} sounds", a.sounds)).joinToString("  ·  ")),
                style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
        }
    }
}

/** What was searched for before, the last first. */
@Composable
private fun Recent(searches: List<String>, onUp: () -> Unit, onPick: (String) -> Unit, onForget: () -> Unit) {
    if (searches.isEmpty()) { Text(tr("Type a few letters of a name."), Modifier.padding(20.dp), color = MaterialTheme.colorScheme.onSurfaceVariant); return }
    var first by remember { mutableStateOf(false) }
    val shape = lookShape()
    WrapColumn(Modifier.fillMaxSize().onPreviewKeyEvent { e ->
        if (e.nativeKeyEvent.keyCode != AKey.KEYCODE_DPAD_UP || !first) return@onPreviewKeyEvent false
        if (e.type == KeyEventType.KeyDown) onUp()
        true
    }, contentPadding = PaddingValues(start = 12.dp, end = 12.dp, bottom = 16.dp)) {
        item(key = "head recent") {
            Text(cased(tr("Recent searches")), Modifier.padding(start = 10.dp, top = 14.dp, bottom = 4.dp), style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.Bold, color = MaterialTheme.colorScheme.primary)
        }
        items(searches, key = { "recent $it" }) { s ->
            Row(Modifier.fillMaxWidth().focusRing(shape, zoom = false).onFocusChanged { if (it.isFocused) first = s == searches.first() else if (s == searches.first()) first = false }.clip(shape)
                .clickable { onPick(s) }.padding(horizontal = 10.dp, vertical = 11.dp), verticalAlignment = Alignment.CenterVertically) {
                Icon(Icons.Outlined.Search, null, Modifier.size(18.dp), tint = MaterialTheme.colorScheme.onSurfaceVariant)
                Text(s, Modifier.weight(1f).padding(start = 12.dp), style = MaterialTheme.typography.bodyLarge, maxLines = 1, overflow = TextOverflow.Ellipsis)
            }
        }
        item(key = "forget") {
            Text(tr("Clear recent searches"), Modifier.padding(top = 6.dp).fillMaxWidth().focusRing(shape, zoom = false).clip(shape).clickable(onClick = onForget).padding(horizontal = 10.dp, vertical = 11.dp),
                style = MaterialTheme.typography.labelLarge, color = MaterialTheme.colorScheme.primary)
        }
    }
}
