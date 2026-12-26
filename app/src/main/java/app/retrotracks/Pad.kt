package app.retrotracks

import android.view.KeyEvent as AKey
import androidx.compose.foundation.clickable
import androidx.compose.foundation.focusGroup
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.width
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.composed
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.launch

// Lists and highlights for a controller.

/**
 * A controller is in use (or the library is on a big screen): the top bars' back arrow and icon buttons step aside
 * (B goes back; Start's menu has everything the icons do), so the highlight only lands on what matters.
 */
val LocalPadMode = androidx.compose.runtime.compositionLocalOf { false }

/** A LazyColumn that wraps round instantly for the D-pad ([wrapFocus] with its own list state). */
@Composable
fun WrapColumn(
    modifier: Modifier = Modifier,
    state: androidx.compose.foundation.lazy.LazyListState = rememberListPlace(),
    contentPadding: androidx.compose.foundation.layout.PaddingValues = androidx.compose.foundation.layout.PaddingValues(0.dp),
    verticalArrangement: Arrangement.Vertical = Arrangement.Top,
    horizontalAlignment: androidx.compose.ui.Alignment.Horizontal = androidx.compose.ui.Alignment.Start,
    /** The bar at the right edge ([ListBar]). */
    bar: Boolean = true,
    content: androidx.compose.foundation.lazy.LazyListScope.() -> Unit,
) {
    val start = LocalStartFocus.current
    val pad = LocalPadMode.current
    val mine = remember { (pad && start != null && !start.taken).also { if (it) start?.taken = true } }
    var first: Modifier = Modifier
    if (mine) {
        val req = remember { androidx.compose.ui.focus.FocusRequester() }
        val has = remember { booleanArrayOf(false) }
        first = Modifier.onFocusChanged { has[0] = it.hasFocus }.focusRequester(req)
        androidx.compose.runtime.LaunchedEffect(Unit) {
            // Until it has stayed there for a few frames (a page still filling in can let it go again).
            var held = 0
            repeat(120) {
                androidx.compose.runtime.withFrameNanos { }
                if (has[0]) { if (++held > 8) return@LaunchedEffect }
                else { held = 0; runCatching { req.requestFocus(androidx.compose.ui.focus.FocusDirection.Down) } }
            }
        }
    }
    androidx.compose.foundation.layout.Box(modifier) {
        androidx.compose.foundation.lazy.LazyColumn(first.wrapFocus(state), state = state,
            contentPadding = contentPadding, verticalArrangement = verticalArrangement, horizontalAlignment = horizontalAlignment,
            content = content)
        if (bar) ListBar(state)
    }
}

/**
 * Lists wrap round for the D-pad: down on the last row goes to the first, up on the first to the last (left / right
 * for a row with [vertical] false). Always the list's two ends as it is now (never a remembered row, so rows coming
 * and going can't send it somewhere else), and always at once: with the list's [state] the list jumps to its other
 * end without scrolling through, then the end row takes the highlight. A held key stops at the end; a fresh press
 * goes round.
 */
fun Modifier.wrapFocus(state: androidx.compose.foundation.lazy.LazyListState? = null, vertical: Boolean = true): Modifier = composed {
    val fm = androidx.compose.ui.platform.LocalFocusManager.current
    var inside by remember { androidx.compose.runtime.mutableStateOf(false) }
    val scope = androidx.compose.runtime.rememberCoroutineScope()
    val group = remember { androidx.compose.ui.focus.FocusRequester() }
    var busy by remember { androidx.compose.runtime.mutableStateOf(false) }
    this.onFocusChanged { inside = it.hasFocus }.onPreviewKeyEvent { e ->
        if (e.type != androidx.compose.ui.input.key.KeyEventType.KeyDown) return@onPreviewKeyEvent false
        if (busy) return@onPreviewKeyEvent true
        if (!inside) return@onPreviewKeyEvent false
        val code = e.nativeKeyEvent.keyCode
        val (fwd, back) = if (vertical) androidx.compose.ui.focus.FocusDirection.Down to androidx.compose.ui.focus.FocusDirection.Up
            else androidx.compose.ui.focus.FocusDirection.Right to androidx.compose.ui.focus.FocusDirection.Left
        val dir = when (code) {
            (if (vertical) android.view.KeyEvent.KEYCODE_DPAD_DOWN else android.view.KeyEvent.KEYCODE_DPAD_RIGHT) -> fwd
            (if (vertical) android.view.KeyEvent.KEYCODE_DPAD_UP else android.view.KeyEvent.KEYCODE_DPAD_LEFT) -> back
            else -> return@onPreviewKeyEvent false
        }
        val other = if (dir == fwd) back else fwd
        val moved = fm.moveFocus(dir)
        if (moved && inside) return@onPreviewKeyEvent true
        if (moved) fm.moveFocus(other)  // left the list: back in
        if (e.nativeKeyEvent.repeatCount > 0) return@onPreviewKeyEvent true
        val toStart = other == back
        // Into the list from the end it's going to: the top-left row (start) or the bottom-right one (end).
        val enter = if (toStart) fwd else back
        // Entering a group always lands on its first (top-left) row: for the end, from there down to the last row,
        // all of it on screen by then so nothing scrolls on the way.
        fun toLast() {
            var steps = 0
            while (steps++ < 80) {
                if (!fm.moveFocus(dir.let { if (toStart) back else fwd })) break
                if (!inside) { fm.moveFocus(if (toStart) fwd else back); break }
            }
        }
        if (state == null) {
            // Not a lazy list: everything's laid out already.
            if (toStart) runCatching { group.requestFocus(enter) }
            else { runCatching { group.requestFocus(enter) }; toLast() }
            return@onPreviewKeyEvent true
        }
        busy = true
        scope.launch {
            try {
                if (toStart) state.scrollToItem(0) else state.scrollToItem(maxOf(0, state.layoutInfo.totalItemsCount - 1), 100000)
                for (frame in 0 until 6) {
                    androidx.compose.runtime.withFrameNanos { }
                    val info = state.layoutInfo
                    val there = if (toStart) !state.canScrollBackward else !state.canScrollForward
                    if (!there) { if (toStart) state.scrollToItem(0) else state.scrollToItem(maxOf(0, info.totalItemsCount - 1), 100000); continue }
                    if (runCatching { group.requestFocus(enter) }.getOrDefault(false)) {
                        if (!toStart) {
                            toLast()
                            // Its first row was brought fully into sight on the way in, which pushes the last one half out: down to the end again.
                            for (again in 0 until 3) {
                                androidx.compose.runtime.withFrameNanos { }
                                if (state.canScrollForward) state.scrollToItem(maxOf(0, state.layoutInfo.totalItemsCount - 1), 100000)
                            }
                        }
                        break
                    }
                }
            } finally { busy = false }
        }
        true
    }.focusRequester(group).focusGroup()
}

/**
 * A text field with a controller: the highlight can rest on it without the on-screen keyboard popping up; A opens the
 * keyboard (it works with the D-pad too). With touch, nothing changes.
 */
fun Modifier.padField(): Modifier = composed {
    if (!LocalPadMode.current) return@composed this
    val kb = androidx.compose.ui.platform.LocalSoftwareKeyboardController.current
    val scope = androidx.compose.runtime.rememberCoroutineScope()
    var armed by androidx.compose.runtime.remember { androidx.compose.runtime.mutableStateOf(false) }
    this.onFocusChanged { f ->
        if (!f.isFocused) armed = false
        else if (!armed) scope.launch { kotlinx.coroutines.delay(60); kb?.hide() }
    }.onPreviewKeyEvent { e ->
        val ok = e.nativeKeyEvent.keyCode in setOf(AKey.KEYCODE_DPAD_CENTER, AKey.KEYCODE_ENTER, AKey.KEYCODE_BUTTON_A)
        if (!armed && ok) {
            if (e.type == androidx.compose.ui.input.key.KeyEventType.KeyUp) { armed = true; kb?.show() }
            true
        } else false
    }
}

@Composable
fun Modifier.rememberedRow(key: String): Modifier = LocalRowMemory.current?.let { this.then(it(key)) } ?: this

/** In the game menu: a row's memory (the highlighted row is kept, and the highlight goes back to it when the menu opens
 *  again in the same game session). Elsewhere nothing. Put before the row's clickable. */
val LocalRowMemory = androidx.compose.runtime.staticCompositionLocalOf<((String) -> Modifier)?> { null }

/** In Retro Tracks's own screens (not the game menu): anything with the highlight ring remembers itself too, by its
 *  place on the screen ([focusRing]). */
val LocalRingMemory = androidx.compose.runtime.staticCompositionLocalOf<((String) -> Modifier)?> { null }

/** A settings page just opened: the first list on it takes the highlight ([WrapColumn]), once. */
class StartFocus { var taken = false }

val LocalStartFocus = androidx.compose.runtime.staticCompositionLocalOf<StartFocus?> { null }

/** Scrolls to [index]: a short glide when it's near, a jump when it's far (a wrap round never scrolls through). */
suspend fun androidx.compose.foundation.lazy.LazyListState.glideTo(index: Int) {
    val vis = layoutInfo.visibleItemsInfo
    if (vis.isNotEmpty() && index >= vis.first().index - 2 && index <= vis.last().index + 2) animateScrollToItem(index)
    else scrollToItem(index)
}

suspend fun androidx.compose.foundation.lazy.grid.LazyGridState.glideTo(index: Int) {
    val vis = layoutInfo.visibleItemsInfo
    if (vis.isNotEmpty() && index >= vis.first().index - 8 && index <= vis.last().index + 8) animateScrollToItem(index)
    else scrollToItem(index)
}

/**
 * The right stick scrolls whatever page is on show (settings, the game page...), as a mouse wheel would: pages
 * with nothing to highlight further down can still be read to the end with a controller.
 */
class StickScroll(private val activity: android.app.Activity) {
    private val handler = android.os.Handler(android.os.Looper.getMainLooper())
    private var v = 0f
    private val tick = object : Runnable {
        override fun run() {
            if (kotlin.math.abs(v) < DEAD) return
            val s = (kotlin.math.abs(v) - DEAD) / (1f - DEAD)
            inject(-kotlin.math.sign(v) * (0.04f + 0.30f * s * s))
            handler.postDelayed(this, 16)
        }
    }

    /** Hands a joystick event's right stick to the scrolling (never takes the event: returns nothing). */
    fun feed(ev: android.view.MotionEvent) {
        if (ev.source and android.view.InputDevice.SOURCE_JOYSTICK != android.view.InputDevice.SOURCE_JOYSTICK) return
        val rz = ev.getAxisValue(android.view.MotionEvent.AXIS_RZ)
        val ry = ev.getAxisValue(android.view.MotionEvent.AXIS_RY)
        val was = kotlin.math.abs(v) >= DEAD
        v = if (kotlin.math.abs(rz) >= kotlin.math.abs(ry)) rz else ry
        if (!was && kotlin.math.abs(v) >= DEAD) { handler.removeCallbacks(tick); handler.post(tick) }
    }

    fun stop() { v = 0f; handler.removeCallbacks(tick) }

    private fun inject(amount: Float) {
        val root = activity.window?.decorView ?: return
        val props = arrayOf(android.view.MotionEvent.PointerProperties().apply { id = 0; toolType = android.view.MotionEvent.TOOL_TYPE_MOUSE })
        val coords = arrayOf(android.view.MotionEvent.PointerCoords().apply {
            x = root.width / 2f; y = root.height / 2f
            setAxisValue(android.view.MotionEvent.AXIS_VSCROLL, amount)
        })
        val now = android.os.SystemClock.uptimeMillis()
        val e = android.view.MotionEvent.obtain(now, now, android.view.MotionEvent.ACTION_SCROLL, 1, props, coords, 0, 0, 1f, 1f,
            0, 0, android.view.InputDevice.SOURCE_MOUSE, 0)
        runCatching { root.dispatchGenericMotionEvent(e) }
        e.recycle()
    }

    private companion object { const val DEAD = 0.25f }
}
