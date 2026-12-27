package app.retrotracks

import android.app.ActivityManager
import android.app.PendingIntent
import android.appwidget.AppWidgetManager
import android.appwidget.AppWidgetProvider
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.os.Build
import android.os.Bundle
import android.util.TypedValue
import android.view.View
import android.widget.RemoteViews
import java.util.concurrent.Executors

/** The music's buttons on the home screen, like the card on the lock screen: the song, its game and its box art behind them. */
class MusicWidget : MusicWidgetBase()

/** A small square of it: the box art with previous, play and next. */
class MusicSmallWidget : MusicWidgetBase()

/** Play / Pause on the box art, nothing else: the favourite songs, shuffled. */
class FavoriteSongsWidget : MusicWidgetBase()

abstract class MusicWidgetBase : AppWidgetProvider() {
    override fun onUpdate(context: Context, m: AppWidgetManager, ids: IntArray) {
        val done = goAsync()
        SoundWidgets.draw(context) { runCatching { done.finish() } }
    }
    override fun onAppWidgetOptionsChanged(context: Context, m: AppWidgetManager, id: Int, options: Bundle) = onUpdate(context, m, intArrayOf(id))
}

object SoundWidgets {
    private val work = Executors.newSingleThreadExecutor { r -> Thread(r, "music-widgets").apply { isDaemon = true } }
    /** A widget with a bar is on the home screen (as of the last drawing). */
    @Volatile private var bars = false

    private fun ids(c: Context, m: AppWidgetManager, kind: Class<*>) = runCatching { m.getAppWidgetIds(ComponentName(c, kind)) }.getOrNull() ?: IntArray(0)

    /** Draws the music widgets again: the song, a button or the box art changed. */
    fun draw(context: Context, after: () -> Unit = {}) {
        val c = context.applicationContext
        work.execute {
            try {
                val m = AppWidgetManager.getInstance(c) ?: return@execute
                val big = ids(c, m, MusicWidget::class.java); val small = ids(c, m, MusicSmallWidget::class.java); val tile = ids(c, m, FavoriteSongsWidget::class.java)
                bars = big.isNotEmpty()
                if (big.isEmpty() && small.isEmpty() && tile.isEmpty()) return@execute
                val now = SoundtrackPlayer.now ?: SoundtrackPlayer.last(c)
                val cover = if (big.isEmpty() && small.isEmpty()) null else now?.let { cover(c, it.album) }
                for (id in big) m.updateAppWidget(id, big(c, now, cover, m.getAppWidgetOptions(id).getInt(AppWidgetManager.OPTION_APPWIDGET_MAX_HEIGHT, 0)))
                for (id in small) m.updateAppWidget(id, small(c, now, cover))
                if (tile.isNotEmpty()) tile(c, now).let { v -> for (id in tile) m.updateAppWidget(id, v) }
            } catch (e: Exception) { android.util.Log.w("SoundWidgets", "draw: $e") } finally { after() }
        }
    }

    /** The bar's place alone, now and then while music plays and the home screen may be in sight. False: nobody can see one. */
    fun progress(context: Context): Boolean {
        if (!bars) return false
        val me = ActivityManager.RunningAppProcessInfo().also { runCatching { ActivityManager.getMyMemoryState(it) } }
        if (me.importance == ActivityManager.RunningAppProcessInfo.IMPORTANCE_FOREGROUND) return true
        val c = context.applicationContext
        val now = SoundtrackPlayer.now ?: return false
        work.execute {
            runCatching {
                val m = AppWidgetManager.getInstance(c)
                val v = RemoteViews(c.packageName, R.layout.widget_music)
                v.setProgressBar(R.id.m_bar, 1000, part(now, SoundtrackPlayer.position), false)
                m.partiallyUpdateAppWidget(ids(c, m, MusicWidget::class.java), v)
            }
        }
        return true
    }

    private fun part(now: SoundtrackPlayer.Now, at: Double) = if (now.song.seconds <= 0) 0 else (at / now.song.seconds * 1000).toInt().coerceIn(0, 1000)

    private fun big(c: Context, now: SoundtrackPlayer.Now?, cover: Cover?, height: Int) = RemoteViews(c.packageName, R.layout.widget_music).apply {
        setTextViewText(R.id.m_title, now?.song?.title ?: tr("Nothing playing"))
        setTextViewText(R.id.m_game, now?.album?.title ?: tr("Play shuffles all your music"))
        // (Two rows of the home screen can be low: the game's name goes first. High ones have room for more.)
        setViewVisibility(R.id.m_game, if (height in 1..84) View.GONE else View.VISIBLE)
        val high = height >= 150
        setTextViewTextSize(R.id.m_title, TypedValue.COMPLEX_UNIT_SP, if (high) 18f else 15f)
        setTextViewTextSize(R.id.m_game, TypedValue.COMPLEX_UNIT_SP, if (high) 15f else 13f)
        if (Build.VERSION.SDK_INT >= 31) {
            setViewLayoutHeight(R.id.m_buttons, if (high) 56f else 44f, TypedValue.COMPLEX_UNIT_DIP)
            setViewLayoutMargin(R.id.m_bar, RemoteViews.MARGIN_TOP, if (high) 14f else 7f, TypedValue.COMPLEX_UNIT_DIP)
            setViewLayoutMargin(R.id.m_buttons, RemoteViews.MARGIN_TOP, if (high) 8f else 2f, TypedValue.COMPLEX_UNIT_DIP)
        }
        setProgressBar(R.id.m_bar, 1000, now?.let { part(it, if (SoundtrackPlayer.now != null) SoundtrackPlayer.position else Soundtracks.prefs(c).getFloat("pos", 0f).toDouble()) } ?: 0, false)
        val favourite = now?.song?.favorite == true
        button(c, R.id.m_favorite, if (favourite) R.drawable.ic_song_favorite_on else R.drawable.ic_song_favorite, if (favourite) tr("Remove from favourites") else tr("Favourite"), SoundtrackService.FAVORITE)
        val mixed = SoundtrackPlayer.shuffle || SoundtrackPlayer.now == null && Soundtracks.prefs(c).getBoolean("shuffle", false)
        button(c, R.id.m_shuffle, if (mixed) R.drawable.ic_song_shuffle_on else R.drawable.ic_song_shuffle, if (mixed) tr("Shuffle off") else tr("Shuffle"), SoundtrackService.SHUFFLE)
        both(c, now, cover, wide = true)
    }

    private fun small(c: Context, now: SoundtrackPlayer.Now?, cover: Cover?) = RemoteViews(c.packageName, R.layout.widget_music_small).apply {
        setViewVisibility(R.id.m_note, if (cover?.plain == null) View.VISIBLE else View.GONE)
        both(c, now, cover, wide = false)
    }

    /** Always Play or Pause (user, 27 Dec). Pause only while the favourites play: with other music on, its Play goes over to them.
     *  Without any favourites it's Play too, and a tap shows their page, which says how to add some. */
    private fun tile(c: Context, now: SoundtrackPlayer.Now?) = RemoteViews(c.packageName, R.layout.widget_music_tile).apply {
        val on = now?.from == tr("Favourites")
        val db = Soundtracks.db(c)
        val album = if (on) now?.album else db.favorites().firstOrNull { it.music && !it.hidden }?.let { db.album(it.album) }
        album?.let { cover(c, it).plain }.let { if (it != null) setImageViewBitmap(R.id.m_cover, it) else setImageViewResource(R.id.m_cover, 0) }
        val playing = on && SoundtrackPlayer.playing
        setImageViewResource(R.id.m_play, if (playing) R.drawable.ic_song_pause else R.drawable.ic_song_play)
        setContentDescription(android.R.id.background, if (album == null) tr("Favourites") else if (playing) tr("Pause") else tr("Shuffle Favourites"))
        setOnClickPendingIntent(android.R.id.background, if (album == null) open(c, "favouritesongs") else SoundtrackService.press(c, SoundtrackService.FAVORITES))
    }

    private fun RemoteViews.both(c: Context, now: SoundtrackPlayer.Now?, cover: Cover?, wide: Boolean) {
        (if (wide) cover?.tinted else cover?.plain).let { if (it != null) setImageViewBitmap(R.id.m_cover, it) else setImageViewResource(R.id.m_cover, 0) }
        button(c, R.id.m_previous, R.drawable.ic_song_previous, tr("Previous"), SoundtrackService.PREVIOUS)
        val playing = SoundtrackPlayer.playing
        button(c, R.id.m_play, if (playing) R.drawable.ic_song_pause else R.drawable.ic_song_play, if (playing) tr("Pause") else tr("Play"), SoundtrackService.PLAY)
        button(c, R.id.m_next, R.drawable.ic_song_next, tr("Next"), SoundtrackService.NEXT)
        setOnClickPendingIntent(android.R.id.background, open(c, if (now != null) "nowplaying" else "soundtracks"))
        setContentDescription(android.R.id.background, now?.let { it.song.title + ", " + it.album.title } ?: tr("Soundtracks"))
    }

    private fun RemoteViews.button(c: Context, view: Int, icon: Int, label: String, action: String) {
        setImageViewResource(view, icon)
        setContentDescription(view, label)
        setOnClickPendingIntent(view, SoundtrackService.press(c, action))
    }

    private fun open(c: Context, target: String): PendingIntent = PendingIntent.getActivity(c, 7800 + target.length,
        Intent(c, MainActivity::class.java).putExtra("open", target).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP),
        PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE)

    // ---- the box art behind it ----------------------------------------------------------------------------------------

    /** A game's box art as it is, and under a dark colour of its own, for writing on. */
    private class Cover(val album: Long, val plain: Bitmap?, val tinted: Bitmap?)
    /** The last two made: the song's, and the favourites' when something else plays. */
    private var made: List<Cover> = emptyList()

    private fun cover(c: Context, a: Soundtrack): Cover {
        made.firstOrNull { it.album == a.id && it.plain != null }?.let { return it }
        // (A widget's pictures may only be so large.)
        val b = SoundtrackArt.bitmap(c, a, 480)?.let { p ->
            val k = 480f / maxOf(p.width, p.height)
            if (k < 1f) Bitmap.createScaledBitmap(p, (p.width * k).toInt().coerceAtLeast(1), (p.height * k).toInt().coerceAtLeast(1), true) else p
        }
        val tinted = b?.let { p ->
            Bitmap.createBitmap(p.width, p.height, Bitmap.Config.ARGB_8888).also { t ->
                Canvas(t).apply { drawBitmap(p, 0f, 0f, Paint(Paint.FILTER_BITMAP_FLAG)); drawColor(dark(p)) }
            }
        }
        return Cover(a.id, b, tinted).also { made = (listOf(it) + made.filter { o -> o.album != a.id }).take(2) }
    }

    /** The colour there is most of in [b], dark and a little see-through. */
    private fun dark(b: Bitmap): Int {
        val few = Bitmap.createScaledBitmap(b, 16, 16, true)
        val hsv = FloatArray(3)
        var x = 0.0; var y = 0.0; var strong = 0.0
        for (i in 0 until 256) {
            Color.colorToHSV(few.getPixel(i % 16, i / 16), hsv)
            // (Hues go round in a circle: added up as directions, the strong ones count more.)
            val w = (hsv[1] * hsv[2]).toDouble(); val at = Math.toRadians(hsv[0].toDouble())
            x += Math.cos(at) * w; y += Math.sin(at) * w; strong += w
        }
        val hue = ((Math.toDegrees(Math.atan2(y, x)) + 360) % 360).toFloat()
        return Color.HSVToColor(0xC4, floatArrayOf(hue, (strong / 256 * 1.6).toFloat().coerceIn(0f, 0.75f), 0.22f))
    }
}
