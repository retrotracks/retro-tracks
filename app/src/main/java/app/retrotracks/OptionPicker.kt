package app.retrotracks

import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.draw.alpha
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.key.Key
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.key
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.foundation.basicMarquee

/**
 * Every setting with a few values to choose from opens a page of its own (no drop-downs): the setting's title and its
 * values, the current one ticked. Choosing one (A / tap) sets it and goes back to the setting it came from; B goes back
 * unchanged. One page at a time, shown by the [OptionPickerHost] of the screen on show.
 */
object OptionPicker {
    class Request(
        val title: String,
        val note: String?,
        val values: List<Pair<String, String>>,
        val current: String?,
        val onPick: (String) -> Unit,
        /** The setting's row: the highlight goes back to it. */
        val back: FocusRequester?,
        /** The default value: shown in bold. */
        val default: String? = null,
        /** Draws a value its own way (a look in its own colours) instead of as a line of text. */
        val dress: (@Composable (String, String) -> Unit)? = null,
    )

    var open by mutableStateOf<Request?>(null)
        private set

    fun show(r: Request) { open = r }

    /** Closes the page (B); true when one was open. */
    fun close(): Boolean {
        val r = open ?: return false
        open = null
        r.back?.let { runCatching { it.requestFocus() } }
        return true
    }

    fun pick(value: String) {
        val r = open ?: return
        open = null
        r.onPick(value)
        r.back?.let { runCatching { it.requestFocus() } }
    }
}

/** Draws the open option page over [content] (the screen's settings stay underneath, keeping their place). */
@Composable
fun OptionPickerHost(content: @Composable () -> Unit) {
    Box(Modifier.fillMaxSize()) {
        content()
        val r = OptionPicker.open
        if (r != null) {
            BackHandler { OptionPicker.close() }
            OptionPage(r)
        }
    }
}

@Composable
private fun OptionPage(r: OptionPicker.Request) {
    val first = remember(r) { FocusRequester() }
    val start = r.values.indexOfFirst { it.first == r.current }.coerceAtLeast(0)
    val list = rememberLazyListState(initialFirstVisibleItemIndex = (start - 3).coerceAtLeast(0))
    LaunchedEffect(r) { kotlinx.coroutines.delay(30); runCatching { first.requestFocus() } }
    Box(Modifier.fillMaxSize().background(MaterialTheme.colorScheme.background.copy(alpha = 0.97f))
        // The page keeps the highlight: left / right and moving past either end do nothing.
        .onPreviewKeyEvent { e ->
            e.type == KeyEventType.KeyDown && (e.key == Key.DirectionLeft || e.key == Key.DirectionRight)
        }
        .clickable(interactionSource = remember { androidx.compose.foundation.interaction.MutableInteractionSource() }, indication = null) {}) {
        Column(Modifier.fillMaxSize().padding(horizontal = 24.dp, vertical = 12.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("‹", style = MaterialTheme.typography.titleLarge, color = MaterialTheme.colorScheme.primary,
                    modifier = Modifier.clickable { OptionPicker.close() }.padding(end = 14.dp))
                Column {
                    Text(tr(r.title), style = MaterialTheme.typography.titleLarge, fontWeight = FontWeight.SemiBold)
                    r.note?.let { Text(tr(it), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant) }
                }
            }
            HorizontalDivider(Modifier.padding(vertical = 8.dp))
            LazyColumn(state = list, contentPadding = PaddingValues(bottom = 24.dp), verticalArrangement = Arrangement.spacedBy(2.dp),
                modifier = Modifier.wrapFocus(list) then Modifier.widthIn(max = 720.dp)) {
                itemsIndexed(r.values, key = { i, v -> "$i/${v.first}" }) { i, (value, label) ->
                    val on = value == r.current
                    var focused by remember { mutableStateOf(false) }
                    Row(Modifier.fillMaxWidth()
                        .then(if (i == start) Modifier.focusRequester(first) else Modifier)
                        .onFocusChanged { focused = it.isFocused }
                        .focusRing(RoundedCornerShape(10.dp), zoom = false)
                        .background(if (focused) MaterialTheme.colorScheme.primary.copy(alpha = 0.16f) else Color.Transparent, RoundedCornerShape(10.dp))
                        .clickable { OptionPicker.pick(value) }
                        .padding(horizontal = 14.dp, vertical = 10.dp), verticalAlignment = Alignment.CenterVertically) {
                        Box(Modifier.size(22.dp), contentAlignment = Alignment.Center) {
                            if (on) Text("✓", color = MaterialTheme.colorScheme.primary, fontWeight = FontWeight.Bold)
                        }
                        val dress = r.dress
                        if (dress != null) Box(Modifier.padding(start = 12.dp)) { dress(value, tr(label)) }
                        else Text(tr(label), style = MaterialTheme.typography.bodyLarge, modifier = Modifier.padding(start = 12.dp),
                            color = if (on) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurface,
                            fontWeight = if (value == r.default) FontWeight.Bold else if (on) FontWeight.Medium else null)
                    }
                }
            }
        }
    }
}

/** How a setting with these values is shown: a switch, a carousel, or a page of its own. */
enum class ChoiceStyle { SWITCH, CAROUSEL, PAGE }

/** Up to this many values step round in the row (a carousel); more open a page where all of them show. */
const val CAROUSEL_MAX = 5

private val ON_WORDS = setOf("on", "enabled", "enable", "yes", "true")
private val OFF_WORDS = setOf("off", "disabled", "disable", "no", "false")

/** For a setting that is only on / off: (the "on" value, the "off" value); null for any other. */
fun onOffValues(values: List<Pair<String, String>>): Pair<String, String>? {
    if (values.size != 2) return null
    fun word(p: Pair<String, String>) = p.second.trim().lowercase()
    val on = values.firstOrNull { word(it) in ON_WORDS } ?: return null
    val off = values.firstOrNull { word(it) in OFF_WORDS } ?: return null
    return on.first to off.first
}

fun choiceStyle(values: List<Pair<String, String>>): ChoiceStyle = when {
    onOffValues(values) != null -> ChoiceStyle.SWITCH
    values.size in 2..CAROUSEL_MAX -> ChoiceStyle.CAROUSEL
    else -> ChoiceStyle.PAGE
}

/** ‹ or › beside a carousel's value: a tap steps; not a stop of its own for the D-pad (left / right step the row). */
@Composable
fun CarouselArrow(arrow: String, onTap: () -> Unit) {
    Text(arrow, style = MaterialTheme.typography.titleLarge, color = MaterialTheme.colorScheme.primary,
        modifier = Modifier.pointerInput(onTap) { detectTapGestures { onTap() } }.padding(horizontal = 10.dp, vertical = 2.dp))
}

/** One step through [values] from [current] (round past either end). */
private fun stepped(values: List<Pair<String, String>>, current: String?, d: Int): String? {
    if (values.size < 2) return null
    val i = values.indexOfFirst { it.first == current }
    return values[((if (i < 0) 0 else i) + d).mod(values.size)].first
}

/**
 * What a row of choices does ([choiceStyle]): on / off flips with A or a tap, left turns it off and right on; 2 to
 * [CAROUSEL_MAX] values step with A, a tap or right (left steps back), a long press opens [openPage]; more open
 * [openPage], and left / right still step.
 */
fun Modifier.choiceInput(values: List<Pair<String, String>>, current: String?, onPick: (String) -> Unit,
                         openPage: () -> Unit, enabled: Boolean = true): Modifier {
    val onOff = onOffValues(values)
    val style = choiceStyle(values)
    return this.onPreviewKeyEvent { e ->
        if (!enabled || e.type != KeyEventType.KeyDown || values.size < 2) return@onPreviewKeyEvent false
        when (e.key) {
            Key.DirectionLeft -> if (onOff != null) { if (current != onOff.second) onPick(onOff.second) } else stepped(values, current, -1)?.let(onPick)
            Key.DirectionRight -> if (onOff != null) { if (current != onOff.first) onPick(onOff.first) } else stepped(values, current, 1)?.let(onPick)
            else -> return@onPreviewKeyEvent false
        }
        true
    }.combinedClickable(enabled = enabled,
        onClick = {
            when (style) {
                ChoiceStyle.SWITCH -> onPick(if (current == onOff!!.first) onOff.second else onOff.first)
                ChoiceStyle.CAROUSEL -> stepped(values, current, 1)?.let(onPick)
                ChoiceStyle.PAGE -> openPage()
            }
        },
        onLongClick = if (style == ChoiceStyle.CAROUSEL) openPage else null)
}

/** The right of a row of choices: a switch, ‹ value ›, or the value (‹ › round it while [focused]). */
@Composable
fun ChoiceValue(values: List<Pair<String, String>>, current: String?, shown: String, cap: androidx.compose.ui.unit.Dp,
                bold: Boolean, focused: Boolean, own: Boolean, onPick: (String) -> Unit) {
    when (choiceStyle(values)) {
        ChoiceStyle.SWITCH -> {
            if (own) Text("●", color = MaterialTheme.colorScheme.primary, modifier = Modifier.padding(start = 12.dp))
            androidx.compose.material3.Switch(checked = current == onOffValues(values)!!.first, onCheckedChange = null,
                modifier = Modifier.padding(start = 12.dp))
        }
        ChoiceStyle.CAROUSEL -> Row(Modifier.padding(start = 8.dp), verticalAlignment = Alignment.CenterVertically) {
            CarouselArrow("‹") { stepped(values, current, -1)?.let(onPick) }
            CarouselValue(values.map { it.second }, shown, cap - 64.dp, bold)
            CarouselArrow("›") { stepped(values, current, 1)?.let(onPick) }
        }
        ChoiceStyle.PAGE -> ValueText((if (focused && values.size > 1) "‹  " else "") + shown + (if (focused && values.size > 1) "  ›" else ""),
            cap, bold = bold)
    }
}

/**
 * A setting with a few values, its title at the left: a switch (on / off), a carousel (2 to [CAROUSEL_MAX] values) or
 * its value with an option page of its own (more); what each does is in [choiceInput].
 */
@Composable
fun ChoiceRow(title: String, values: List<Pair<String, String>>, current: String?, modifier: Modifier = Modifier,
              note: String? = null, valueLabel: String? = null, pageNote: String? = null, inset: Boolean = true,
              default: String? = null, /** As [OptionPicker.Request.dress]. */ dress: (@Composable (String, String) -> Unit)? = null, onPick: (String) -> Unit) {
    androidx.compose.foundation.layout.BoxWithConstraints(Modifier.fillMaxWidth()) {
    val cap = maxWidth * 0.45f
    val me = remember { FocusRequester() }
    var focused by remember { mutableStateOf(false) }
    val i = values.indexOfFirst { it.first == current }
    val shown = tr(valueLabel ?: values.getOrNull(i)?.second ?: current.orEmpty())
    Row(modifier.fillMaxWidth().focusRequester(me).rememberedRow(title).onFocusChanged { focused = it.isFocused }
        .focusRing(RoundedCornerShape(8.dp), zoom = false)
        .choiceInput(values, current, onPick, { OptionPicker.show(OptionPicker.Request(title, pageNote, values, current, onPick, me, default, dress)) })
        .padding(horizontal = if (inset) 20.dp else 10.dp, vertical = 6.dp), verticalAlignment = Alignment.CenterVertically) {
        Column(Modifier.weight(1f)) {
            Text(tr(title), style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.Bold)
            note?.let { Text(tr(it), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant) }
        }
        // This game's own value (console settings in a game): "● " before it.
        ChoiceValue(values, current, shown, cap, bold = default != null && current == default, focused = focused,
            own = valueLabel?.startsWith("● ") == true, onPick = onPick)
    }
    }
}

/**
 * A setting's value at the right of its row: never more than ~45% of the row (the title keeps its room, never
 * squeezed into a column of letters); a longer value scrolls slowly round. [bold]: it's the default.
 */
/**
 * A carousel's value, as wide as its longest choice: the ‹ and › around it stay where they are while you tap through
 * them. The other choices are laid out unseen only to measure that width.
 */
@Composable
fun CarouselValue(labels: List<String>, shown: String, max: androidx.compose.ui.unit.Dp, bold: Boolean) {
    androidx.compose.foundation.layout.Box(contentAlignment = Alignment.Center) {
        labels.forEach { l ->
            Text(tr(l), style = MaterialTheme.typography.bodyMedium, maxLines = 1, softWrap = false, fontWeight = FontWeight.Bold,
                modifier = Modifier.widthIn(max = max).alpha(0f).clearAndSetSemantics {})
        }
        ValueText(shown, max, bold = bold, start = 0.dp)
    }
}

@Composable
fun ValueText(text: String, max: androidx.compose.ui.unit.Dp, bold: Boolean = false,
              color: Color = MaterialTheme.colorScheme.primary, start: androidx.compose.ui.unit.Dp = 12.dp) {
    Text(tr(text), style = MaterialTheme.typography.bodyMedium, color = color, maxLines = 1, softWrap = false,
        fontWeight = if (bold) FontWeight.Bold else null,
        modifier = Modifier.padding(start = start).widthIn(max = max).basicMarquee(iterations = Int.MAX_VALUE, repeatDelayMillis = 1500))
}
