package app.retrotracks

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.gestures.detectVerticalDragGestures
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.launch
import kotlin.math.roundToInt

/**
 * A grabbable scroll bar along the right edge. [first] is the first visible item, [scrollTo] jumps the list, and
 * [labels] (one per item) fill the bubble shown next to the thumb while dragging.
 */
@Composable
fun BoxScope.FastScroller(count: Int, first: () -> Int, visible: () -> Int, scrollTo: suspend (Int) -> Unit,
                          labels: List<String>, bubbleWidth: androidx.compose.ui.unit.Dp = 240.dp) {
    if (count < 12) return  // short lists don't need it
    val scope = rememberCoroutineScope()
    var dragging by remember { mutableStateOf(false) }
    var dragIndex by remember { mutableStateOf(0) }
    val density = LocalDensity.current
    BoxWithConstraints(Modifier.align(Alignment.CenterEnd).fillMaxHeight().width(40.dp)) {
        val trackPx = with(density) { maxHeight.toPx() }
        val thumbPx = with(density) { 46.dp.toPx() }
        val span = (count - visible().coerceAtLeast(1)).coerceAtLeast(1)
        val index = if (dragging) dragIndex else first()
        val fraction = (index.toFloat() / span).coerceIn(0f, 1f)
        val thumbY = fraction * (trackPx - thumbPx)

        // Read through updated state so the gesture is not restarted while the list scrolls under it.
        val current by androidx.compose.runtime.rememberUpdatedState(Triple(trackPx, span, count))
        fun indexAt(y: Float): Int {
            val (track, s, n) = current
            return ((y - thumbPx / 2) / (track - thumbPx) * s).roundToInt().coerceIn(0, n - 1)
        }

        Box(Modifier.matchParentSize().pointerInput(Unit) {
            detectVerticalDragGestures(
                onDragStart = { o -> dragging = true; dragIndex = indexAt(o.y); scope.launch { scrollTo(dragIndex) } },
                onDragEnd = { dragging = false },
                onDragCancel = { dragging = false },
            ) { change, _ ->
                change.consume()
                val i = indexAt(change.position.y)
                if (i != dragIndex) { dragIndex = i; scope.launch { scrollTo(i) } }
            }
        }.pointerInput(Unit) {
            detectTapGestures { o -> scope.launch { scrollTo(indexAt(o.y)) } }
        })
        // track and thumb
        Box(Modifier.align(Alignment.TopEnd).padding(end = 4.dp).width(4.dp).fillMaxHeight()
            .clip(CircleShape).background(MaterialTheme.colorScheme.onSurface.copy(alpha = 0.08f)))
        Box(Modifier.align(Alignment.TopEnd).offset { androidx.compose.ui.unit.IntOffset(0, thumbY.roundToInt()) }
            .padding(end = 2.dp).size(width = if (dragging) 10.dp else 6.dp, height = 46.dp).clip(CircleShape)
            .background(MaterialTheme.colorScheme.primary.copy(alpha = if (dragging) 1f else 0.6f)))
    }
    // the bubble beside the thumb
    AnimatedVisibility(dragging, enter = fadeIn(), exit = fadeOut(),
        modifier = Modifier.align(Alignment.TopEnd)) {
        BoxWithConstraints(Modifier.fillMaxHeight()) {
            val trackPx = with(density) { maxHeight.toPx() }
            val thumbPx = with(density) { 46.dp.toPx() }
            val span = (count - visible().coerceAtLeast(1)).coerceAtLeast(1)
            val y = (dragIndex.toFloat() / span).coerceIn(0f, 1f) * (trackPx - thumbPx)
            Text(labels.getOrNull(dragIndex) ?: "", style = MaterialTheme.typography.headlineSmall,
                fontWeight = FontWeight.Bold, color = MaterialTheme.colorScheme.onPrimaryContainer, maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                modifier = Modifier.offset { androidx.compose.ui.unit.IntOffset(0, (y - thumbPx * 0.2f).roundToInt()) }
                    .padding(end = 52.dp).widthIn(min = 64.dp, max = bubbleWidth)
                    .clip(RoundedCornerShape(16.dp)).background(MaterialTheme.colorScheme.primaryContainer)
                    .padding(horizontal = 18.dp, vertical = 10.dp))
        }
    }
}

