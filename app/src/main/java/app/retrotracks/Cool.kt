package app.retrotracks

import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.os.BatteryManager
import android.os.PowerManager
import android.os.SystemClock
import kotlinx.coroutines.flow.MutableStateFlow
import kotlin.math.roundToInt

/**
 * Keeps long background work (looking for music, fetching soundtracks) from heating the phone: the work asks [rest]
 * between two pieces, and when the phone is warm it waits there until it has cooled. So that the work still ends on a
 * phone that stays warm for another reason (charging, a hot room), a rest is five minutes at most, and a minute and a
 * half of work follows before the next one. When the player wants it so, it also waits for the charger.
 */
object Cool {
    /** A rest is on (the watch of a game does not count it as the game's time). */
    @Volatile var resting = false; private set
    /** What the progress line says while resting. */
    val note = MutableStateFlow<String?>(null)

    private const val EASE = 40f          // battery, °C: one game at a time from here
    private const val EASED = 38.5f       // several again from here down
    private const val WARM = 42f          // rest from here
    private const val COOLED = 40f        // go on from here down
    private const val LONGEST = 5 * 60_000L
    private const val WORK = 90_000L
    @Volatile private var checked = 0L
    @Volatile private var workUntil = 0L

    fun on(c: Context) = Soundtracks.prefs(c).getBoolean("rest_when_warm", true)

    /** Scan only while the phone charges (a setting, off at first). */
    fun onlyCharging(c: Context) = Soundtracks.prefs(c).getBoolean("scan_on_charger", false)
    private fun plugged(c: Context) =
        (runCatching { c.applicationContext.registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED)) }.getOrNull()?.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) ?: 1) != 0

    /** The battery's temperature in °C (0 when not known), and Android's own word on the heat (0 none … 6). */
    fun heat(c: Context): Pair<Float, Int> {
        val i = runCatching { c.applicationContext.registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED)) }.getOrNull()
        val t = (i?.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 0) ?: 0) / 10f
        val s = runCatching { c.getSystemService(PowerManager::class.java)?.currentThermalStatus ?: 0 }.getOrDefault(0)
        return t to s
    }

    private fun warm(h: Pair<Float, Int>) = h.first >= WARM || h.second >= PowerManager.THERMAL_STATUS_SEVERE
    private fun cooled(h: Pair<Float, Int>) = h.first <= COOLED && h.second < PowerManager.THERMAL_STATUS_SEVERE

    @Volatile private var eased = false
    @Volatile private var easeAsked = 0L

    /** The phone is getting warm: a scan goes on with one game at a time instead of several, before it has to rest. */
    fun ease(c: Context): Boolean {
        val now = SystemClock.elapsedRealtime()
        if (now - easeAsked < 5000) return eased
        easeAsked = now
        if (!on(c)) { eased = false; return false }
        val h = heat(c)
        val was = eased
        eased = if (was) h.first > EASED || h.second >= PowerManager.THERMAL_STATUS_MODERATE else h.first >= EASE || h.second >= PowerManager.THERMAL_STATUS_MODERATE
        if (was != eased) android.util.Log.w("Soundtracks", "${if (eased) "one game" else "several games"} at a time: battery ${h.first} °C, heat level ${h.second}")
        return eased
    }

    /**
     * Called by the work between two pieces, on its own thread: comes back at once when the phone is cool (it looks every
     * five seconds at most), else when it has cooled, when [goOn] says no (Stop), or after five minutes.
     */
    fun rest(c: Context, goOn: () -> Boolean) {
        // (Several games are looked at at once: one of the threads watches the heat, and all of them rest.)
        if (!turn.tryLock()) { while (resting && goOn()) runCatching { Thread.sleep(250) }; return }
        try { restNow(c, goOn) } finally { turn.unlock() }
    }
    private val turn = java.util.concurrent.locks.ReentrantLock()

    private fun restNow(c: Context, goOn: () -> Boolean) {
        val now = SystemClock.elapsedRealtime()
        if (now - checked < 5000) return
        if (onlyCharging(c) && !plugged(c)) {
            resting = true
            note.value = tr("Waiting for the charger")
            try { while (goOn() && onlyCharging(c) && !plugged(c)) repeat(20) { if (goOn()) runCatching { Thread.sleep(250) } } }
            finally { resting = false; note.value = null; checked = SystemClock.elapsedRealtime() }
            return
        }
        if (now < workUntil) return
        checked = now
        // (For tests: "rest_test" makes every look count as warm for that many seconds.)
        val test = Soundtracks.prefs(c).getLong("rest_test", 0L)
        if (!on(c) && test == 0L) return
        var h = heat(c)
        if (test == 0L && !warm(h)) return
        resting = true
        android.util.Log.w("Soundtracks", "resting: battery ${h.first} °C, heat level ${h.second}")
        try {
            while (goOn()) {
                val been = SystemClock.elapsedRealtime() - now
                if (been > LONGEST || (test > 0L && been > test * 1000)) break
                note.value = if (h.first > 0f) tr("Resting while the phone cools ({1} °C)", h.first.roundToInt()) else tr("Resting while the phone cools")
                // Short naps, so Stop is heard quickly.
                repeat(8) { if (goOn()) runCatching { Thread.sleep(250) } }
                h = heat(c)
                if (test == 0L && cooled(h)) break
            }
        } finally {
            resting = false
            note.value = null
            checked = SystemClock.elapsedRealtime()
            workUntil = checked + if (test > 0L) 5000L else WORK
            android.util.Log.w("Soundtracks", "rested ${(checked - now) / 1000} s: battery ${h.first} °C, heat level ${h.second}")
        }
    }
}
