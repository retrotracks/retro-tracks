package app.retrotracks

import android.app.Application
import android.content.Intent
import android.os.Bundle
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import androidx.activity.ComponentActivity
import androidx.activity.compose.BackHandler
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.displayCutoutPadding
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.systemBarsPadding
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.SideEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveableStateHolder
import androidx.compose.runtime.setValue
import androidx.compose.runtime.withFrameNanos
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusDirection
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.luminance
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.platform.LocalFocusManager
import androidx.core.view.WindowCompat

class RetroTracksApp : Application() {
    override fun onCreate() {
        super.onCreate()
        Jobs.watchCrashes(this)
        Jobs.begin(this)
        Look.load(this)
        SoundLook.load(this)
    }
}

sealed interface Screen {
    data object Soundtracks : Screen
    data class SoundtrackConsole(val system: String) : Screen
    data class Soundtrack(val gameId: Long? = null, val albumId: Long? = null) : Screen
    data class SongList(val id: Long) : Screen
    data object SoundtrackSearch : Screen
    data object NowPlaying : Screen
    data object SoundtrackSettings : Screen
    data object SoundtrackScan : Screen
    data object SoundUpdates : Screen
    data object Scrape : Screen
    data object Account : Screen
    data object Visualizers : Screen
    data object Folders : Screen
    data object KeyFiles : Screen
    data object About : Screen
    data object Data : Screen
    data class DataList(val kind: String) : Screen
    data object Bin : Screen
    data class Licence(val name: String) : Screen
}

/** What the pages share: where the user is, the library, and the menu of the page on show. */
class Shell(val activity: ComponentActivity, val library: Library) {
    val stack = mutableStateListOf<Screen>(Screen.Soundtracks)
    val systems: List<ConsoleEntry> = Catalogue.load(activity)
    /** Goes up when the app comes to the front again. */
    var resumeTick by mutableIntStateOf(0)
    var menuOpen by mutableStateOf(false)
    var menuProvider: (() -> List<NavItem>)? by mutableStateOf(null)
    var menuTitle: String? by mutableStateOf(null)
    var menuLean by mutableStateOf(false)
    /** While the menu is open every key goes to it. */
    var menuKeys: ((KeyEvent) -> Boolean)? = null

    val db get() = library.db
    val screen get() = stack.last()
    fun system(id: String): ConsoleEntry? = systems.firstOrNull { it.id == id }
    fun open(screen: Screen) { if (stack.last() != screen) stack.add(screen) }
    fun back() { if (stack.size > 1) stack.removeAt(stack.lastIndex) }
    fun home() { while (stack.size > 1) stack.removeAt(stack.lastIndex) }
}

fun consoleName(shell: Shell, system: String) = shell.system(system)?.name ?: system

/** The pages whose list takes the highlight as they open. */
private fun isSettingsPage(s: Screen) = s == Screen.SoundtrackSettings || s == Screen.SoundtrackScan || s == Screen.SoundUpdates || s == Screen.Visualizers || s == Screen.Folders ||
    s == Screen.KeyFiles || s == Screen.About || s == Screen.Scrape || s == Screen.Account ||
    s == Screen.Data

/** The current page's own use of Select. */
object PadSelect { var handler: (() -> Unit)? = null }

class MainActivity : ComponentActivity() {
    private lateinit var shell: Shell
    private var started by mutableStateOf(false)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        val library = Library.get(this)
        shell = Shell(this, library)
        started = Soundtracks.prefs(this).getBoolean("started", false)
        // The games are those of the last time the folders were read: when a scan was asked for, or the folders were changed.
        if (started) { library.afterUpdate(this); HomeFiles.begin(this) }
        // (Where the app's folder is comes first: what is in it from before is taken in then.)
        else SoundTracker.wait(this, true)
        opened(intent)
        setContent {
            RetroTracksTheme {
                val dark = Look.dark
                // (Android can take the leave to read files back: then every song would just "not play".)
                val may = remember(shell.resumeTick) { mayRead() }
                var later by remember { mutableStateOf(false) }
                // A page in a console's look (Settings → Look), or in the app's own colours.
                val look = if (started) SoundLook.of(pageConsole(shell, shell.screen)) else null
                val light = look?.let { Color(it.ink).luminance() < 0.4f } ?: !dark
                SideEffect { WindowCompat.getInsetsController(window, window.decorView).apply { isAppearanceLightStatusBars = light; isAppearanceLightNavigationBars = light } }
                CompositionLocalProvider(LocalShell provides shell, LocalPadMode provides padInUse) {
                    ConsoleThemed(look) { Surface(Modifier.fillMaxSize(), color = MaterialTheme.colorScheme.background, contentColor = MaterialTheme.colorScheme.onBackground) {
                        look?.let { ThemeBackdrop(it, Modifier.fillMaxSize()) }
                        Column(Modifier.systemBarsPadding().displayCutoutPadding()) {
                            Box(Modifier.weight(1f)) {
                                if (!started) StartPage(shell) {
                                    Soundtracks.prefs(this@MainActivity).edit().putBoolean("started", true).apply()
                                    started = true
                                    SoundTracker.wait(this@MainActivity, false)
                                    HomeFiles.begin(this@MainActivity)
                                } else if (!may && !later) {
                                    AccessPage(shell) { later = true }
                                } else {
                                    BackHandler(enabled = shell.stack.size > 1) { shell.back() }
                                    OptionPickerHost { Screens() }
                                    if (shell.menuOpen) StartMenu(shell, shell.menuTitle ?: tr("Menu"), root = {
                                        (shell.menuProvider?.invoke() ?: emptyList()).distinctBy { it.label }
                                    }) { shell.menuOpen = false }
                                    ExportHost()
                                    DataMoveHost()
                                    UpdateOffer(shell)
                                }
                            }
                            if (padInUse && started) HintBar(shell.screen, Modifier.onGloballyPositioned { hintTop = it.localToWindow(Offset.Zero).y }) { pressHint(it) }
                        }
                        if (Look.crt) CrtOverlay(Modifier.fillMaxSize())
                    } }
                }
            }
        }
    }

    override fun onNewIntent(intent: Intent) { super.onNewIntent(intent); opened(intent) }

    /** From the player's notification: Now playing, or the list. */
    private fun opened(intent: Intent?) {
        when (intent?.getStringExtra("open")) {
            "nowplaying" -> if (shell.screen != Screen.NowPlaying) shell.open(Screen.NowPlaying)
            "soundtracks" -> shell.home()
            "favouritesongs" -> shell.open(Screen.SongList(SoundtrackPages.FAVOURITES))
        }
        intent?.removeExtra("open")
    }

    override fun onStart() { super.onStart(); SoundtrackPlayer.seen(true) }
    override fun onStop() { super.onStop(); SoundtrackPlayer.seen(false) }

    override fun onResume() {
        super.onResume()
        shell.resumeTick++
        HomeFiles.look(this)
    }

    // ---- pages, and the way back ------------------------------------------------------------------------------------

    private val rowFocus = HashMap<String, FocusRequester>()
    private val lastRow = HashMap<String, String>()
    private val holding = HashSet<String>()
    private var shownDepth = 1
    private var shownTop = ""
    private var screenFocused = false

    @Composable
    private fun Screens() {
        // Every page on the way back keeps its state (where its lists were, its tab), so Back returns to the same place.
        val holder = rememberSaveableStateHolder()
        val keys = shell.stack.mapIndexed { i, s -> "$i/$s" }
        val known = remember { HashSet<String>() }
        LaunchedEffect(keys) {
            (known - keys.toSet()).forEach(holder::removeState)
            known.clear(); known.addAll(keys)
        }
        val top = keys.last()
        shownTop = top
        // With a controller: which row had the highlight, so Back puts it there again.
        val rowMemory: (String) -> Modifier = remember(top) {
            { key ->
                val id = "$top\t$key"
                Modifier.focusRequester(rowFocus.getOrPut(id) { FocusRequester() }).onFocusChanged {
                    if (it.isFocused) { lastRow[top] = key; holding.add(id) }
                    else if (holding.remove(id) && shownTop == top && lastRow[top] == key) lastRow.remove(top)
                }
            }
        }
        val start = remember(top) { if (keys.size > shownDepth && isSettingsPage(shell.screen)) StartFocus() else null }
        val focus = LocalFocusManager.current
        val pad = LocalPadMode.current
        LaunchedEffect(top) {
            if (start == null || !pad) return@LaunchedEffect
            repeat(40) { withFrameNanos { } }
            if (!start.taken && !screenFocused) runCatching { focus.moveFocus(FocusDirection.Next) }
        }
        LaunchedEffect(top) {
            val back = keys.size < shownDepth
            shownDepth = keys.size
            val live = keys.toSet()
            lastRow.keys.retainAll(live)
            rowFocus.keys.retainAll { it.substringBefore('\t') in live }
            holding.retainAll { it.substringBefore('\t') in live }
            if (!back) return@LaunchedEffect
            val row = lastRow[top]?.let { rowFocus["$top\t$it"] } ?: return@LaunchedEffect
            repeat(200) {
                withFrameNanos { }
                if (screenFocused) return@LaunchedEffect
                if (runCatching { row.requestFocus() }.getOrDefault(false)) return@LaunchedEffect
            }
        }
        Box(Modifier.onFocusChanged { screenFocused = it.hasFocus }) {
            holder.SaveableStateProvider(top) {
                CompositionLocalProvider(LocalRowMemory provides rowMemory, LocalRingMemory provides rowMemory, LocalStartFocus provides start) {
                    when (val s = shell.screen) {
                        Screen.Soundtracks -> SoundtracksScreen(shell)
                        is Screen.SoundtrackConsole -> SoundtrackConsoleScreen(shell, s.system)
                        is Screen.Soundtrack -> SoundtrackScreen(shell, s.gameId, s.albumId)
                        is Screen.SongList -> SongListScreen(shell, s.id)
                        Screen.SoundtrackSearch -> SoundtrackSearchScreen(shell)
                        Screen.NowPlaying -> NowPlayingScreen(shell)
                        Screen.SoundtrackSettings -> SoundtrackSettingsScreen(shell)
                        Screen.SoundtrackScan -> SoundtrackScanScreen(shell)
                        Screen.SoundUpdates -> SoundUpdatesScreen(shell)
                        Screen.Scrape -> ScrapeScreen(shell)
                        Screen.Account -> AccountScreen(shell)
                        Screen.Visualizers -> VisualizerSettingsScreen(shell)
                        Screen.Folders -> FoldersScreen(shell)
                        Screen.KeyFiles -> KeyFilesScreen(shell)
                        Screen.About -> AboutScreen(shell)
                        Screen.Data -> DataScreen(shell)
                        is Screen.DataList -> DataListScreen(shell, s.kind)
                        Screen.Bin -> BinScreen(shell)
                        is Screen.Licence -> LicenceScreen(shell, s.name)
                    }
                }
            }
        }
    }

    // ---- a controller -----------------------------------------------------------------------------------------------

    /** A controller (not touch) was used last: the highlight and the button hints show. */
    private var padInUse by mutableStateOf(false)
    private var hintTop = Float.MAX_VALUE
    private val menuKeysDown = HashSet<Int>()
    private val stick by lazy { StickScroll(this) }

    private fun KeyEvent.isFromPad() = source and InputDevice.SOURCE_GAMEPAD == InputDevice.SOURCE_GAMEPAD ||
        source and InputDevice.SOURCE_JOYSTICK == InputDevice.SOURCE_JOYSTICK || source and InputDevice.SOURCE_DPAD == InputDevice.SOURCE_DPAD

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        val code = event.keyCode
        if (code == KeyEvent.KEYCODE_VOLUME_UP || code == KeyEvent.KEYCODE_VOLUME_DOWN || code == KeyEvent.KEYCODE_VOLUME_MUTE) return super.dispatchKeyEvent(event)
        if (event.isFromPad()) padInUse = true
        if ((code == KeyEvent.KEYCODE_BUTTON_L2 || code == KeyEvent.KEYCODE_BUTTON_R2) && event.flags and KeyEvent.FLAG_SOFT_KEYBOARD == 0) triggerKeyPads += event.deviceId
        // The menu takes every key while it is open; a key let go after it closed is still the menu's.
        if (shell.menuOpen) {
            if (event.action == KeyEvent.ACTION_DOWN) menuKeysDown += code else menuKeysDown -= code
            shell.menuKeys?.invoke(event); return true
        }
        if (event.action == KeyEvent.ACTION_UP && menuKeysDown.remove(code)) return true
        val up = event.action == KeyEvent.ACTION_UP && !event.isCanceled
        when (code) {
            KeyEvent.KEYCODE_BUTTON_SELECT -> { if (up) PadSelect.handler?.invoke(); return true }
            KeyEvent.KEYCODE_BUTTON_START, KeyEvent.KEYCODE_MENU -> {
                if (super.dispatchKeyEvent(event)) return true
                if (started && shell.menuProvider != null && event.action == KeyEvent.ACTION_DOWN && event.repeatCount == 0) shell.menuOpen = true
                return true
            }
            KeyEvent.KEYCODE_BUTTON_B, KeyEvent.KEYCODE_BACK, KeyEvent.KEYCODE_ESCAPE -> {
                if (OptionPicker.open != null) { if (up) OptionPicker.close(); return true }
                if (code != KeyEvent.KEYCODE_BACK || event.isFromPad()) { if (up) onBackPressedDispatcher.onBackPressed(); return true }
            }
            KeyEvent.KEYCODE_BUTTON_Y -> {
                if (super.dispatchKeyEvent(event)) return true
                // (Also when nothing on the page has the highlight, as after a touch.)
                if (up && started && SoundtrackPlayer.now != null) {
                    if (shell.screen == Screen.NowPlaying) SoundtrackPlayer.setShuffle(this, !SoundtrackPlayer.shuffle) else shell.open(Screen.NowPlaying)
                }
                return true
            }
            // A presses, as a remote's middle button does.
            KeyEvent.KEYCODE_BUTTON_A -> return super.dispatchKeyEvent(KeyEvent(event.downTime, event.eventTime, event.action, KeyEvent.KEYCODE_DPAD_CENTER, event.repeatCount,
                event.metaState, event.deviceId, event.scanCode, event.flags, event.source))
        }
        return super.dispatchKeyEvent(event)
    }

    /** Controllers whose triggers send the L2 / R2 buttons themselves. */
    private val triggerKeyPads = HashSet<Int>()
    private val triggerDown = BooleanArray(2)

    override fun dispatchGenericMotionEvent(ev: MotionEvent): Boolean {
        if (ev.source and InputDevice.SOURCE_JOYSTICK == InputDevice.SOURCE_JOYSTICK && ev.deviceId !in triggerKeyPads) {
            // Many controllers send their triggers as an amount only: past half way they count as pressed.
            val values = floatArrayOf(maxOf(ev.getAxisValue(MotionEvent.AXIS_LTRIGGER), ev.getAxisValue(MotionEvent.AXIS_BRAKE)),
                maxOf(ev.getAxisValue(MotionEvent.AXIS_RTRIGGER), ev.getAxisValue(MotionEvent.AXIS_GAS)))
            for (i in 0..1) {
                val down = if (triggerDown[i]) values[i] > 0.3f else values[i] > 0.55f
                if (down == triggerDown[i]) continue
                triggerDown[i] = down
                val now = android.os.SystemClock.uptimeMillis()
                val made = KeyEvent(now, now, if (down) KeyEvent.ACTION_DOWN else KeyEvent.ACTION_UP, if (i == 0) KeyEvent.KEYCODE_BUTTON_L2 else KeyEvent.KEYCODE_BUTTON_R2, 0, 0,
                    ev.deviceId, 0, KeyEvent.FLAG_SOFT_KEYBOARD, InputDevice.SOURCE_GAMEPAD)
                window.decorView.postDelayed({ if (ev.deviceId !in triggerKeyPads) dispatchKeyEvent(made) }, 30)
            }
        }
        stick.feed(ev)
        return super.dispatchGenericMotionEvent(ev)
    }

    override fun dispatchTouchEvent(ev: MotionEvent): Boolean {
        if (padInUse && ev.actionMasked == MotionEvent.ACTION_DOWN && ev.y < hintTop) padInUse = false
        return super.dispatchTouchEvent(ev)
    }

    /** A tapped hint does what pressing that button would. */
    private fun pressHint(button: String) {
        fun key(code: Int) { kotlin.concurrent.thread(name = "hint-key") { runCatching { android.app.Instrumentation().sendKeyDownUpSync(code) } } }
        when (button) {
            "A" -> key(KeyEvent.KEYCODE_DPAD_CENTER)
            "B" -> onBackPressedDispatcher.onBackPressed()
            "X" -> key(KeyEvent.KEYCODE_BUTTON_X)
            "Y" -> key(KeyEvent.KEYCODE_BUTTON_Y)
            "LB" -> key(KeyEvent.KEYCODE_BUTTON_L1)
            "RB" -> key(KeyEvent.KEYCODE_BUTTON_R1)
            "LT" -> key(KeyEvent.KEYCODE_BUTTON_L2)
            "RT" -> key(KeyEvent.KEYCODE_BUTTON_R2)
            "Start" -> if (shell.menuProvider != null) shell.menuOpen = true
            "Select" -> PadSelect.handler?.invoke()
        }
    }
}
