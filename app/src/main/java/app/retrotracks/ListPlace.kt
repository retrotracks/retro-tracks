package app.retrotracks

import androidx.compose.foundation.ScrollState
import androidx.compose.foundation.lazy.LazyListState
import androidx.compose.foundation.lazy.grid.LazyGridState
import androidx.compose.foundation.lazy.grid.rememberLazyGridState
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.saveable.Saver
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.withFrameNanos

/*
 * Lists that come back where they were. Android's own list state remembers its place too, but most of this app's
 * lists are empty for a moment while their rows are read from the database, and an empty list has only one place: its
 * top. That is where Back ended up. These wait until the rows are there again. Use them for every list of a screen.
 */

/** Where a list was when its screen was left, and whether that is still to be gone back to. */
private class Place(var index: Int, var offset: Int) {
    var waiting = index > 0 || offset > 0
    var now: () -> Pair<Int, Int> = { index to offset }

    companion object {
        val saver = Saver<Place, List<Int>>(
            // (Left again before the rows came: the place is still the old one.)
            save = { p -> if (p.waiting) listOf(p.index, p.offset) else p.now().let { listOf(it.first, it.second) } },
            restore = { Place(it[0], it[1]) })
    }
}

/**
 * Goes back to [place] as soon as there are rows enough. Not when the list was scrolled by hand in the meantime; to its
 * end when it has become shorter.
 */
@Composable
private fun GoBackTo(place: Place, rows: () -> Int, moved: () -> Boolean, go: suspend (Int, Int) -> Unit) {
    LaunchedEffect(place) {
        if (!place.waiting) return@LaunchedEffect
        try {
            val until = android.os.SystemClock.uptimeMillis() + 15000
            var was = -1
            var same = 0
            while (android.os.SystemClock.uptimeMillis() < until) {
                withFrameNanos { }
                if (moved()) return@LaunchedEffect
                val n = rows()
                if (n > place.index) { if (place.now() != place.index to place.offset) go(place.index, place.offset); return@LaunchedEffect }
                // (A page's head and its "nothing here" are no rows yet.)
                if (n != was) { was = n; same = 0 } else if (n > 3 && ++same > 120) { go(n - 1, 0); return@LaunchedEffect }
            }
        } finally { place.waiting = false }
    }
}

@Composable
fun rememberListPlace(): LazyListState {
    val state = rememberLazyListState()
    val place = rememberSaveable(saver = Place.saver) { Place(0, 0) }
    place.now = { state.firstVisibleItemIndex to state.firstVisibleItemScrollOffset }
    GoBackTo(place, { state.layoutInfo.totalItemsCount }, { state.isScrollInProgress }) { i, o -> state.scrollToItem(i, o) }
    return state
}

@Composable
fun rememberGridPlace(): LazyGridState {
    val state = rememberLazyGridState()
    val place = rememberSaveable(saver = Place.saver) { Place(0, 0) }
    place.now = { state.firstVisibleItemIndex to state.firstVisibleItemScrollOffset }
    GoBackTo(place, { state.layoutInfo.totalItemsCount }, { state.isScrollInProgress }) { i, o -> state.scrollToItem(i, o) }
    return state
}

/** The same for a page that scrolls as a whole (its height in place of rows). */
@Composable
fun rememberScrollPlace(): ScrollState {
    val state = rememberScrollState()
    val place = rememberSaveable(saver = Place.saver) { Place(0, 0) }
    place.now = { state.value to 0 }
    GoBackTo(place, { if (state.maxValue == Int.MAX_VALUE) 0 else state.maxValue + 1 }, { state.isScrollInProgress }) { i, _ -> state.scrollTo(i) }
    return state
}
