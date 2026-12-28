package app.retrotracks

import android.content.Intent
import android.net.Uri
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.Button
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.autofill.ContentType
import androidx.compose.ui.semantics.contentType
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/** "1,234" */
internal fun Int.said() = java.text.NumberFormat.getIntegerInstance().format(this)

/**
 * Scrape: which consoles' games get their box art (and videos) from ScreenScraper. Rescrape on: every game of the chosen
 * consoles anew; off: only what is missing. How many are missing goes by whether videos are asked for.
 */
@Composable
fun ScrapeScreen(shell: Shell) {
    val c = shell.activity
    val p = remember { Soundtracks.prefs(c) }
    val libraryVersion by shell.library.version.collectAsState()
    val job by Scraper.progress.collectAsState()
    val busy = job?.ended == false
    var again by remember { mutableStateOf(p.getBoolean("scrape_again", false)) }
    var videos by remember { mutableStateOf(p.getBoolean("scrape_videos", false)) }
    var off by remember { mutableStateOf(p.getStringSet("scrape_off", null)?.toSet().orEmpty()) }
    class Counts(val all: Map<String, List<Game>>, val missing: Map<String, List<Game>>)
    // (Counted anew while it runs: after each game, or every tenth of a long list.)
    val counts by produceState<Counts?>(null, libraryVersion, videos, job?.let { it.done / (if (it.total > 100) 10 else 1) } ?: 0, busy) {
        value = withContext(Dispatchers.IO) {
            val games = shell.db.everything().filter { !it.missing && Scraper.covers(it.system) }
            Counts(games.groupBy { it.system }, Scraper.missing(c, games, videos).groupBy { it.system })
        }
    }
    val k = counts
    val consoles = if (k == null) emptyList() else shell.systems.filter { k.all[it.id] != null }
    val picked = consoles.filter { it.id !in off }
    fun setOff(v: Set<String>) { off = v; p.edit().putStringSet("scrape_off", v).apply() }
    fun scrape() {
        if (busy) { Scraper.stop(); return }
        if (k == null) return
        if (picked.isEmpty()) { toast(c, tr("Select the consoles to scrape first")); return }
        val games = picked.flatMap { (if (again) k.all[it.id] else k.missing[it.id]).orEmpty() }
        if (games.isEmpty()) toast(c, tr("Nothing is missing: turn on Rescrape to scrape them again"))
        // (Once: next time only what is missing again, unless it is ticked anew.)
        else { Scraper.start(c, games, videos, again); again = false; p.edit().remove("scrape_again").apply() }
    }
    Column(Modifier.fillMaxSize()) {
        TopBar(tr("Scrape games"), shell::back)
        if (k == null) { Text(tr("Looking…"), Modifier.padding(20.dp)); return@Column }
        WrapColumn(contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp)) {
            item { ScanRow(tr("Rescrape"), tr("Every game of the selected consoles again. Off: only what is missing."), again) { again = !again; p.edit().putBoolean("scrape_again", again).apply() } }
            item { ScanRow(tr("Scrape videos"), tr("A short clip of each game for Now playing, a few MB each"), videos) { videos = !videos; p.edit().putBoolean("scrape_videos", videos).apply() } }
            item {
                ScanRow(tr("Select all"), null, consoles.isNotEmpty() && picked.size == consoles.size) {
                    setOff(if (picked.size == consoles.size) consoles.map { it.id }.toSet() else emptySet())
                }
            }
            item {
                val n = picked.sumOf { (if (again) k.all[it.id] else k.missing[it.id]).orEmpty().size }
                Column(Modifier.fillMaxWidth().padding(vertical = 8.dp), horizontalAlignment = Alignment.CenterHorizontally) {
                    Button({ scrape() }, Modifier.fillMaxWidth().focusRing(RoundedCornerShape(24.dp))) { Text(if (busy) tr("Stop scraping") else tr("Scrape now")) }
                    Text(when {
                        busy -> job!!.let { tr("{1} of {2}  ·  {3}", (it.done + 1).coerceAtMost(it.total), it.total, it.now) }
                        !job?.why.isNullOrEmpty() -> tr("Stopped: {1}", job!!.why)
                        picked.isEmpty() -> tr("No console selected")
                        n == 0 -> tr("Nothing is missing. Turn on Rescrape to scrape them again.")
                        else -> trPlural(n, "{1} game to scrape", "{1} games to scrape", n.said())
                    }, Modifier.padding(top = 4.dp), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
            }
            items(consoles, key = { it.id }) { s ->
                val games = k.all[s.id].orEmpty().size
                val left = k.missing[s.id].orEmpty().size
                ScanRow(s.name, trPlural(games, "{1} game", "{1} games", games.said()) + "  ·  " + (if (left > 0) tr("{1} not scraped yet", left.said()) else tr("all scraped")), s.id !in off) {
                    setOff(if (s.id in off) off - s.id else off + s.id)
                }
            }
        }
    }
}

/** What the settings say of the account. */
@Composable
fun accountText(shell: Shell): String {
    val v by Scraper.accountVersion.collectAsState()
    val a = remember(v) { Scraper.account(shell.activity) } ?: return tr("Not signed in")
    return tr("Signed in as {1}", a.user)
}

private const val JOIN = "https://www.screenscraper.fr/membreinscription.php"

/** Settings → ScreenScraper Settings: signing in with the user's own account, and where the media are. */
@Composable
fun AccountScreen(shell: Shell) {
    val c = shell.activity
    val scope = rememberCoroutineScope()
    val v by Scraper.accountVersion.collectAsState()
    val account = remember(v) { Scraper.account(c) }
    var name by remember { mutableStateOf("") }
    var password by remember { mutableStateOf("") }
    var asking by remember { mutableStateOf(false) }
    var wrong by remember { mutableStateOf<String?>(null) }
    fun signIn() {
        if (asking || name.isBlank() || password.isEmpty()) return
        asking = true; wrong = null
        scope.launch {
            val r = withContext(Dispatchers.IO) { runCatching { Scraper.signIn(c, name, password) } }
            asking = false
            r.onSuccess { password = ""; name = "" }.onFailure { wrong = it.message ?: tr("ScreenScraper can't be reached") }
        }
    }
    LaunchedEffect(account == null) { if (account != null) wrong = null }
    // The media folder: another app's, or this one's own.
    var media by remember { mutableStateOf(MediaFolder.picked(c)) }
    var tick by remember { mutableStateOf(0) }
    val job by Scraper.progress.collectAsState()
    val there by produceState<Pair<Boolean, Pair<Int, Int>>?>(null, media, tick, job?.ended) {
        value = null
        if (media != null) value = withContext(Dispatchers.IO) { runCatching {
            MediaFolder.forget()
            (MediaFolder.root(c) != null) to MediaFolder.counts(c, shell.db.everything().filter { !it.missing })
        }.getOrNull() }
    }
    val pick = androidx.activity.compose.rememberLauncherForActivityResult(androidx.activity.result.contract.ActivityResultContracts.OpenDocumentTree()) { uri ->
        // (The app's own folder: that is what is used without picking one.)
        if (uri != null) Prefs.treeUriToPath(uri)?.let { p -> val own = p == DataFolder.get(c).path || p.startsWith(HomeFiles.media(c).path); MediaFolder.pick(c, p.takeIf { !own }); media = p.takeIf { !own }; tick++ } ?: toast(c, tr("That folder can't be used. Pick one in the phone's storage or on a memory card."))
    }
    Column(Modifier.fillMaxSize()) {
        TopBar(tr("ScreenScraper Settings"), shell::back)
        WrapColumn(contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp)) {
            item { SettingsGroup(tr("Media folder")) }
            item {
                SettingRow(tr("Downloaded media"), media ?: tr("Retro Tracks folder"), value = tr("Change")) { runCatching { pick.launch(null) }.onFailure { toast(c, tr("This phone has no folder picker")) } }
            }
            item {
                val t = there
                Text(when {
                    media == null -> tr("Already scraped with ES-DE or another app? Pick its downloaded_media folder: its box art and videos are used, and new ones are added there.")
                    t == null -> tr("Looking…")
                    !t.first -> tr("That folder isn't there right now. New media goes into the Retro Tracks folder.")
                    else -> tr("Found for your games: {1} box art, {2} videos. New ones are added there; nothing in it is replaced or deleted.", t.second.first.said(), t.second.second.said())
                }, Modifier.padding(horizontal = 10.dp, vertical = 4.dp), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            if (media != null) item { SettingRow(tr("Use the Retro Tracks folder"), tr("The other folder stays as it is")) { MediaFolder.pick(c, null); media = null } }
            item { SettingsGroup(tr("Account")) }
            item {
                Text(tr("ScreenScraper's pictures and videos are collected by its members. A free account gets you more of them each day."),
                    Modifier.padding(horizontal = 10.dp, vertical = 6.dp), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            if (account != null) {
                item { SettingRow(tr("Signed in as {1}", account.user), if (account.most > 0) tr("{1} of {2} requests used today", account.used.said(), account.most.said()) else null, value = tr("Sign out")) { Scraper.signOut(c) } }
                item { SettingRow(tr("Scrape games"), tr("Box art and videos, console by console")) { shell.open(Screen.Scrape) } }
            } else {
                item {
                    OutlinedTextField(name, { name = it }, Modifier.fillMaxWidth().padding(horizontal = 10.dp, vertical = 4.dp).padField().semantics { contentType = ContentType.Username },
                        label = { Text(tr("User name")) }, singleLine = true, keyboardOptions = KeyboardOptions(imeAction = ImeAction.Next, autoCorrectEnabled = false))
                }
                item {
                    OutlinedTextField(password, { password = it }, Modifier.fillMaxWidth().padding(horizontal = 10.dp, vertical = 4.dp).padField().semantics { contentType = ContentType.Password },
                        label = { Text(tr("Password")) }, singleLine = true, visualTransformation = PasswordVisualTransformation(),
                        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Password, imeAction = ImeAction.Done), keyboardActions = KeyboardActions(onDone = { signIn() }))
                }
                item {
                    Column(Modifier.fillMaxWidth().padding(horizontal = 10.dp, vertical = 8.dp)) {
                        Button({ signIn() }, Modifier.fillMaxWidth().focusRing(RoundedCornerShape(24.dp)), enabled = !asking && name.isNotBlank() && password.isNotEmpty()) {
                            Text(if (asking) tr("Signing in…") else tr("Sign in"))
                        }
                        wrong?.let { Text(it, Modifier.padding(top = 6.dp), color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall) }
                    }
                }
                item { SettingRow(tr("Create a free account"), "screenscraper.fr") { runCatching { c.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(JOIN))) }.onFailure { toast(c, JOIN) } } }
            }
        }
    }
}
