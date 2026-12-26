package app.retrotracks

import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.detectVerticalDragGestures
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyListState
import androidx.compose.foundation.lazy.grid.LazyGridState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.launch
import kotlin.math.roundToInt

/** Where a list is: how much of it is above the screen (0 to 1), and how much of it the screen shows; null when all of it fits. */
private class Where(val at: Float, val shows: Float)

/**
 * The bar at the right edge of a list that is longer than the screen: it shows where one is, and can be taken hold of and
 * dragged. Narrow, so that the rows' own buttons stay clear of it. (Long lists of songs have the [FastScroller] with the songs' names.)
 */
@Composable
private fun BoxScope.Bar(where: Where?, go: suspend (Float) -> Unit) {
    if (where == null) return
    val scope = rememberCoroutineScope()
    var dragging by remember { mutableStateOf(false) }
    var hold by remember { mutableFloatStateOf(0f) }
    val density = LocalDensity.current
    BoxWithConstraints(Modifier.align(Alignment.CenterEnd).fillMaxHeight().width(18.dp)) {
        val track = with(density) { maxHeight.toPx() }
        val thumb = maxOf(with(density) { 44.dp.toPx() }, track * where.shows).coerceAtMost(track)
        val room by rememberUpdatedState(track - thumb)
        val half by rememberUpdatedState(thumb / 2)
        Box(Modifier.matchParentSize().pointerInput(Unit) {
            fun part(y: Float) = if (room <= 0f) 0f else ((y - half) / room).coerceIn(0f, 1f)
            detectVerticalDragGestures(onDragStart = { o -> dragging = true; hold = part(o.y); scope.launch { go(hold) } },
                onDragEnd = { dragging = false }, onDragCancel = { dragging = false }) { change, _ ->
                change.consume()
                hold = part(change.position.y); scope.launch { go(hold) }
            }
        })
        Box(Modifier.align(Alignment.TopEnd).padding(end = 3.dp).width(4.dp).fillMaxHeight().clip(CircleShape).background(MaterialTheme.colorScheme.onSurface.copy(alpha = 0.07f)))
        Box(Modifier.align(Alignment.TopEnd).offset { IntOffset(0, ((if (dragging) hold else where.at) * room).roundToInt()) }.padding(end = if (dragging) 1.dp else 2.dp)
            .size(if (dragging) 9.dp else 6.dp, with(density) { thumb.toDp() }).clip(CircleShape).background(MaterialTheme.colorScheme.primary.copy(alpha = if (dragging) 1f else 0.6f)))
    }
}

@Composable
fun BoxScope.ListBar(state: LazyListState) {
    val where by remember(state) { derivedStateOf {
        val i = state.layoutInfo
        val v = i.visibleItemsInfo
        if (v.isEmpty() || (!state.canScrollForward && !state.canScrollBackward)) return@derivedStateOf null
        val size = v.sumOf { it.size }.toFloat() / v.size
        val shown = (i.viewportEndOffset - i.viewportStartOffset - i.beforeContentPadding - i.afterContentPadding) / size.coerceAtLeast(1f)
        val above = v.first().index + (-v.first().offset / v.first().size.coerceAtLeast(1).toFloat()).coerceIn(0f, 1f)
        Where(if (!state.canScrollForward) 1f else if (!state.canScrollBackward) 0f else (above / (i.totalItemsCount - shown).coerceAtLeast(1f)).coerceIn(0f, 1f),
            (shown / i.totalItemsCount).coerceIn(0f, 1f))
    } }
    Bar(where) { part ->
        val i = state.layoutInfo
        val v = i.visibleItemsInfo
        if (v.isEmpty()) return@Bar
        val size = v.sumOf { it.size }.toFloat() / v.size
        val shown = (i.viewportEndOffset - i.viewportStartOffset - i.beforeContentPadding - i.afterContentPadding) / size.coerceAtLeast(1f)
        if (part >= 1f) state.scrollToItem(maxOf(0, i.totalItemsCount - 1), 100_000)
        else { val to = part * (i.totalItemsCount - shown).coerceAtLeast(0f); state.scrollToItem(to.toInt(), ((to - to.toInt()) * size).roundToInt()) }
    }
}

@Composable
fun BoxScope.ListBar(state: LazyGridState) {
    // (In rows: a grid shows several games in each.)
    fun columns() = (state.layoutInfo.visibleItemsInfo.maxOfOrNull { it.column } ?: 0) + 1
    fun rows() = (state.layoutInfo.totalItemsCount + columns() - 1) / columns()
    fun shown(): Float {
        val i = state.layoutInfo
        val high = i.visibleItemsInfo.groupBy { it.row }.values.map { l -> l.maxOf { it.size.height } }.average().toFloat() + i.mainAxisItemSpacing
        return (i.viewportEndOffset - i.viewportStartOffset - i.beforeContentPadding - i.afterContentPadding) / high.coerceAtLeast(1f)
    }
    val where by remember(state) { derivedStateOf {
        val i = state.layoutInfo
        val v = i.visibleItemsInfo
        if (v.isEmpty() || (!state.canScrollForward && !state.canScrollBackward)) return@derivedStateOf null
        val rows = rows()
        val above = v.first().index / columns() + (-v.first().offset.y / v.first().size.height.coerceAtLeast(1).toFloat()).coerceIn(0f, 1f)
        Where(if (!state.canScrollForward) 1f else if (!state.canScrollBackward) 0f else (above / (rows - shown()).coerceAtLeast(1f)).coerceIn(0f, 1f), (shown() / rows).coerceIn(0f, 1f))
    } }
    Bar(where) { part ->
        val i = state.layoutInfo
        if (i.visibleItemsInfo.isEmpty()) return@Bar
        if (part >= 1f) state.scrollToItem(maxOf(0, i.totalItemsCount - 1), 100_000)
        else state.scrollToItem(((part * (rows() - shown()).coerceAtLeast(0f)).toInt() * columns()).coerceIn(0, maxOf(0, i.totalItemsCount - 1)))
    }
}
