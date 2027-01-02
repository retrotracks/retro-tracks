package app.retrotracks

import android.content.Context
import android.content.SharedPreferences
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

/**
 * The settings, as "settings.json" in the app's folder: written whenever one changes, and taken in again by a new install that
 * is given the folder. In it are the choices of the settings pages, the game folders with their consoles, and the speeds
 * chosen for soundtracks. The ScreenScraper password is not: other apps can read this folder.
 *
 * The file may come from another phone, or have been changed by hand: only what is known here is taken, and only when it is
 * of the right kind; folders only when they are there.
 */
object SettingsFile {
    const val FILE = "settings.json"
    private val FLAGS = setOf("art_on", "art_mobile", "console_grid", "console_models", "rest_when_warm", "scan_on_charger", "scrape_videos", "cover_square", "even", "hide_hacks", "db_names",
        "count_plays", "crt", "viz_match", "viz_crt", "viz_video", "viz_bars", "shuffle", "data_by_name")
    private val WORDS = setOf("console_theme", "accent_main", "accent_second", "look", "viz_order", "viz_id", "viz_new_song", "export_kinds")
    private val NUMBERS = setOf("console_sort", "track_sort", "list_sort", "columns", "viz_fps", "repeat")
    private val SETS = setOf("viz_off", "scan_off", "scrape_off")
    /** Folders: exports, another app's media, ready-made soundtracks. */
    private val PLACES = setOf("save_folder", "media_folder", "folder")
    private const val SHARE = "share"
    private const val SHARE_ID = "share_id"
    private const val SPEED = "speed_"
    private const val SPEEDS_BACK = "speeds_back"
    /** The folder whose file is this install's: it was written or taken in here. */
    private const val MINE = "settings_in"
    private val WORD = Regex("[A-Za-z0-9_ ,.-]{0,300}")
    private val ID = Regex("[0-9a-f]{32}")

    fun file(c: Context) = File(DataFolder.get(c), FILE)
    private fun prefs(c: Context) = Soundtracks.prefs(c)
    private fun library(c: Context) = c.getSharedPreferences("library", Context.MODE_PRIVATE)

    // ---- writing --------------------------------------------------------------------------------------------------------

    private val hand = Executors.newSingleThreadScheduledExecutor { r -> Thread(r, "settings-file").apply { isDaemon = true; priority = Thread.MIN_PRIORITY } }
    private val due = AtomicBoolean()
    private var listener: SharedPreferences.OnSharedPreferenceChangeListener? = null

    /** From now on every change is written, a moment later. */
    @Synchronized fun watch(context: Context) {
        if (listener != null) return
        val c = context.applicationContext
        val l = SharedPreferences.OnSharedPreferenceChangeListener { _, key ->
            if (key == null || key in FLAGS || key in WORDS || key in NUMBERS || key in SETS || key in PLACES || key == SHARE || key == "folders" || key == "consoles" || key.startsWith(SPEED)) soon(c)
        }
        listener = l
        prefs(c).registerOnSharedPreferenceChangeListener(l)
        library(c).registerOnSharedPreferenceChangeListener(l)
    }
    private fun soon(c: Context) { if (due.compareAndSet(false, true)) hand.schedule({ due.set(false); save(c) }, 2, TimeUnit.SECONDS) }

    /** A path in the app's folder goes by its place in it, so the folder can be moved. */
    private fun short(c: Context, path: String) = DataFolder.get(c).path.let { if (path.startsWith("$it/")) "@/" + path.removePrefix("$it/") else path }

    private fun text(c: Context): String {
        val all = prefs(c).all
        val o = JSONObject()
        for (k in (FLAGS + WORDS + NUMBERS).sorted()) all[k]?.let { o.put(k, it) }
        for (k in SETS.sorted()) (all[k] as? Set<*>)?.let { s -> o.put(k, JSONArray(s.map { "$it" }.sorted())) }
        for (k in PLACES.sorted()) (all[k] as? String)?.let { o.put(k, short(c, it)) }
        val db = LibraryDb(c)
        val speeds = JSONObject((all[SPEEDS_BACK] as? String)?.takeIf { it.isNotEmpty() } ?: "{}")
        for ((k, v) in all.toSortedMap()) if (k.startsWith(SPEED) && v is Int && v > 0) {
            val a = k.removePrefix(SPEED).toLongOrNull()?.let { Soundtracks.db(c).album(it) } ?: continue
            speeds.put(Soundtracks.keyOf(Soundtracks.db(c).printOf(a.id), a.system, a.path), v)
        }
        return JSONObject().put("app", "Retro Tracks").put("settings", o).put("game_folders", JSONArray(db.roots().map { it.path }))
            .put("consoles", JSONObject(db.said())).put("speeds", speeds).put(SHARE, SoundShare.on(c)).put(SHARE_ID, all[SHARE_ID] as? String ?: "").toString(2).replace("\\/", "/") + "\n"
    }

    /** Writes the file when it says something else. Not before the folder was chosen and what lies there was taken in. */
    @Synchronized fun save(c: Context) {
        if (!prefs(c).getBoolean("started", false) || !HomeFiles.ready(c)) return
        runCatching {
            val text = text(c)
            val f = file(c)
            val here = DataFolder.get(c).path
            if (!f.isFile || f.readText() != text) {
                // (One that isn't ours, and was not or could not be taken in: it stays, under another name.)
                if (f.isFile && prefs(c).getString(MINE, null) != here) SongFiles.aside(f)
                f.writeTextSafe(text)
            }
            if (prefs(c).getString(MINE, null) != here) prefs(c).edit().putString(MINE, here).apply()
        }.onFailure { Jobs.note(c, "The settings could not be written to the folder: $it") }
    }

    /** The app's folder is another one: a file of that kind there stays beside the new one, under another name. */
    @Synchronized fun moved(c: Context) {
        val f = file(c)
        if (f.isFile && runCatching { f.readText() != text(c) }.getOrDefault(true)) SongFiles.aside(f)
        val text = text(c)
        f.writeTextSafe(text)
        check(f.readText() == text) { "the settings were not written" }
        prefs(c).edit().putString(MINE, DataFolder.get(c).path).apply()
    }

    // ---- taking them in -------------------------------------------------------------------------------------------------

    /** What a file says, as far as it can be used here. */
    class Said(val settings: Map<String, Any>, val folders: List<File>, val consoles: Map<String, String>, val speeds: Map<String, Int>, val share: Boolean, val shareId: String?)

    fun read(c: Context, dir: File): Said? {
        val f = File(dir, FILE)
        if (!f.isFile || f.length() > 4L shl 20) return null
        return runCatching {
            val o = JSONObject(f.readText())
            val s = o.optJSONObject("settings") ?: JSONObject()
            val got = HashMap<String, Any>()
            for (k in FLAGS) (s.opt(k) as? Boolean)?.let { got[k] = it }
            for (k in WORDS) (s.opt(k) as? String)?.takeIf(WORD::matches)?.let { got[k] = it }
            for (k in NUMBERS) (s.opt(k) as? Int)?.takeIf { it in 0..1000 }?.let { got[k] = it }
            for (k in SETS) (s.opt(k) as? JSONArray)?.let { a -> got[k] = (0 until minOf(a.length(), 500)).mapNotNull { (a.opt(it) as? String)?.takeIf(WORD::matches) }.toSet() }
            for (k in PLACES) (s.opt(k) as? String)?.let { place(c, dir, it) }?.let { got[k] = it.path }
            val folders = o.optJSONArray("game_folders")?.let { a -> (0 until minOf(a.length(), 200)).mapNotNull { (a.opt(it) as? String)?.let { p -> place(c, dir, p) } } }.orEmpty()
            val consoles = HashMap<String, String>()
            o.optJSONObject("consoles")?.let { m -> for (k in m.keys()) (m.opt(k) as? String)?.takeIf { it.isEmpty() || Catalogue.of(c, it) != null }?.let { v -> if (place(c, dir, k) != null) consoles[k] = v } }
            val speeds = HashMap<String, Int>()
            o.optJSONObject("speeds")?.let { m -> for (k in m.keys()) (m.opt(k) as? Int)?.takeIf { it in Soundtracks.SPEEDS }?.let { speeds[k] = it } }
            Said(got, folders, consoles, speeds, o.optBoolean(SHARE, false), o.optString(SHARE_ID).takeIf(ID::matches))
        }.onFailure { android.util.Log.w("SettingsFile", "$f: $it") }.getOrNull()
    }

    /** A folder of the file: only one that is there, on one of this device's storages. */
    private fun place(c: Context, dir: File, path: String): File? {
        if (path.length > 1000 || path.any { it.isISOControl() }) return null
        val f = if (path.startsWith("@/")) File(dir, path.drop(2)) else File(path)
        val real = runCatching { f.canonicalFile }.getOrNull() ?: return null
        val tops = DataFolder.storages(c).map { runCatching { it.canonicalPath }.getOrDefault(it.path) }
        return f.takeIf { it.isDirectory && tops.any { t -> real.path == t || real.path.startsWith("$t/") } }
    }

    /** At the first start: the settings of before are used from now on. [but] was decided on the first page. */
    fun take(c: Context, dir: File, said: Said, but: Set<String>) {
        prefs(c).edit().apply {
            for ((k, v) in said.settings) if (k !in but) when (v) {
                is Boolean -> putBoolean(k, v)
                is Int -> putInt(k, v)
                is String -> putString(k, v)
                is Set<*> -> putStringSet(k, v.mapTo(HashSet()) { "$it" })
            }
            // (The same number as before: this phone's finds must not count as those of a second one.)
            said.shareId?.let { putString(SHARE_ID, it) }
            putString(MINE, dir.path)
            if (said.speeds.isNotEmpty()) putString(SPEEDS_BACK, JSONObject(said.speeds as Map<*, *>).toString())
        }.commit()
        LibraryDb(c).setConsoles(said.consoles)
        // What was read from the settings already is read again.
        Look.load(c)
        val p = prefs(c)
        p.getString("console_theme", null)?.takeIf { it == SoundLook.CUSTOM || it == SoundLook.EACH || RoomThemes.has(it) }?.let { SoundLook.setTheme(c, it) }
        SoundLook.setGrid(c, p.getBoolean("console_grid", SoundLook.grid)); SoundLook.setModels(c, p.getBoolean("console_models", SoundLook.models))
        MusicEngine.even = p.getBoolean("even", true)
        MediaFolder.forget()
        Jobs.note(c, "Settings of before: ${said.settings.size}, game folders: ${said.folders.size}")
    }

    /** The speeds chosen before, put to the soundtracks as they are found again. */
    fun speeds(c: Context) {
        val p = prefs(c)
        val left = JSONObject(p.getString(SPEEDS_BACK, null)?.takeIf { it.isNotEmpty() } ?: return)
        var n = 0
        for (g in Soundtracks.db(c).signed()) {
            val key = Soundtracks.keyOf(g.print, g.system, g.path)
            val rate = left.optInt(key, 0)
            if (rate > 0) { n++; left.remove(key); if (Soundtracks.speedOf(c, g.id) == 0) Soundtracks.setSpeed(c, g.id, rate) }
        }
        if (n == 0) return
        Jobs.note(c, "Song speeds of before: $n put back, ${left.length()} wait for their games")
        p.edit().apply { if (left.length() == 0) remove(SPEEDS_BACK) else putString(SPEEDS_BACK, left.toString()) }.apply()
    }
}
