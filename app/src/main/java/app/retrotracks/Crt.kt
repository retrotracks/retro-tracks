package app.retrotracks

import androidx.compose.foundation.Canvas
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.CompositingStrategy
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.unit.dp

// The Retro CRT look of the whole app.

/** Scan lines and a soft dark edge over everything (the Retro CRT effect); touches pass through. */
@Composable
fun CrtOverlay(modifier: Modifier) {
    // (Kept as one picture: nearly a thousand lines, over everything that moves.)
    Canvas(modifier.graphicsLayer { compositingStrategy = CompositingStrategy.Offscreen }) {
        val line = 3.dp.toPx()
        var y = 0f
        while (y < size.height) { drawRect(Color.Black.copy(alpha = 0.16f), Offset(0f, y), Size(size.width, line / 2)); y += line }
        drawRect(Brush.radialGradient(listOf(Color.Transparent, Color.Black.copy(alpha = 0.45f)),
            center = Offset(size.width / 2, size.height / 2), radius = maxOf(size.width, size.height) * 0.75f))
    }
}
