package app.retrotracks

import androidx.compose.foundation.basicMarquee
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.automirrored.outlined.ArrowBack
import androidx.compose.material.icons.outlined.MoreVert
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.composed
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.semantics.disabled
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp

// Rows, bars and dialogs.

/**
 * A clear ring and a slight zoom on whatever the D-pad or a controller has selected (TV, gamepads).
 * Put it before clickable so it sees the focus.
 */
fun Modifier.focusRing(shape: androidx.compose.ui.graphics.Shape? = null, zoom: Boolean = true, /** Off: the row shows the highlight its own way. */ ring: Boolean = true): Modifier = composed {
    var focused by remember { mutableStateOf(false) }
    val colour = MaterialTheme.colorScheme.primary
    val s = shape ?: RoundedCornerShape(12.dp)
    // Anything with the ring remembers itself by its place on the screen, so Back can put the highlight back on it.
    val memory = LocalRingMemory.current
    val place = androidx.compose.runtime.currentCompositeKeyHash
    this.then(memory?.invoke("#$place") ?: Modifier)
        .onFocusChanged { focused = it.isFocused || it.hasFocus }
        .graphicsLayer { val z = if (focused && zoom) 1.05f else 1f; scaleX = z; scaleY = z }
        .border(if (focused && ring) 3.dp else 0.dp, if (focused && ring) colour else Color.Transparent, s)
}

/**
 * One setting as a row: its [title] in bold with what it is in small writing under it, the whole row pressed to open
 * or change it; [value] (its current choice, or what pressing does) on the right, else an arrow.
 */
@Composable
fun SettingRow(title: String, summary: String? = null, value: String? = null, enabled: Boolean = true, onClick: () -> Unit) {
    val shape = RoundedCornerShape(10.dp)
    androidx.compose.foundation.layout.BoxWithConstraints(Modifier.fillMaxWidth()) {
    val cap = maxWidth * 0.45f
    Row(Modifier.fillMaxWidth().rememberedRow(title).focusRing(shape, zoom = false).clip(shape)
        // Greyed, not skipped: a row that went off under the highlight (its job started) dropped it.
        .then(if (enabled) Modifier else Modifier.semantics { disabled() }).clickable { if (enabled) onClick() }
        .padding(horizontal = 10.dp, vertical = 9.dp), verticalAlignment = Alignment.CenterVertically) {
        Column(Modifier.weight(1f)) {
            Text(tr(title), style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.Bold,
                color = MaterialTheme.colorScheme.onSurface.copy(alpha = if (enabled) 1f else 0.5f))
            if (!summary.isNullOrEmpty()) Text(tr(summary), style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 3, overflow = TextOverflow.Ellipsis)
        }
        // The value never takes more than ~45% of the row (the title keeps its room); a long one scrolls round.
        Text(tr(value ?: "›"), style = if (value == null) MaterialTheme.typography.titleLarge else MaterialTheme.typography.labelLarge,
            color = if (value == null) MaterialTheme.colorScheme.onSurfaceVariant else MaterialTheme.colorScheme.primary,
            maxLines = 1, softWrap = false, modifier = Modifier.padding(start = 12.dp).widthIn(max = cap)
                .basicMarquee(iterations = Int.MAX_VALUE, repeatDelayMillis = 1500))
    }
    }
}

/** A heading over a group of settings rows. */
@Composable
fun SettingsGroup(title: String) {
    Text(tr(title).uppercase(), style = MaterialTheme.typography.labelMedium, fontWeight = FontWeight.SemiBold,
        color = MaterialTheme.colorScheme.primary, modifier = Modifier.padding(start = 10.dp, top = 18.dp, bottom = 4.dp))
}

/**
 * A screen's slim header: back arrow, title, the screen's icon [actions], then ⋯ (the Start menu: sort, filters,
 * settings... the same as Start on a controller).
 */
@Composable
fun TopBar(title: String, onBack: (() -> Unit)?, /** A second, smaller line (console looks only). */ sub: String? = null, actions: @Composable () -> Unit = {}) {
    LocalConsoleTheme.current?.let { ConsoleHead(it, title, sub, onBack, actions); return }
    val shell = LocalShell.current
    val pad = LocalPadMode.current
    Row(Modifier.fillMaxWidth().height(46.dp).padding(horizontal = 4.dp),
        verticalAlignment = Alignment.CenterVertically) {
        // With a controller B goes back: no arrow to land on.
        if (onBack != null && !pad) BarIcon(androidx.compose.material.icons.Icons.AutoMirrored.Outlined.ArrowBack, tr("Back"), onClick = onBack)
        else Spacer(Modifier.width(if (pad) 14.dp else 8.dp))
        Text(tr(title), style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.SemiBold, maxLines = 1,
            overflow = TextOverflow.Ellipsis, modifier = Modifier.weight(1f).padding(horizontal = 6.dp))
        actions()
        if (shell?.menuProvider != null) BarIcon(androidx.compose.material.icons.Icons.Outlined.MoreVert, tr("Menu (Start)")) { shell.menuOpen = true }
    }
}

/** A small icon button for top bars; [on] tints it (a filter that is on, a favourite). */
@Composable
fun BarIcon(icon: androidx.compose.ui.graphics.vector.ImageVector, label: String, modifier: Modifier = Modifier,
            on: Boolean = false, onClick: () -> Unit) {
    // With a controller the icons step aside: Start's menu (and the buttons in the hints) do the same.
    if (LocalPadMode.current) return
    androidx.compose.material3.IconButton(onClick = onClick,
        modifier = modifier.size(40.dp).focusRing(androidx.compose.foundation.shape.CircleShape)) {
        androidx.compose.material3.Icon(icon, label, Modifier.size(22.dp),
            tint = if (on) MaterialTheme.colorScheme.primary else androidx.compose.material3.LocalContentColor.current)
    }
}

@Composable
fun NameDialog(title: String, initial: String, onDone: (String) -> Unit, onCancel: () -> Unit) {
    var text by remember { mutableStateOf(androidx.compose.ui.text.input.TextFieldValue(initial, androidx.compose.ui.text.TextRange(initial.length))) }
    // With a controller the highlight starts on OK when there's a name already; A on the name opens the keyboard.
    // (The in-game menu doesn't set LocalPadMode: keys in use show as the window not being in touch mode.)
    val view = androidx.compose.ui.platform.LocalView.current
    val keys = LocalPadMode.current || remember { !view.isInTouchMode }
    val pad = keys && initial.isNotBlank()
    val ok = remember { androidx.compose.ui.focus.FocusRequester() }
    if (pad) androidx.compose.runtime.LaunchedEffect(Unit) { kotlinx.coroutines.delay(150); runCatching { ok.requestFocus() } }
    androidx.compose.runtime.CompositionLocalProvider(LocalPadMode provides keys) {
    AlertDialog(onDismissRequest = onCancel, title = { Text(tr(title)) },
        text = { OutlinedTextField(text, { text = it }, singleLine = true, placeholder = { Text(tr("Name")) }, modifier = Modifier.padField()) },
        confirmButton = { TextButton(onClick = { onDone(text.text) }, enabled = text.text.isNotBlank(),
            modifier = Modifier.focusRequester(ok).focusRing(RoundedCornerShape(20.dp), zoom = false)) { Text(tr("OK")) } },
        dismissButton = { TextButton(onClick = onCancel, modifier = Modifier.focusRing(RoundedCornerShape(20.dp), zoom = false)) { Text(tr("Cancel")) } })
    }
}

/**
 * Asks before something that can't be undone in one step. The highlight starts on [no] (the safe answer) with a
 * controller; B, Back or a tap outside is [no] too.
 */
@Composable
fun ConfirmDialog(title: String, text: String, yes: String, no: String, onYes: () -> Unit, onNo: () -> Unit, /** Back, or a tap beside it. */ onAway: () -> Unit = onNo, /** A controller's highlight starts on "yes". */ yesFirst: Boolean = false) {
    val view = androidx.compose.ui.platform.LocalView.current
    val keys = LocalPadMode.current || remember { !view.isInTouchMode }
    val safe = remember { androidx.compose.ui.focus.FocusRequester() }
    if (keys) androidx.compose.runtime.LaunchedEffect(Unit) { kotlinx.coroutines.delay(150); runCatching { safe.requestFocus() } }
    androidx.compose.runtime.CompositionLocalProvider(LocalPadMode provides keys) {
    val on = Modifier.focusRequester(safe)
    AlertDialog(onDismissRequest = onAway, title = { Text(tr(title)) }, text = { Text(tr(text)) },
        confirmButton = { TextButton(onClick = onYes, modifier = (if (yesFirst) on else Modifier).focusRing(RoundedCornerShape(20.dp), zoom = false)) { Text(tr(yes)) } },
        dismissButton = { TextButton(onClick = onNo, modifier = (if (yesFirst) Modifier else on).focusRing(RoundedCornerShape(20.dp), zoom = false)) { Text(tr(no)) } })
    }
}

@Composable
fun SectionTitle(text: String, modifier: Modifier = Modifier) {
    Text(tr(text), style = MaterialTheme.typography.labelLarge, color = MaterialTheme.colorScheme.primary,
        modifier = modifier.padding(start = 20.dp, top = 18.dp, bottom = 6.dp))
}

fun bytesText(b: Long): String = when {
    b >= 1L shl 30 -> "%.1f GB".format(b / (1L shl 30).toDouble())
    b >= 1L shl 20 -> "%.0f MB".format(b / (1L shl 20).toDouble())
    b >= 1L shl 10 -> "%.0f KB".format(b / 1024.0)
    else -> "$b bytes"
}
