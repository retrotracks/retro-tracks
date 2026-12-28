package app.retrotracks

import android.content.Context
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Check
import androidx.compose.material3.ColorScheme
import androidx.compose.material3.Icon
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.ui.graphics.compositeOver
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.ExperimentalTextApi
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.Font
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontVariation
import androidx.compose.ui.unit.Density
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import kotlin.math.roundToInt
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ColorFilter
import androidx.compose.ui.graphics.FilterQuality
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.painter.BitmapPainter
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.graphics.vector.addPathNodes
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import coil.ImageLoader
import coil.compose.AsyncImage
import coil.decode.SvgDecoder

/** Dark, light, or as the phone is set. */
object Look {
    val MODES = listOf("dark", "light", "phone")
    var mode by mutableStateOf("dark")
        private set
    /** Scan lines and a soft dark edge over the whole app, like an old TV. */
    var crt by mutableStateOf(true)
        private set
    /** How many games stand in a row (on the upright phone; lying down as many as fit at that size). */
    var columns by mutableIntStateOf(2)
        private set
    /** The two accent colours: buttons, bars and ticks; the chosen tab. */
    var main by mutableStateOf(Accent.GREEN)
        private set
    var second by mutableStateOf(Accent.BERRY)
        private set
    fun load(c: Context) {
        val p = Soundtracks.prefs(c)
        mode = p.getString("look", "dark") ?: "dark"; crt = p.getBoolean("crt", true); columns = p.getInt("columns", 2).coerceIn(2, 4)
        main = Accent.of(p.getString("accent_main", null)) ?: Accent.GREEN; second = Accent.of(p.getString("accent_second", null)) ?: Accent.BERRY
    }
    fun setColumns(c: Context, n: Int) { columns = n; Soundtracks.prefs(c).edit().putInt("columns", n).apply() }
    fun setMain(c: Context, a: Accent) { main = a; Soundtracks.prefs(c).edit().putString("accent_main", a.name).apply() }
    fun setSecond(c: Context, a: Accent) { second = a; Soundtracks.prefs(c).edit().putString("accent_second", a.name).apply() }
    fun setCrt(c: Context, on: Boolean) { crt = on; Soundtracks.prefs(c).edit().putBoolean("crt", on).apply() }
    fun set(c: Context, m: String) { mode = m; Soundtracks.prefs(c).edit().putString("look", m).apply() }
    val dark: Boolean @Composable get() = when (mode) { "light" -> false; "phone" -> isSystemInDarkTheme(); else -> true }
}

/** The accent colours to choose from: what old consoles and their buttons were made of. */
enum class Accent(val label: String, val color: Color) {
    GREEN("Green screen", Color(0xFFB9D62F)), BERRY("Berry", Color(0xFFE66A9F)), RED("Red", Color(0xFFFF6B5E)), ORANGE("Orange", Color(0xFFFF9D45)),
    YELLOW("Dandelion", Color(0xFFFFCB3D)), KIWI("Kiwi", Color(0xFF7FD957)), TEAL("Teal", Color(0xFF35CDB4)), SKY("Sky", Color(0xFF5CB9F7)),
    BLUE("Blue", Color(0xFF7D9BFF)), GRAPE("Grape", Color(0xFFB08CF5)), PINK("Pink", Color(0xFFFF9BC8)), GREY("Grey", Color(0xFFC9C6BE));
    companion object { fun of(name: String?) = entries.firstOrNull { it.name == name } }
}

// After the icon: a grey handheld with a green screen and berry-coloured buttons.
private val DARK = darkColorScheme(
    primary = Color(0xFFB9D62F), onPrimary = Color(0xFF1B2300), primaryContainer = Color(0xFF3D4C00), onPrimaryContainer = Color(0xFFD9F36A),
    secondary = Color(0xFFE66A9F), onSecondary = Color(0xFF4A0A28), secondaryContainer = Color(0xFF55203A), onSecondaryContainer = Color(0xFFFFD9E5),
    tertiary = Color(0xFF9FA3C4), onTertiary = Color(0xFF23263F),
    background = Color(0xFF15151A), onBackground = Color(0xFFE9E7E2), surface = Color(0xFF15151A), onSurface = Color(0xFFE9E7E2),
    surfaceVariant = Color(0xFF2B2B33), onSurfaceVariant = Color(0xFFB4B2B0), outline = Color(0xFF7D7C80), outlineVariant = Color(0xFF3B3B44),
    surfaceContainerLowest = Color(0xFF0F0F13), surfaceContainerLow = Color(0xFF1B1B21), surfaceContainer = Color(0xFF202027),
    surfaceContainerHigh = Color(0xFF292930), surfaceContainerHighest = Color(0xFF34343D), error = Color(0xFFFF8A80), onError = Color(0xFF5F0A0A),
)
private val LIGHT = lightColorScheme(
    primary = Color(0xFF93214F), onPrimary = Color.White, primaryContainer = Color(0xFFFFD9E5), onPrimaryContainer = Color(0xFF3D0720),
    secondary = Color(0xFF55590F), onSecondary = Color.White, secondaryContainer = Color(0xFFDCE59A), onSecondaryContainer = Color(0xFF191B00),
    tertiary = Color(0xFF54587A), onTertiary = Color.White,
    background = Color(0xFFDCD9D2), onBackground = Color(0xFF211F26), surface = Color(0xFFDCD9D2), onSurface = Color(0xFF211F26),
    surfaceVariant = Color(0xFFC9C5BD), onSurfaceVariant = Color(0xFF4A4750), outline = Color(0xFF7B7781), outlineVariant = Color(0xFFB9B5AF),
    surfaceContainerLowest = Color(0xFFF1EFEA), surfaceContainerLow = Color(0xFFE6E3DD), surfaceContainer = Color(0xFFE3E0DA),
    surfaceContainerHigh = Color(0xFFCFCBC4), surfaceContainerHighest = Color(0xFFC4C0B8),
)

private fun hsl(c: Color, light: Float, most: Float = 1f): Color {
    val v = FloatArray(3)
    androidx.core.graphics.ColorUtils.colorToHSL(c.toArgb(), v)
    return Color.hsl(v[0], v[1].coerceAtMost(most), light)
}

/** The app's colours with the accents that were chosen (its own two are made by hand). */
private fun colors(dark: Boolean, main: Accent, second: Accent): ColorScheme {
    val own = if (dark) DARK else LIGHT
    if (main == Accent.GREEN && second == Accent.BERRY) return own
    val a = main.color; val b = second.color
    return if (dark) own.copy(
        primary = if (main == Accent.GREEN) own.primary else a, onPrimary = if (main == Accent.GREEN) own.onPrimary else hsl(a, 0.08f),
        primaryContainer = if (main == Accent.GREEN) own.primaryContainer else hsl(a, 0.2f, 0.75f), onPrimaryContainer = if (main == Accent.GREEN) own.onPrimaryContainer else hsl(a, 0.86f),
        secondary = if (second == Accent.BERRY) own.secondary else b, onSecondary = if (second == Accent.BERRY) own.onSecondary else hsl(b, 0.1f),
        secondaryContainer = if (second == Accent.BERRY) own.secondaryContainer else hsl(b, 0.23f, 0.5f), onSecondaryContainer = if (second == Accent.BERRY) own.onSecondaryContainer else hsl(b, 0.9f))
    else own.copy(
        primary = hsl(a, 0.27f), onPrimary = Color.White, primaryContainer = hsl(a, 0.87f), onPrimaryContainer = hsl(a, 0.12f),
        secondary = hsl(b, 0.3f), onSecondary = Color.White, secondaryContainer = hsl(b, 0.82f), onSecondaryContainer = hsl(b, 0.13f))
}

/** DM Sans, one file that holds every weight. */
@OptIn(ExperimentalTextApi::class)
internal val APP_FONT = FontFamily(listOf(FontWeight.Light, FontWeight.Normal, FontWeight.Medium, FontWeight.SemiBold, FontWeight.Bold).map {
    Font(R.font.dm_sans, it, variationSettings = FontVariation.Settings(FontVariation.weight(it.weight), FontVariation.Setting("opsz", 18f)))
})
private val LETTERS = Typography().run {
    fun TextStyle.ours() = copy(fontFamily = APP_FONT)
    Typography(displayLarge.ours(), displayMedium.ours(), displaySmall.ours(), headlineLarge.ours(), headlineMedium.ours(), headlineSmall.ours(),
        titleLarge.ours(), titleMedium.ours(), titleSmall.ours(), bodyLarge.ours(), bodyMedium.ours(), bodySmall.ours(), labelLarge.ours(), labelMedium.ours(), labelSmall.ours())
}

@Composable
fun RetroTracksTheme(content: @Composable () -> Unit) {
    val dark = Look.dark; val main = Look.main; val second = Look.second
    // On a phone everything is drawn a little smaller, so that more fits.
    val screen = LocalConfiguration.current; val density = LocalDensity.current
    val size = if (minOf(screen.screenWidthDp, screen.screenHeightDp) < 480) 0.85f else 1f
    MaterialTheme(colorScheme = remember(dark, main, second) { colors(dark, main, second) }, typography = LETTERS) {
        CompositionLocalProvider(LocalDensity provides Density(density.density * size, density.fontScale), content = content)
    }
}

/** The games' grid: as many in a row as was chosen. */
@Composable
fun gameCells(): GridCells {
    val w = LocalConfiguration.current
    val n = Look.columns
    return GridCells.Fixed(if (w.screenWidthDp > w.screenHeightDp) maxOf(n, (n * w.screenWidthDp / w.screenHeightDp.toFloat()).roundToInt()) else n)
}

/** One of the accent colours, picked from a row of dots. */
@Composable
fun AccentRow(title: String, note: String, chosen: Accent, onPick: (Accent) -> Unit) {
    Column(Modifier.fillMaxWidth().padding(vertical = 6.dp)) {
        Text(title, Modifier.padding(horizontal = 10.dp), style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.Bold)
        Text("$note  ·  ${tr(chosen.label)}", Modifier.padding(horizontal = 10.dp), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        Row(Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()).padding(horizontal = 8.dp, vertical = 6.dp), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            for (a in Accent.entries) Box(Modifier.rememberedRow("$title ${a.name}").focusRing(CircleShape).size(40.dp).clip(CircleShape)
                .semantics { contentDescription = tr(a.label) }.selectable(a == chosen, role = Role.RadioButton) { onPick(a) }.padding(4.dp).clip(CircleShape).background(a.color), contentAlignment = Alignment.Center) {
                if (a == chosen) Icon(Icons.Filled.Check, null, Modifier.size(20.dp), tint = Color(0xFF1B1B1F))
            }
        }
    }
}

/** A page's background: a little of the first accent colour at the top. */
@Composable
fun Page(content: @Composable BoxScope.() -> Unit) {
    val c = MaterialTheme.colorScheme
    Box(Modifier.fillMaxSize().background(Brush.verticalGradient(0f to c.primary.copy(alpha = 0.16f).compositeOver(c.background), 0.5f to c.background)), content = content)
}

/** The app's name on a little green screen, as on its icon: dark pixels, each letter with a faint shadow. */
@Composable
fun GreenScreen(text: String, modifier: Modifier = Modifier) {
    val picture = remember(text) {
        val p = Pixels(text.length * 4 + 5, 13)
        p.clear(0x9BBC0F)
        p.text(4, 5, text, 0x7F9E12); p.text(3, 4, text, 0x0F380F)
        p.upload(); p
    }
    Box(modifier.clip(RoundedCornerShape(10.dp)).background(Color(0xFF56586C)).padding(7.dp)) {
        Image(BitmapPainter(picture.image, filterQuality = FilterQuality.None), text, Modifier.fillMaxWidth().aspectRatio(picture.w / picture.h.toFloat()), contentScale = ContentScale.FillBounds)
    }
}

object AppIcons {
    val Pause by lazy {
        ImageVector.Builder("Pause", 24.dp, 24.dp, 24f, 24f).apply { addPath(addPathNodes("M6 19h4V5H6v14zm8-14v14h4V5h-4z"), fill = SolidColor(Color.Black)) }.build()
    }
}

/** Draws the consoles' logos (SVG files in assets/logos). */
private object Logos {
    @Volatile private var loader: ImageLoader? = null
    @Volatile private var there: Set<String>? = null
    fun loader(c: Context): ImageLoader = loader ?: ImageLoader.Builder(c.applicationContext).components { add(SvgDecoder.Factory()) }.build().also { loader = it }
    fun has(c: Context, id: String): Boolean =
        "$id.svg" in (there ?: runCatching { c.assets.list("logos").orEmpty().toSet() }.getOrDefault(emptySet()).also { there = it })
}

/** A console's logo in one colour; its short name on its [maker]'s colour when there is none. */
@Composable
fun ConsoleLogo(id: String, maker: String, modifier: Modifier = Modifier, tint: Color = MaterialTheme.colorScheme.onSurface, alignment: Alignment = Alignment.Center) {
    val c = LocalContext.current
    if (remember(id) { Logos.has(c, id) }) AsyncImage("file:///android_asset/logos/$id.svg", null, Logos.loader(c), modifier, contentScale = ContentScale.Fit,
        alignment = alignment, colorFilter = ColorFilter.tint(tint))
    else Box(modifier, contentAlignment = alignment) { ConsoleBadge(id, maker) }
}

/** A console's short name on its maker's colour. */
@Composable
fun ConsoleBadge(id: String, maker: String, modifier: Modifier = Modifier) {
    val (back, ink) = MAKERS[maker] ?: (Color(0xFF5C5775) to Color.White)
    Box(modifier.clip(RoundedCornerShape(7.dp)).background(back).padding(horizontal = 9.dp, vertical = 4.dp), contentAlignment = Alignment.Center) {
        Text(SHORT[id] ?: id.uppercase().take(6), color = ink, fontWeight = FontWeight.Black, fontSize = 13.sp, letterSpacing = 0.4.sp, maxLines = 1)
    }
}
private val MAKERS = mapOf("Nintendo" to (Color(0xFFD8475E) to Color.White), "Sony" to (Color(0xFF4C7BE8) to Color.White), "Sega" to (Color(0xFF2FA7C9) to Color.White),
    "Microsoft" to (Color(0xFF52A84E) to Color.White), "NEC" to (Color(0xFFE08A2E) to Color.White), "Arcade" to (Color(0xFFE5B93C) to Color(0xFF2B2000)))
private val SHORT = mapOf("snes" to "SNES", "n64dd" to "64DD", "nds" to "DS", "n3ds" to "3DS", "gc" to "GC", "wiiu" to "Wii U", "wii" to "Wii", "switch" to "Switch", "psx" to "PS1", "psvita" to "Vita",
    "xbox" to "Xbox", "xbox360" to "X360", "segacd" to "SCD", "32x" to "32X", "saturn" to "Saturn", "dreamcast" to "DC", "pcecd" to "PCE CD", "neocd" to "NG CD", "genesis" to "MD", "sg1000" to "SG", "cdi" to "CD-i")
