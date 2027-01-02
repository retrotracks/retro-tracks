package app.retrotracks

import android.Manifest
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.provider.Settings
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.focusGroup
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.defaultMinSize
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.focusProperties
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.luminance
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import app.retrotracks.music.MusicNative
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File

// ---- first start -----------------------------------------------------------------------------------------------------

internal fun mayRead() = Environment.isExternalStorageManager()

private fun askToRead(c: Context) {
    val own = Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:" + c.packageName)).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
    runCatching { c.startActivity(own) }.onFailure { runCatching { c.startActivity(Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) } }
}

/** The leave to read files was taken back (Android does that to apps that weren't used for months, too). */
@Composable
fun AccessPage(shell: Shell, onLater: () -> Unit) {
    Page {
        Column(Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(24.dp), horizontalAlignment = Alignment.CenterHorizontally) {
            Spacer(Modifier.height(20.dp))
            GreenScreen("RETRO TRACKS", Modifier.widthIn(max = 380.dp))
            Spacer(Modifier.height(28.dp))
            Column(Modifier.widthIn(max = 560.dp).fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                Text(tr("Allow access to files"), style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold)
                Text(tr("The app may no longer read your game folders. Without that no song can play."), color = MaterialTheme.colorScheme.onSurfaceVariant)
                Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                    Button({ askToRead(shell.activity) }, Modifier.startHere(true).focusRing(RoundedCornerShape(24.dp))) { Text(tr("Open Android's setting")) }
                    OutlinedButton(onLater, Modifier.focusRing(RoundedCornerShape(24.dp))) { Text(tr("Not now")) }
                }
            }
        }
    }
}

/** The first start: leave to read files, where the games are, and where the app's own folder is to be. */
@Composable
fun StartPage(shell: Shell, onDone: () -> Unit) {
    val c = shell.activity
    val db = shell.db
    var tick by remember { mutableIntStateOf(0) }
    val may = remember(shell.resumeTick, tick) { mayRead() }
    var roots by remember { mutableStateOf(db.roots()) }
    fun add(dir: File) { db.setRoots(db.roots() + dir); roots = db.roots() }
    val found by produceState<List<Pair<File, List<ConsoleEntry>>>?>(null, may) { value = if (may) withContext(Dispatchers.IO) { runCatching { db.suggestions() }.getOrDefault(emptyList()) } else null }
    val pick = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        if (uri != null) Prefs.treeUriToPath(uri)?.let { add(File(it)) } ?: toast(c, tr("That folder can't be used. Pick one in the phone's storage or on a memory card."))
    }
    // The app's folder: one from before (another install, another phone's memory card) is suggested first.
    var home by remember { mutableStateOf<File?>(null) }
    var picked by remember { mutableStateOf<File?>(null) }
    val homes by produceState<List<DataFolder.Found>?>(null, may, picked) {
        value = if (may) withContext(Dispatchers.IO) { runCatching { (DataFolder.look(c) + listOfNotNull(picked?.let { DataFolder.about(c, it) })).distinctBy { it.dir.path } }.getOrDefault(emptyList()) } else null
        if (value != null && home == null) home = value?.maxByOrNull { it.games }?.dir ?: DataFolder.get(c)
    }
    val scope = rememberCoroutineScope()
    // The settings that lie there: its game folders are ticked, and the switches below stand as they stood.
    var art by remember { mutableStateOf(BoxArt.on(c)) }
    var share by remember { mutableStateOf(false) }
    var ticked by remember { mutableStateOf(emptySet<String>()) }
    val said by produceState<SettingsFile.Said?>(null, home, homes) {
        val dir = home.takeIf { homes != null }
        value = if (dir == null) null else withContext(Dispatchers.IO) { SettingsFile.read(c, dir) }
        (value?.settings?.get("art_on") as? Boolean)?.let { art = it }
        share = value?.share == true
        // (What the last folder brought goes when another is chosen; what the user ticked stays.)
        val new = value?.folders.orEmpty().map { it.path }.filter { p -> db.roots().none { it.path == p && p !in ticked } }.toSet()
        if (new != ticked) { db.setRoots(db.roots().filter { it.path !in ticked } + new.map(::File)); ticked = new; roots = db.roots() }
    }
    val pickHome = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        if (uri != null) scope.launch {
            val dir = Prefs.treeUriToPath(uri)?.let { DataFolder.within(File(it)) }
            if (dir != null && withContext(Dispatchers.IO) { DataFolder.writable(dir) }) { picked = dir; home = dir }
            else toast(c, tr("That folder can't be used. Pick one in the phone's storage or on a memory card."))
        }
    }
    fun finish() {
        home?.let { dir ->
            DataFolder.set(c, dir)
            (said ?: SettingsFile.read(c, dir))?.let { s -> runCatching { SettingsFile.take(c, dir, s, setOf("art_on")) }.onFailure { e -> Jobs.note(c, "The settings of before: $e") } }
        }
        BoxArt.setOn(c, art)
        // (Asked and answered here, one way or the other.)
        if (said?.share == true) SoundShare.set(c, share)
        shell.library.refresh(c); onDone()
    }
    val notes = rememberLauncherForActivityResult(ActivityResultContracts.RequestPermission()) { finish() }
    Page {
        Column(Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(24.dp), horizontalAlignment = Alignment.CenterHorizontally) {
            Spacer(Modifier.height(20.dp))
            GreenScreen("RETRO TRACKS", Modifier.widthIn(max = 380.dp))
            Spacer(Modifier.height(20.dp))
            Column(Modifier.widthIn(max = 560.dp).fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                Text(tr("The music in your own games, as a music library."), Modifier.fillMaxWidth(), style = MaterialTheme.typography.titleMedium, textAlign = TextAlign.Center)
                Text(tr("Your games are only read, never changed. No account, no ads, no tracking."), Modifier.fillMaxWidth(), style = MaterialTheme.typography.bodyMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant, textAlign = TextAlign.Center)
                Spacer(Modifier.height(8.dp))
                if (!may) {
                    Text(tr("Allow access to files"), style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold)
                    Text(tr("Android asks this once, so the app can read your game folders."), color = MaterialTheme.colorScheme.onSurfaceVariant)
                    Button({ askToRead(c) }, Modifier.startHere(true).focusRing(RoundedCornerShape(24.dp))) { Text(tr("Open Android's setting")) }
                } else {
                    Text(tr("Where are your games?"), style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold)
                    Text(tr("Pick the folder that holds a folder for each console, such as ROMs."), color = MaterialTheme.colorScheme.onSurfaceVariant)
                    val shown = found
                    if (shown == null) Text(tr("Looking for game folders…"), color = MaterialTheme.colorScheme.onSurfaceVariant)
                    else for ((dir, consoles) in shown.take(6)) {
                        val on = roots.any { it.path == dir.path }
                        FolderCard(dir.path.short(), consoles.joinToString(", ") { it.name }, on) { if (on) { db.setRoots(roots.filter { it.path != dir.path }); roots = db.roots() } else add(dir) }
                    }
                    for (r in roots) if (shown != null && shown.take(6).none { it.first.path == r.path }) FolderCard(r.path.short(), null, true) { db.setRoots(roots.filter { it.path != r.path }); roots = db.roots() }
                    OutlinedButton({ pick.launch(null) }, Modifier.startHere(roots.isEmpty()).focusRing(RoundedCornerShape(24.dp))) { Text(tr("Pick a folder")) }
                    Spacer(Modifier.height(8.dp))
                    Text(tr("Retro Tracks folder"), style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold)
                    Text(tr("Keeps your playlists, song names, scans, settings, box art and kept music. It stays when the app is deleted, and a new install finds it again."),
                        color = MaterialTheme.colorScheme.onSurfaceVariant)
                    val before = homes.orEmpty()
                    // One from before, the top of the phone's storage and of each card, and what was picked.
                    val places = (before.map { it.dir } + DataFolder.storages(c).map { File(it, DataFolder.NAME) } + listOfNotNull(picked)).distinctBy { it.path }
                    if (homes != null) for (dir in places) FolderCard(placeName(dir), before.firstOrNull { it.dir.path == dir.path }?.let { tr("From before: {1}", it.words()) }, home?.path == dir.path) { home = dir }
                    OutlinedButton({ pickHome.launch(null) }, Modifier.focusRing(RoundedCornerShape(24.dp))) { Text(tr("Another place")) }
                    Spacer(Modifier.height(4.dp))
                    ChoiceRow(tr("Box art"), listOf("off" to tr("Off"), "on" to tr("On")), if (art) "on" else "off", default = "on", inset = false,
                        note = tr("Asks the libretro collection for a picture by the game's title, on Wi-Fi. Besides that the app only looks for updates when it opens; Settings can turn that off.")) { art = it == "on" }
                    // (Sharing was on before: it only goes on when that can be seen, and switched off, here.)
                    if (said?.share == true) ChoiceRow(tr("Share my scans"), listOf("off" to tr("Off"), "on" to tr("On")), if (share) "on" else "off", default = "off", inset = false,
                        note = tr("As before. Sends what your scans found in games the database doesn't know yet, and song names you typed.")) { share = it == "on" }
                    Button({ if (Build.VERSION.SDK_INT >= 33) notes.launch(Manifest.permission.POST_NOTIFICATIONS) else finish() },
                        Modifier.fillMaxWidth().startHere(roots.isNotEmpty()).focusRing(RoundedCornerShape(24.dp)), enabled = roots.isNotEmpty() && home != null) { Text(tr("Continue")) }
                }
            }
        }
    }
}

private fun String.short(): String {
    val phone = Environment.getExternalStorageDirectory().path
    if (this == phone) return tr("The phone's storage")
    if (startsWith("$phone/")) return removePrefix("$phone/")
    // "/storage/1234-5678/ROMs"
    return if (startsWith("/storage/")) tr("Card") + ": " + removePrefix("/storage/").substringAfter('/', "").ifEmpty { "/" } else this
}

@Composable
private fun FolderCard(title: String, about: String?, on: Boolean, onClick: () -> Unit) {
    val shape = RoundedCornerShape(12.dp)
    Row(Modifier.fillMaxWidth().focusRing(shape, zoom = false).clip(shape).background(if (on) MaterialTheme.colorScheme.primary.copy(alpha = 0.18f) else MaterialTheme.colorScheme.surfaceContainerHigh)
        .toggleable(on, role = Role.Checkbox) { onClick() }.padding(horizontal = 14.dp, vertical = 10.dp), verticalAlignment = Alignment.CenterVertically) {
        Column(Modifier.weight(1f)) {
            Text(title, fontWeight = FontWeight.SemiBold, maxLines = 1, overflow = TextOverflow.Ellipsis)
            if (!about.isNullOrEmpty()) Text(about, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 2, overflow = TextOverflow.Ellipsis)
        }
        Text(if (on) "✓" else "＋", Modifier.padding(start = 10.dp).clearAndSetSemantics { }, style = MaterialTheme.typography.titleLarge, color = MaterialTheme.colorScheme.primary)
    }
}

// ---- game folders ----------------------------------------------------------------------------------------------------

/** Settings → Game folders: where the games are, and which console each folder is for. */
@Composable
fun FoldersScreen(shell: Shell) {
    val c = shell.activity
    val db = shell.db
    val version by shell.library.version.collectAsState()
    val reading by shell.library.reading.collectAsState()
    var tick by remember { mutableIntStateOf(0) }
    val roots = remember(tick, version) { db.roots() }
    val folders by produceState<List<Pair<GameFolder, Int>>?>(null, tick, version) {
        value = withContext(Dispatchers.IO) {
            val games = db.everything()
            db.folders().map { f -> f to games.count { it.path.startsWith(f.dir.path + "/") } }
        }
    }
    var removing by remember { mutableStateOf<File?>(null) }
    var asking by remember { mutableStateOf<GameFolder?>(null) }
    fun changed() { tick++; shell.library.refresh(c) }
    val pick = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        if (uri != null) Prefs.treeUriToPath(uri)?.let { db.setRoots(db.roots() + File(it)); changed() } ?: toast(c, tr("That folder can't be used. Pick one in the phone's storage or on a memory card."))
    }
    Column(Modifier.fillMaxSize()) {
        TopBar(tr("Game folders"), shell::back)
        WrapColumn(contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp)) {
            if (!mayRead()) item { SettingRow(tr("Allow access to files"), tr("The app can't read your game folders yet"), value = tr("Open")) { askToRead(c) } }
            items(roots, key = { "root " + it.path }) { r -> SettingRow(r.path.short(), if (r.isDirectory) null else tr("Not there now"), value = tr("Remove")) { removing = r } }
            item { SettingRow(tr("Add a folder"), tr("One that holds a folder for each console, or one console's games")) { pick.launch(null) } }
            item { SettingRow(tr("Read the folders again"), if (reading) tr("Reading…") else trPlural(db.everything().size, "{1} game", "{1} games", db.everything().size)) { changed() } }
            val l = folders.orEmpty()
            if (l.isNotEmpty()) item { SettingsGroup(tr("Console folders")) }
            // (Two of one name, on the phone and on a card: with the folder they are in.)
            val named = l.groupingBy { it.first.dir.name.lowercase() }.eachCount()
            items(l, key = { "dir " + it.first.dir.path }) { (f, n) ->
                SettingRow(if ((named[f.dir.name.lowercase()] ?: 0) > 1) f.dir.path.short() else f.dir.name, when {
                    f.leftOut -> tr("Left out")
                    f.console == null -> tr("No console by this name")
                    !f.readable -> f.console.name + "  ·  " + tr("its music can't be read yet")
                    else -> f.console.name + "  ·  " + trPlural(n, "{1} game", "{1} games", n)
                }, value = tr("Select system")) { asking = f }
            }
        }
    }
    removing?.let { r ->
        ConfirmDialog(tr("Remove this folder?"), tr("Its games leave the list. The files stay where they are."), tr("Remove"), tr("Cancel"),
            onYes = { removing = null; db.setRoots(db.roots().filter { it.path != r.path }); changed() }, onNo = { removing = null })
    }
    asking?.let { f ->
        ChoiceDialog(tr("What is in “{1}”?", f.dir.name), listOf(
            tr("Go by its name") to { db.setConsole(f.dir, null); changed() },
            tr("Leave it out") to { db.setConsole(f.dir, ""); changed() },
        ) + shell.systems.filter { it.id in Soundtracks.OWN }.sortedBy { it.name }.map { s -> s.name to { db.setConsole(f.dir, s.id); changed() } }) { asking = null }
    }
}

// ---- keys ------------------------------------------------------------------------------------------------------------

/** Settings → Keys: files of the user's own that some consoles' games need. The app brings none. */
@Composable
fun KeyFilesScreen(shell: Shell) {
    val c = shell.activity
    val scope = rememberCoroutineScope()
    var tick by remember { mutableIntStateOf(0) }
    class Kind(val title: String, val file: File, val about: String, val good: (ByteArray) -> Boolean, val then: () -> Unit)
    val kinds = remember {
        listOf(
            Kind("Nintendo Switch", Keys.switch(c), tr("prod.keys from your own console"), { b -> b.decodeToString().let { "header_key" in it && "key_area_key_application_00" in it } }) { MusicNative.switchKeys(Keys.switch(c).path) },
            Kind("Wii", Keys.wii(c), tr("wii.bin: a file with the Wii's common key"), { true }) { },
            Kind("Famicom Disk System", Keys.famicomDisk(c), tr("disksys.rom from your own console"), { b -> b.size in 8192..8208 }) { MusicNative.fdsBios(Keys.famicomDisk(c).path) },
            Kind("ColecoVision", Keys.coleco(c), tr("colecovision.rom from your own console"), { b -> b.size == 8192 && b[0] == 0x31.toByte() && b[1] == 0xB9.toByte() }) { MusicNative.fdsBios(Keys.coleco(c).path) },
            Kind("Atari 5200", Keys.atari5200(c), tr("5200.rom from your own console"), { b -> b.size == 2048 && b[1024] == 0x6C.toByte() && b[1025] == 0.toByte() && b[1026] == 2.toByte() }) { MusicNative.fdsBios(Keys.atari5200(c).path) },
            Kind("Atari 800XL", Keys.atariComputer(c, "ATARIXL.ROM"), tr("ATARIXL.ROM from your own computer"), { b -> b.size == 16384 && b[0x2459] == 0x4C.toByte() && b[0x3FFC] == 0xAA.toByte() && b[0x3FFD] == 0xC2.toByte() }) { MusicNative.fdsBios(Keys.atariComputer(c, "ATARIXL.ROM").path) },
            Kind("Atari 800", Keys.atariComputer(c, "ATARIOSB.ROM"), tr("ATARIOSB.ROM, for a few older games"), { b -> b.size == 10240 && b[0xC59] == 0x4C.toByte() }) { MusicNative.fdsBios(Keys.atariComputer(c, "ATARIOSB.ROM").path) },
            Kind("Atari ST", Keys.atariSt(c), tr("tos.img (TOS 1.02) from your own computer"), { b -> b.size == 196608 && b[0] == 0x60.toByte() && b[2] == 1.toByte() && b[3] == 2.toByte() }) { MusicNative.fdsBios(Keys.atariSt(c).path) },
            Kind("Amiga 500", Keys.amiga(c), tr("kick34005.A500 (Kickstart 1.3) from your own computer"), { b -> b.size == 262144 && b[0] == 0x11.toByte() && b[1] == 0x11.toByte() && b[2] == 0x4E.toByte() && b[13] == 0x22.toByte() }) { MusicNative.fdsBios(Keys.amiga(c).path) },
            Kind("VIC-20 KERNAL", Keys.vic20(c, "vic20-kernal.bin"), tr("vic20-kernal.bin from your own computer"), { b -> b.size == 8192 && b[0] == 0x0F.toByte() && b[1] == 0xDC.toByte() }) { MusicNative.fdsBios(Keys.vic20(c, "vic20-kernal.bin").path) },
            Kind("VIC-20 BASIC", Keys.vic20(c, "vic20-basic.bin"), tr("vic20-basic.bin from your own computer"), { b -> b.size == 8192 && b[0] == 0x78.toByte() && b[1] == 0xE3.toByte() }) { MusicNative.fdsBios(Keys.vic20(c, "vic20-basic.bin").path) },
            Kind("Commodore 64 KERNAL", Keys.c64(c, "c64-kernal.bin"), tr("c64-kernal.bin from your own computer"), { b -> b.size == 8192 && b[0] == 0x85.toByte() && b[1] == 0x56.toByte() }) { MusicNative.fdsBios(Keys.c64(c, "c64-kernal.bin").path) },
            Kind("Commodore 64 BASIC", Keys.c64(c, "c64-basic.bin"), tr("c64-basic.bin from your own computer"), { b -> b.size == 8192 && b[0] == 0x94.toByte() && b[1] == 0xE3.toByte() }) { MusicNative.fdsBios(Keys.c64(c, "c64-basic.bin").path) },
            Kind("Commodore 1541", Keys.c64(c, "drive-1541.bin"), tr("drive-1541.bin from your own disk drive, for disks"), { b -> b.size == 16384 && b[0x3FFC] == 0xA0.toByte() && b[0x3FFD] == 0xEA.toByte() }) { MusicNative.fdsBios(Keys.c64(c, "drive-1541.bin").path) },
            Kind("Rock Band", Keys.harmonix(c), tr("harmonix.keys, for Rock Band's locked songs"), { b -> b.decodeToString().let { it.contains("hv_key_", true) && it.contains("hidden_key_11", true) } }) { MusicNative.harmonixKeys(Keys.harmonix(c).path) },
        )
    }
    var asked by remember { mutableStateOf<Kind?>(null) }
    var removing by remember { mutableStateOf<Kind?>(null) }
    // What is there: imported here, or put into the folder by hand. True: it is what it should be, and is used from now on.
    val there by produceState(emptyMap<String, Boolean>(), tick, shell.resumeTick) {
        value = withContext(Dispatchers.IO) {
            kinds.filter { it.file.isFile }.associate { k ->
                k.title to runCatching { if (k.file.name == "wii.bin") MusicNative.wiiKeyFrom(k.file.path) else (k.file.length() in 1..(4L shl 20) && k.good(k.file.readBytes())).also { if (it) k.then() } }.getOrDefault(false)
            }
        }
    }
    // (null: still looking)
    val dolphin by produceState<Boolean?>(null, tick, shell.resumeTick) { value = withContext(Dispatchers.IO) { if (Keys.hasDolphin(c) || Keys.wii(c).isFile) Keys.loadWii(c) else false } }
    val pick = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        val k = asked; asked = null
        if (uri != null && k != null) scope.launch {
            val ok = withContext(Dispatchers.IO) {
                if (k.file.name == "wii.bin") Keys.take(c, uri, k.file, most = 64 shl 20, good = k.good) && (MusicNative.wiiKeyFrom(k.file.path).also { if (!it) k.file.delete() })
                else Keys.take(c, uri, k.file, good = k.good).also { if (it) k.then() }
            }
            tick++
            toast(c, if (ok) tr("Imported. Scan its games again for their music.") else tr("That isn't the right file"))
        }
    }
    Column(Modifier.fillMaxSize()) {
        TopBar(tr("Keys"), shell::back)
        WrapColumn(contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp)) {
            item {
                Text(tr("Games of these consoles are locked. The app comes without console keys: use the ones from your own console. They are kept in “keys” in your Retro Tracks folder. You can put them there yourself, too."),
                    Modifier.padding(horizontal = 10.dp, vertical = 6.dp), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            items(kinds, key = { it.title }) { k ->
                val good = there[k.title]; val here = good != null
                val wii = k.file.name == "wii.bin"
                SettingRow(k.title, when {
                    wii && !here && dolphin == true -> tr("Ready: Dolphin is installed")
                    good == true -> tr("Imported")
                    good == false -> tr("{1} isn't the right file", k.file.name)
                    wii -> k.about + ". " + tr("Or install the Dolphin emulator.")
                    else -> k.about
                }, value = if (here) tr("Remove") else tr("Import")) {
                    if (here) removing = k else if (!HomeFiles.ready(c)) toast(c, tr("The Retro Tracks folder isn't there right now")) else { asked = k; pick.launch(arrayOf("*/*")) }
                }
            }
        }
    }
    removing?.let { k ->
        ConfirmDialog(tr("Remove the {1} keys?", k.title), tr("{1} goes to the recycle bin.", k.file.name), tr("Remove"), tr("Cancel"), onYes = {
            removing = null
            scope.launch {
                val stuck = withContext(Dispatchers.IO) { RecycleBin.put(c, DataItem(DataKind.KEYS, "", k.title, listOf(k.file), 1, k.file.length(), k.file.lastModified())) }
                if (stuck.isNotEmpty()) toast(c, tr("It could not be moved"))
                tick++
            }
        }, onNo = { removing = null })
    }
}

// ---- about -----------------------------------------------------------------------------------------------------------

/** Where the source code is, and where to write when something is wrong. */
const val SOURCE = "https://github.com/retrotracks/retro-tracks"

/** Settings → About: the version, the log, and the licences of what is in the app. */
@Composable
fun AboutScreen(shell: Shell) {
    val c = shell.activity
    val licences = remember { c.assets.list("licences").orEmpty().sortedBy { it.lowercase() } }
    Column(Modifier.fillMaxSize()) {
        TopBar(tr("About"), shell::back)
        WrapColumn(contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp)) {
            item {
                Column(Modifier.fillMaxWidth().padding(10.dp), horizontalAlignment = Alignment.CenterHorizontally) {
                    GreenScreen("RETRO TRACKS", Modifier.widthIn(max = 280.dp))
                    Text(tr("Version {1}", BuildConfig.VERSION_NAME), Modifier.padding(top = 10.dp), color = MaterialTheme.colorScheme.onSurfaceVariant)
                    Text("© 2026 Retro Tracks", Modifier.padding(top = 2.dp), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    Text(tr("Free software under the AGPL-3.0, without any warranty. The music belongs to its makers: this app plays what is in your own games and hands out none."),
                        Modifier.padding(top = 8.dp).widthIn(max = 560.dp), style = MaterialTheme.typography.bodySmall, textAlign = TextAlign.Center)
                }
            }
            if (SOURCE.isNotEmpty()) item {
                SettingRow(tr("Source code and reports"), SOURCE.removePrefix("https://")) {
                    runCatching { c.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(SOURCE))) }.onFailure { toast(c, SOURCE) }
                }
            }
            item {
                SettingRow(tr("Share the log"), tr("When something goes wrong: what the app did, with your games' file names")) {
                    runCatching { shareText(c, Jobs.file(c)) }.onFailure { Jobs.note(c, "Sharing the log: $it"); toast(c, tr("The log can't be shared: {1}", it.message.orEmpty())) }
                }
            }
            item { SettingsGroup(tr("Made with")) }
            items(licences, key = { it }) { f -> SettingRow(f.removeSuffix(".txt")) { shell.open(Screen.Licence(f)) } }
        }
    }
}

@Composable
fun LicenceScreen(shell: Shell, name: String) {
    val c = shell.activity
    val text = remember(name) { runCatching { c.assets.open("licences/$name").use { it.readBytes().decodeToString() } }.getOrDefault("") }
    // (By paragraphs, so a long licence is quick to show.)
    val parts = remember(text) { text.replace("\r\n", "\n").split(Regex("\n{2,}")) }
    Column(Modifier.fillMaxSize()) {
        TopBar(name.removeSuffix(".txt"), shell::back)
        WrapColumn(contentPadding = PaddingValues(horizontal = 18.dp, vertical = 8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            items(parts) { p -> Text(p, style = MaterialTheme.typography.bodySmall) }
        }
    }
}

// ---- button hints ----------------------------------------------------------------------------------------------------

private fun hintsFor(s: Screen): List<Pair<List<String>, String>> = when {
    // Songs or games are being ticked: the buttons tick and export.
    SoundtrackPages.selecting && s != Screen.NowPlaying -> listOf(listOf("A") to tr("Select"), listOf("X") to tr("Export"), listOf("Select") to tr("More"), listOf("B") to tr("Done"))
    s == Screen.Soundtracks -> listOfNotNull(listOf("A") to (if (SoundtrackPages.tab == 2) tr("Play") else tr("Open")), listOf("LB", "RB") to tr("Tab"),
        (listOf("X") to tr("Favourite")).takeIf { SoundtrackPages.tab == 2 }, listOf("Y") to tr("Now playing"),
        (listOf("Select") to tr("More")).takeIf { SoundtrackPages.tab == 1 || SoundtrackPages.tab == 2 }, listOf("Start") to tr("Menu"))
    s is Screen.SoundtrackConsole -> listOf(listOf("A") to tr("Open"), listOf("B") to tr("Back"), listOf("X") to tr("Shuffle"), listOf("Y") to tr("Now playing"), listOf("Select") to tr("More"),
        listOf("Start") to tr("Menu"))
    s is Screen.Soundtrack -> listOf(listOf("A") to tr("Play"), listOf("B") to tr("Back"), listOf("X") to tr("Favourite"), listOf("LB", "RB") to tr("Music / Sounds"), listOf("Y") to tr("Now playing"),
        listOf("Select") to tr("More"), listOf("Start") to tr("Menu"))
    s is Screen.SongList -> listOf(listOf("A") to tr("Play"), listOf("B") to tr("Back"), listOf("X") to tr("Favourite"), listOf("Y") to tr("Now playing"), listOf("Select") to tr("More"),
        listOf("Start") to tr("Menu"))
    s == Screen.SoundtrackSearch -> listOf(listOf("A") to tr("Select"), listOf("B") to tr("Back"), listOf("X") to tr("Favourite"), listOf("Y") to tr("Now playing"), listOf("Select") to tr("More"),
        listOf("Start") to tr("Menu"))
    s == Screen.NowPlaying -> listOf(listOf("A") to tr("Press"), listOf("B") to tr("Back"), listOf("LB", "RB") to tr("Previous/next"), listOf("LT", "RT") to tr("10 seconds"), listOf("X") to tr("Favourite"),
        listOf("Y") to tr("Shuffle"), listOf("Select") to tr("Repeat"), listOf("Start") to tr("Menu"))
    else -> listOf(listOf("A") to tr("Select"), listOf("B") to tr("Back"))
}

/** What the controller's buttons do here, along the bottom; a tap on one presses it. */
@Composable
fun HintBar(screen: Screen, modifier: Modifier = Modifier, onPress: (String) -> Unit) {
    val ink = MaterialTheme.colorScheme.onBackground
    BoxWithConstraints(modifier.fillMaxWidth()) {
        fun width(h: Pair<List<String>, String>) = h.first.sumOf { 12 + it.length * 6 } + 4 + h.second.length * 6.4 + 10
        var hints = hintsFor(screen)
        for (drop in listOf("LT", "LB", "X")) {
            if (hints.sumOf { width(it) } <= maxWidth.value - 24) break
            hints = hints.filter { it.first.first() != drop }
        }
        Row(Modifier.fillMaxWidth().focusProperties { canFocus = false }.focusGroup().height(30.dp).padding(horizontal = 12.dp),
            horizontalArrangement = Arrangement.spacedBy(10.dp, Alignment.End), verticalAlignment = Alignment.CenterVertically) {
            for ((buttons, action) in hints) Row(Modifier.clip(RoundedCornerShape(50)).focusProperties { canFocus = false }.clickable { onPress(buttons.first()) }.padding(horizontal = 3.dp, vertical = 1.dp),
                verticalAlignment = Alignment.CenterVertically) {
                buttons.forEachIndexed { i, b ->
                    if (i > 0) Spacer(Modifier.width(3.dp))
                    Box(Modifier.clip(RoundedCornerShape(50)).background(ink.copy(alpha = 0.9f)).focusProperties { canFocus = false }.clickable { onPress(b) }
                        .defaultMinSize(minWidth = 15.dp, minHeight = 15.dp).padding(horizontal = 4.dp), contentAlignment = Alignment.Center) {
                        Text(b, fontSize = 10.sp, fontWeight = FontWeight.Bold, color = if (ink.luminance() > 0.5f) Color(0xFF1B1B1F) else Color.White, maxLines = 1)
                    }
                }
                Text(action.uppercase(), Modifier.padding(start = 4.dp), fontSize = 10.sp, fontWeight = FontWeight.SemiBold, color = ink.copy(alpha = 0.9f), maxLines = 1)
            }
        }
    }
}
