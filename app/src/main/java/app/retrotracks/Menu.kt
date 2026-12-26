package app.retrotracks

import android.view.KeyEvent as AKey
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.outlined.KeyboardArrowRight
import androidx.compose.material.icons.outlined.Check
import androidx.compose.material.icons.outlined.Search
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp

// The menu of the screen on show (⋯, or Start on a controller).

/**
 * One row of the Start menu: an [action], or a list of [children] (a choice) opened in the same popup.
 * [checked] marks a choice's current option or a toggle's state; [value] is shown on the right.
 * A top-level row with [keepOpen] (toggles) leaves the menu open.
 */
class NavItem(
    val label: String,
    val value: String? = null,
    val icon: ImageVector? = null,
    val checked: Boolean? = null,
    val keepOpen: Boolean = false,
    val children: (() -> List<NavItem>)? = null,
    val action: (() -> Unit)? = null,
    /** A choice: left / right step to the previous / next value right on the row. */
    val cycle: ((Int) -> Unit)? = null,
)

/** A choice between [options]: shows the current one, opens the list, picks one. */
fun <T> navChoice(label: String, options: List<T>, current: T, name: (T) -> String, icon: ImageVector? = null,
                  onPick: (T) -> Unit) = NavItem(label, value = name(current), icon = icon, children = {
    options.map { o -> NavItem(name(o), checked = o == current, action = { onPick(o) }) }
}, cycle = { step -> if (options.isNotEmpty()) onPick(options[(options.indexOf(current).coerceAtLeast(0) + step).mod(options.size)]) })

/** The menu the screen on show offers (set with [ScreenMenu]); the app adds its own rows below. */
val LocalShell = staticCompositionLocalOf<Shell?> { null }

/**
 * Gives the Start menu (and the top bar's ⋯) this screen's rows. [items] is read each time the menu opens, so it
 * always shows the current sort, filters and choices.
 */
@Composable
fun ScreenMenu(shell: Shell, title: String, lean: Boolean = false, items: () -> List<NavItem>) {
    val latest by rememberUpdatedState(items)
    DisposableEffect(shell, title, lean) {
        val provider: () -> List<NavItem> = { latest() }
        shell.menuProvider = provider
        shell.menuTitle = title
        shell.menuLean = lean
        onDispose { if (shell.menuProvider === provider) { shell.menuProvider = null; shell.menuTitle = null; shell.menuLean = false } }
    }
}

/**
 * The Start menu (ES-DE style): a centred list, up / down to choose (wrapping), A or right to pick or open a
 * choice, B or left to go back a level, Start to close. Selection moves by index, not by focus search, so up and
 * down always go to the next row.
 */
@Composable
fun StartMenu(shell: Shell, title: String, root: () -> List<NavItem>, onClose: () -> Unit) {
    class Level(val title: String, val items: () -> List<NavItem>, val sub: Boolean, start: Int) {
        var pick by mutableIntStateOf(start)
    }
    val levels = remember { mutableStateListOf(Level(title.uppercase(), root, false, 0)) }
    var tick by remember { mutableIntStateOf(0) }
    val level = levels.last()
    val items = remember(levels.size, tick) { level.items() }
    // Each level keeps its own row (back from a choice returns to it); a choice opens on its current option.
    if (level.pick > items.lastIndex) level.pick = items.lastIndex.coerceAtLeast(0)
    val list = rememberLazyListState()
    LaunchedEffect(level.pick, levels.size) {
        val visible = list.layoutInfo.visibleItemsInfo
        if (visible.none { it.index == level.pick } || visible.firstOrNull { it.index == level.pick }?.let {
                it.offset < 0 || it.offset + it.size > list.layoutInfo.viewportEndOffset } == true)
            list.glideTo((level.pick - 2).coerceAtLeast(0))
    }

    fun back() { if (levels.size > 1) levels.removeAt(levels.lastIndex) else onClose() }
    fun choose(i: Int) {
        val it = items.getOrNull(i) ?: return
        val kids = it.children
        when {
            kids != null -> levels += Level(it.label.uppercase(), kids, true,
                kids().indexOfFirst { k -> k.checked == true }.coerceAtLeast(0))
            // On/off rows stay put (also on a page of their own); a choice on a page goes back after.
            it.keepOpen -> { it.action?.invoke(); tick++ }
            // A plain action on a sub-page (Search, Jump to a letter, a screen): the menu closes first, so whatever
            // it opens is on its own (never under the menu).
            level.sub && it.checked == null -> { onClose(); it.action?.invoke() }
            // On a page of choices: back to the menu after picking; a row that opened another screen closes the menu.
            level.sub -> {
                val before = shell.stack.size to shell.screen
                it.action?.invoke()
                if (shell.stack.size to shell.screen != before) onClose() else { levels.removeAt(levels.lastIndex); tick++ }
            }
            else -> { onClose(); it.action?.invoke() }
        }
    }
    BackHandler { back() }

    // Keys come straight from the activity (not through focus), so whatever was highlighted underneath stays
    // highlighted when the menu closes.
    val onKey: (AKey) -> Boolean = keys@{ k ->
            if (k.action != AKey.ACTION_DOWN) return@keys true
            when (k.keyCode) {
                AKey.KEYCODE_DPAD_UP -> if (items.isNotEmpty()) level.pick = (level.pick - 1 + items.size) % items.size
                AKey.KEYCODE_DPAD_DOWN -> if (items.isNotEmpty()) level.pick = (level.pick + 1) % items.size
                AKey.KEYCODE_BUTTON_L1, AKey.KEYCODE_PAGE_UP -> level.pick = (level.pick - 6).coerceAtLeast(0)
                AKey.KEYCODE_BUTTON_R1, AKey.KEYCODE_PAGE_DOWN -> level.pick = (level.pick + 6).coerceAtMost(items.lastIndex)
                AKey.KEYCODE_BUTTON_A, AKey.KEYCODE_DPAD_CENTER, AKey.KEYCODE_ENTER ->
                    if (k.repeatCount == 0) choose(level.pick)
                // On a choice, left / right change it right there; elsewhere right opens and left goes back.
                AKey.KEYCODE_DPAD_RIGHT -> items.getOrNull(level.pick).let { it2 ->
                    if (it2?.cycle != null) { it2.cycle.invoke(1); tick++ }
                    else if (k.repeatCount == 0 && it2?.children != null) choose(level.pick)
                }
                AKey.KEYCODE_DPAD_LEFT -> items.getOrNull(level.pick).let { it2 ->
                    if (it2?.cycle != null && !level.sub) { it2.cycle.invoke(-1); tick++ } else if (k.repeatCount == 0) back()
                }
                AKey.KEYCODE_BUTTON_B, AKey.KEYCODE_BACK, AKey.KEYCODE_ESCAPE ->
                    if (k.repeatCount == 0) back()
                AKey.KEYCODE_BUTTON_START, AKey.KEYCODE_MENU -> if (k.repeatCount == 0) onClose()
                else -> {}
            }
            true
        }
    val latestKey by rememberUpdatedState(onKey)
    DisposableEffect(Unit) {
        val handler: (AKey) -> Boolean = { latestKey(it) }
        shell.menuKeys = handler
        onDispose { if (shell.menuKeys === handler) shell.menuKeys = null }
    }
    Box(Modifier.fillMaxSize().background(Color.Black.copy(alpha = 0.55f)).clickable(onClick = onClose),
        contentAlignment = Alignment.Center) {
        Surface(shape = RoundedCornerShape(18.dp), color = MaterialTheme.colorScheme.surfaceContainerHigh,
            modifier = Modifier.padding(16.dp).widthIn(min = 280.dp, max = 460.dp).heightIn(max = 560.dp)
                .clickable(enabled = false) {}) {
            Column {
                Row(Modifier.fillMaxWidth().padding(horizontal = 14.dp, vertical = 10.dp),
                    verticalAlignment = Alignment.CenterVertically) {
                    if (levels.size > 1) Text("‹", Modifier.clickable { back() }.padding(end = 10.dp),
                        style = MaterialTheme.typography.titleLarge)
                    Text(level.title, Modifier.weight(1f), style = MaterialTheme.typography.titleMedium,
                        fontWeight = FontWeight.Bold, maxLines = 1, overflow = TextOverflow.Ellipsis)
                }
                HorizontalDivider()
                LazyColumn(state = list, modifier = Modifier.weight(1f, fill = false)) {
                    itemsIndexed(items) { i, it ->
                        val on = i == level.pick
                        Row(Modifier.fillMaxWidth()
                            .background(if (on) MaterialTheme.colorScheme.primary.copy(alpha = 0.22f) else Color.Transparent)
                            .clickable { level.pick = i; choose(i) }.padding(horizontal = 14.dp, vertical = 9.dp),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                            if (it.icon != null) Icon(it.icon, null, Modifier.size(20.dp))
                            Text(tr(it.label), Modifier.weight(1f), style = MaterialTheme.typography.bodyLarge,
                                fontWeight = if (on) FontWeight.SemiBold else FontWeight.Normal, maxLines = 1,
                                overflow = TextOverflow.Ellipsis)
                            it.value?.let { v ->
                                Text(tr(v), style = MaterialTheme.typography.bodyMedium, maxLines = 1,
                                    color = MaterialTheme.colorScheme.onSurfaceVariant, overflow = TextOverflow.Ellipsis,
                                    modifier = Modifier.widthIn(max = 170.dp))
                            }
                            when {
                                it.children != null -> Icon(Icons.AutoMirrored.Outlined.KeyboardArrowRight, null, Modifier.size(18.dp))
                                it.checked == true -> Icon(Icons.Outlined.Check, null, Modifier.size(18.dp),
                                    tint = MaterialTheme.colorScheme.primary)
                            }
                        }
                    }
                }
                if (LocalPadMode.current) HorizontalDivider()
                if (LocalPadMode.current) Text(tr("▲▼ choose  ·  ◀▶ change  ·  A select  ·  B back  ·  Start close"), Modifier.fillMaxWidth().padding(10.dp, 6.dp),
                    style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
        }
    }
}
