package app.retrotracks

import android.content.Context
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicText
import androidx.compose.foundation.text.TextAutoSize
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.outlined.ArrowBack
import androidx.compose.material.icons.outlined.MoreVert
import androidx.compose.material3.ColorScheme
import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.compositionLocalOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.CompositingStrategy
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.Shadow
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.graphics.compositeOver
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.lerp
import androidx.compose.ui.graphics.luminance
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.Font
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontSynthesis
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.TextUnit
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import coil.compose.AsyncImage
import kotlin.math.PI
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt
import kotlin.math.sin

/**
 * Each console's screen in close: colours, letters, how the heading and the chosen game look, a pattern behind, an
 * old set's lines or a handheld's pixels. Our own designs and wording throughout (no maker's names, logos or start-up
 * screens): a nod to each machine's time and colours.
 */
object RoomThemes {
    enum class Face { PIXEL, ROUND, SANS, TECH, CLEAN, SWITCH }
    enum class Head { BAR, STRIPES, BIG, CENTER, TABS, NONE }
    enum class Pick { ARROW, BOX, PILL, BAR, GLOW }
    enum class Pattern { NONE, GRID, DOTS, DIAG, STARS, WAVES, CHECK, RINGS, SWIRL, TOWERS, CUBES, BUBBLES, VECTOR, WOOD, MENU_GRID, BANDS }

    class Theme(val bg: List<Int>, val ink: Int, val dim: Int, val hiBg: Int, val hiInk: Int, val accents: List<Int>,
                val face: Face, val head: Head, val pick: Pick, val pattern: Pattern, val title: String,
                val radius: Float = 0f, val crt: Boolean = false, val lcd: Boolean = false, val upper: Boolean = false,
                val patternInk: Int = 0x1FFFFFFF, /** The heading's letters throw a hard shadow. */ val shadow: Boolean = false,
                /** [accents] are a controller's buttons, red, yellow, green, blue: the pages' own buttons have their colours. */ val buttons: Boolean = false)

    private fun t(bg: List<Long>, ink: Long, dim: Long, hiBg: Long, hiInk: Long, accents: List<Long>, face: Face, head: Head, pick: Pick,
                  pattern: Pattern, title: String, radius: Float = 0f, crt: Boolean = false, lcd: Boolean = false, upper: Boolean = false,
                  patternInk: Long = 0x1FFFFFFF, shadow: Boolean = false, buttons: Boolean = false) =
        Theme(bg.map { it.toInt() }, ink.toInt(), dim.toInt(), hiBg.toInt(), hiInk.toInt(), accents.map { it.toInt() }, face, head, pick, pattern,
            title, radius, crt, lcd, upper, patternInk.toInt(), shadow, buttons)

    /** After a console's id: the look it had before its present one. */
    const val OLD = "_old"

    private val THEMES: Map<String, Theme> = mapOf(
        // ---- Retro: old sets, their lines showing ----
        "a2600" to t(listOf(0xFF1A1410, 0xFF0C0A08), 0xFFF2E2C4, 0xFFA88E6A, 0xFFE0662A, 0xFF1A1410, listOf(0xFFE0662A, 0xFFF2A33A, 0xFFF6D04D),
            Face.PIXEL, Head.STRIPES, Pick.ARROW, Pattern.WOOD, "GAME SELECT", crt = true, upper = true),
        "a5200" to t(listOf(0xFF26282E, 0xFF0E0F11), 0xFFE6E8EC, 0xFF8C9098, 0xFF3A6FD8, 0xFFFFFFFF, listOf(0xFF3A6FD8, 0xFFC0C4CC),
            Face.TECH, Head.STRIPES, Pick.BAR, Pattern.GRID, "SUPER GAME SELECT", crt = true),
        "a7800" to t(listOf(0xFF161616, 0xFF050505), 0xFFF0F0F0, 0xFF9A9A9A, 0xFFC8102E, 0xFFFFFFFF, listOf(0xFFC8102E, 0xFFD4AF37),
            Face.TECH, Head.BAR, Pick.BAR, Pattern.NONE, "PRO GAME SELECT", crt = true),
        "jaguar" to t(listOf(0xFF2A0606, 0xFF0A0000), 0xFFF4E6E6, 0xFFB07070, 0xFFE02020, 0xFFFFFFFF, listOf(0xFFE02020, 0xFFFF7A1A),
            Face.TECH, Head.BIG, Pick.BOX, Pattern.DIAG, "SELECT A GAME", crt = true, upper = true, patternInk = 0x18FF3020),
        "coleco" to t(listOf(0xFF0A0A14, 0xFF000000), 0xFFFFFFFF, 0xFF8C8CA8, 0xFF2850C8, 0xFFFFFFFF, listOf(0xFF2850C8, 0xFFFFFFFF, 0xFF2850C8),
            Face.PIXEL, Head.STRIPES, Pick.BAR, Pattern.NONE, "GAME LIBRARY", crt = true, upper = true),
        "intv" to t(listOf(0xFF2A2012, 0xFF120C06), 0xFFE8C878, 0xFFA08850, 0xFFC9A04A, 0xFF1A1206, listOf(0xFFC9A04A, 0xFF6A4A22),
            Face.SANS, Head.BAR, Pick.BOX, Pattern.WOOD, "PROGRAM SELECT", crt = true),
        "odyssey2" to t(listOf(0xFF0C1A3A, 0xFF050A18), 0xFFFFFFFF, 0xFF90A8D8, 0xFFFFFFFF, 0xFF0C1A3A, listOf(0xFFFFFFFF, 0xFFE8C030),
            Face.PIXEL, Head.CENTER, Pick.BOX, Pattern.GRID, "SELECT GAME", crt = true, upper = true),
        "channelf" to t(listOf(0xFF3A2414, 0xFF1E120A), 0xFFFFE8C0, 0xFFC8A070, 0xFF2C78D8, 0xFFFFFFFF, listOf(0xFFE85A1E, 0xFF2C78D8, 0xFF48B848),
            Face.PIXEL, Head.STRIPES, Pick.ARROW, Pattern.WOOD, "CHANNEL SELECT", crt = true, upper = true),
        "arcadia" to t(listOf(0xFF0A1E4A, 0xFF040C22), 0xFFFFE04A, 0xFFB8A040, 0xFFFFE04A, 0xFF0A1E4A, listOf(0xFFFFE04A, 0xFFE84A2A),
            Face.PIXEL, Head.BAR, Pick.BAR, Pattern.STARS, "GAME SELECT", crt = true, upper = true),
        "vectrex" to t(listOf(0xFF000000, 0xFF000000), 0xFFE8F4FF, 0xFF6A8AA8, 0x33E8F4FF, 0xFFFFFFFF, listOf(0xFFE8F4FF),
            Face.TECH, Head.CENTER, Pick.GLOW, Pattern.VECTOR, "SELECT", crt = true, upper = true, patternInk = 0x40E8F4FF),
        "pce" to t(listOf(0xFFF4F4F0, 0xFFDCDCD4), 0xFF1A1A1A, 0xFF6A6A6A, 0xFFF07A1A, 0xFFFFFFFF, listOf(0xFFF07A1A, 0xFF1A1A1A),
            Face.ROUND, Head.BAR, Pick.PILL, Pattern.DOTS, "GAME CARDS", radius = 2f, crt = true, patternInk = 0x14000000),
        "sgx" to t(listOf(0xFF2A2A2E, 0xFF121214), 0xFFF0F0F0, 0xFF9A9AA0, 0xFFF07A1A, 0xFF121214, listOf(0xFFF07A1A, 0xFF6A6A70),
            Face.TECH, Head.BAR, Pick.BAR, Pattern.GRID, "SUPER GAME CARDS", crt = true),
        "pcecd" to t(listOf(0xFF101018, 0xFF04040A), 0xFFE8E8F4, 0xFF8A8AA8, 0xFFF07A1A, 0xFFFFFFFF, listOf(0xFFF07A1A, 0xFF3A6AE0),
            Face.ROUND, Head.BIG, Pick.PILL, Pattern.RINGS, "CD GAMES", radius = 2f, crt = true, patternInk = 0x223A6AE0),
        "neocd" to t(listOf(0xFF0E0E0E, 0xFF000000), 0xFFF4E6B8, 0xFFA89868, 0xFFD4AF37, 0xFF000000, listOf(0xFFD4AF37, 0xFFC8102E),
            Face.TECH, Head.STRIPES, Pick.BOX, Pattern.NONE, "SELECT YOUR GAME", crt = true, upper = true),
        "3do" to t(listOf(0xFF1A1428, 0xFF07050E), 0xFFF4E8C8, 0xFFA89870, 0xFFC9A04A, 0xFF120C04, listOf(0xFFC9A04A, 0xFF8A2A2A),
            Face.CLEAN, Head.BIG, Pick.PILL, Pattern.NONE, "INTERACTIVE LIBRARY", radius = 2f, crt = true),
        "cdi" to t(listOf(0xFF0C2A5A, 0xFF041028), 0xFFFFFFFF, 0xFFA0B8E0, 0xFFFFFFFF, 0xFF0C2A5A, listOf(0xFFFFFFFF, 0xFF6AA8FF),
            Face.CLEAN, Head.CENTER, Pick.PILL, Pattern.WAVES, "DISC MENU", radius = 3f, crt = true),
        "cd32" to t(listOf(0xFF141E2A, 0xFF070B10), 0xFFE8F0F8, 0xFF88A0B8, 0xFF2AC8D8, 0xFF07161A, listOf(0xFFE03030, 0xFF2AC8D8, 0xFFF0C020),
            Face.TECH, Head.TABS, Pick.BAR, Pattern.CHECK, "CD GAMES", crt = true, patternInk = 0x10FFFFFF),
        "cdtv" to t(listOf(0xFF1C1C20, 0xFF0A0A0C), 0xFFE0E4EA, 0xFF8890A0, 0xFF4A78C8, 0xFFFFFFFF, listOf(0xFF4A78C8, 0xFFA0A8B4),
            Face.SANS, Head.BAR, Pick.BOX, Pattern.NONE, "DISC TITLES", crt = true),
        // ---- Main: 8- to 32-bit, on the 90s set ----
        "nes" to t(listOf(0xFF3A3A3E, 0xFF1E1E20), 0xFFF0F0F0, 0xFF9A9A9A, 0xFFD8282A, 0xFFFFFFFF, listOf(0xFFD8282A, 0xFF9A9A9A, 0xFF1E1E20),
            Face.PIXEL, Head.STRIPES, Pick.ARROW, Pattern.NONE, "GAME SELECT", crt = true, upper = true),
        "fds" to t(listOf(0xFF6A1414, 0xFF2A0606), 0xFFFFE24A, 0xFFD8A048, 0xFFFFE24A, 0xFF5A0A0A, listOf(0xFFFFE24A, 0xFFFFFFFF),
            Face.PIXEL, Head.BAR, Pick.BOX, Pattern.DIAG, "DISK SELECT", crt = true, upper = true, patternInk = 0x14FFE24A),
        "snes" to t(listOf(0xFFDCDCE4, 0xFFB8B8C8), 0xFF2A2440, 0xFF6A6488, 0xFF6A4AA8, 0xFFFFFFFF, listOf(0xFF6A4AA8, 0xFFA89AD8, 0xFFE0E0E8),
            Face.ROUND, Head.BAR, Pick.PILL, Pattern.DOTS, "GAME SELECT", radius = 3f, crt = true, patternInk = 0x146A4AA8),
        // (The controller: its grey, and its buttons' red, yellow, green and blue.)
        "n64" to t(listOf(0xFFBEC2CE, 0xFFACB0BC), 0xFF15161B, 0xFF3E404A, 0xFF0B45A8, 0xFFFFFFFF, listOf(0xFFD81E26, 0xFFFFC20E, 0xFF07804A, 0xFF0B45A8),
            Face.TECH, Head.TABS, Pick.PILL, Pattern.NONE, "GAME SELECT", radius = 4f, crt = true, buttons = true),
        "n64dd" to t(listOf(0xFF1A1A24, 0xFF0A0A10), 0xFFE8E8F4, 0xFF8A8AA8, 0xFF3A3ADA, 0xFFFFFFFF, listOf(0xFF3A3ADA, 0xFF8A8AA8),
            Face.TECH, Head.BAR, Pick.BAR, Pattern.RINGS, "DISK DRIVE", crt = true, patternInk = 0x183A3ADA),
        "psx" to t(listOf(0xFFE8E8EC, 0xFFC8C8D0), 0xFF1E1E24, 0xFF6A6A74, 0xFF3A3A44, 0xFFFFFFFF, listOf(0xFF28A880, 0xFFE03A4A, 0xFF3A70D8, 0xFFE070B8),
            Face.SANS, Head.TABS, Pick.BAR, Pattern.NONE, "GAME BROWSER", crt = true),
        "sg1000" to t(listOf(0xFF121212, 0xFF000000), 0xFFFFFFFF, 0xFFA0A0A0, 0xFFD82020, 0xFFFFFFFF, listOf(0xFFD82020, 0xFFFFFFFF),
            Face.PIXEL, Head.BAR, Pick.BAR, Pattern.NONE, "GAME SELECT", crt = true, upper = true),
        "sms" to t(listOf(0xFF0C0C0C, 0xFF000000), 0xFFFFFFFF, 0xFF9A9A9A, 0xFFE01818, 0xFFFFFFFF, listOf(0xFFE01818, 0xFF3A3A3A),
            Face.PIXEL, Head.STRIPES, Pick.BOX, Pattern.GRID, "GAME SELECT", crt = true, upper = true, patternInk = 0x30E01818),
        // (The later boxes: two reds in broad bands, white letters with a hard shadow.)
        "genesis" to t(listOf(0xFFEA0018, 0xFFCC0009), 0xFFFFFFFF, 0xFFFFE2DE, 0xFFFFFFFF, 0xFFCC0009, listOf(0xFFFFFFFF, 0xFF1E50D8, 0xFFE8BE4A),
            Face.TECH, Head.BIG, Pick.BAR, Pattern.BANDS, "SELECT GAME", crt = true, upper = true, patternInk = 0xFFCC0009, shadow = true),
        "segacd" to t(listOf(0xFF0A1030, 0xFF02040E), 0xFFE8F0FF, 0xFF8898C8, 0xFF3A78FF, 0xFFFFFFFF, listOf(0xFF3A78FF, 0xFFE01818),
            Face.TECH, Head.BIG, Pick.PILL, Pattern.SWIRL, "CD LIBRARY", radius = 2f, crt = true, patternInk = 0x283A78FF),
        "32x" to t(listOf(0xFF1A0A0A, 0xFF050000), 0xFFFFE6A0, 0xFFC89A4A, 0xFFF0C020, 0xFF1A0A0A, listOf(0xFFF0C020, 0xFFE01818),
            Face.TECH, Head.BAR, Pick.BOX, Pattern.DIAG, "GAME SELECT", crt = true, upper = true, patternInk = 0x14F0C020),
        "saturn" to t(listOf(0xFF0A0E2A, 0xFF02030E), 0xFFE8ECFF, 0xFF8890C8, 0xFF5A6AE0, 0xFFFFFFFF, listOf(0xFF5A6AE0, 0xFFE8A030),
            Face.CLEAN, Head.CENTER, Pick.PILL, Pattern.RINGS, "GAME LIBRARY", radius = 3f, crt = true, patternInk = 0x305A6AE0),
        // ---- Modern: widescreen, no lines ----
        "dreamcast" to t(listOf(0xFFFAFAFA, 0xFFE8E8EA), 0xFF2A2A2E, 0xFF7A7A82, 0xFFF07A1A, 0xFFFFFFFF, listOf(0xFFF07A1A),
            Face.CLEAN, Head.BAR, Pick.PILL, Pattern.SWIRL, "GAMES", radius = 4f, patternInk = 0x30F07A1A),
        "ps2" to t(listOf(0xFF04081A, 0xFF000000), 0xFFC8D8FF, 0xFF6A7AA8, 0x553A5ACA, 0xFFFFFFFF, listOf(0xFF8AB4FF),
            Face.CLEAN, Head.NONE, Pick.GLOW, Pattern.TOWERS, "GAME LIBRARY", radius = 1f, patternInk = 0x408AB4FF),
        "gc" to t(listOf(0xFF3A2A7A, 0xFF1A1040), 0xFFFFFFFF, 0xFFB8A8E8, 0xFFFFFFFF, 0xFF3A2A7A, listOf(0xFF8A7AE8, 0xFFFFFFFF),
            Face.ROUND, Head.BIG, Pick.BOX, Pattern.CUBES, "GAME DISCS", radius = 3f, patternInk = 0x228A7AE8),
        "xbox" to t(listOf(0xFF0A1A0A, 0xFF000000), 0xFFC8FFC8, 0xFF5AA85A, 0xFF4AE04A, 0xFF001A00, listOf(0xFF4AE04A, 0xFF1A8A1A),
            Face.TECH, Head.BAR, Pick.BAR, Pattern.GRID, "GAMES", patternInk = 0x204AE04A),
        "wii" to t(listOf(0xFFF6F8FA, 0xFFE0E4E8), 0xFF4A5058, 0xFF9AA0A8, 0xFFFFFFFF, 0xFF2A9AD8, listOf(0xFF2A9AD8, 0xFFC8CCD2),
            Face.CLEAN, Head.CENTER, Pick.BOX, Pattern.GRID, "GAMES", radius = 6f, patternInk = 0x0C2A9AD8),
        "wiiu" to t(listOf(0xFFFFFFFF, 0xFFEEF2F6), 0xFF333840, 0xFF8A9098, 0xFF20A0E0, 0xFFFFFFFF, listOf(0xFF20A0E0, 0xFFE0E4EA),
            Face.ROUND, Head.BAR, Pick.PILL, Pattern.GRID, "GAMES", radius = 3f, patternInk = 0x1020A0E0),
        "ps3" to t(listOf(0xFF0A1E5A, 0xFF020818), 0xFFFFFFFF, 0xFF9AB0E0, 0x33FFFFFF, 0xFFFFFFFF, listOf(0xFFFFFFFF),
            Face.CLEAN, Head.NONE, Pick.GLOW, Pattern.WAVES, "GAMES", radius = 1f, patternInk = 0x40FFFFFF),
        "xbox360" to t(listOf(0xFFE8ECEE, 0xFFC8CED2), 0xFF2A2E30, 0xFF7A8288, 0xFF5AB82A, 0xFFFFFFFF, listOf(0xFF5AB82A, 0xFF2A2E30),
            Face.CLEAN, Head.TABS, Pick.BAR, Pattern.DIAG, "MY GAMES", patternInk = 0x105AB82A),
        "switch" to t(listOf(0xFF2D2F33, 0xFF1C1E20), 0xFFFFFFFF, 0xFF9A9EA4, 0xFF00C3E3, 0xFFFFFFFF, listOf(0xFFFF4B55, 0xFF00C3E3),
            Face.SWITCH, Head.BAR, Pick.BOX, Pattern.NONE, "GAMES", radius = 2f),
        "switch2" to t(listOf(0xFF161618, 0xFF000000), 0xFFFFFFFF, 0xFF8A8A90, 0xFF18E0C8, 0xFF000000, listOf(0xFF18E0C8, 0xFFFF3C5A),
            Face.SWITCH, Head.BAR, Pick.PILL, Pattern.NONE, "GAMES", radius = 3f),
        // ---- Handhelds: their own little screens ----
        "gw" to t(listOf(0xFFB8C0A0, 0xFFA8B090), 0xFF1A1E10, 0xFF586048, 0xFF1A1E10, 0xFFB8C0A0, listOf(0xFF1A1E10),
            Face.PIXEL, Head.BAR, Pick.BAR, Pattern.NONE, "GAME A", lcd = true, upper = true),
        "gb" to t(listOf(0xFF9BBC0F, 0xFF8BAC0F), 0xFF0F380F, 0xFF306230, 0xFF0F380F, 0xFF9BBC0F, listOf(0xFF306230),
            Face.PIXEL, Head.BAR, Pick.BAR, Pattern.NONE, "SELECT GAME", lcd = true, upper = true),
        "gbc" to t(listOf(0xFFFFFFFF, 0xFFF0F0F8), 0xFF202060, 0xFF6060A0, 0xFFF8B800, 0xFF202060, listOf(0xFFE0305A, 0xFFF8B800, 0xFF30B060, 0xFF3070E0),
            Face.PIXEL, Head.STRIPES, Pick.ARROW, Pattern.NONE, "GAME SELECT", lcd = true, upper = true),
        "gba" to t(listOf(0xFF2A2A6A, 0xFF14143A), 0xFFFFFFFF, 0xFFA0A0D8, 0xFFF8F8F8, 0xFF2A2A6A, listOf(0xFF8A7AF0, 0xFFF8F8F8),
            Face.PIXEL, Head.BAR, Pick.BOX, Pattern.DOTS, "GAME SELECT", lcd = true, upper = true, patternInk = 0x188A7AF0),
        "vb" to t(listOf(0xFF000000, 0xFF000000), 0xFFFF2020, 0xFF8A0A0A, 0xFFFF2020, 0xFF000000, listOf(0xFFFF2020),
            Face.TECH, Head.CENTER, Pick.BAR, Pattern.GRID, "SELECT", upper = true, patternInk = 0x30FF2020),
        "pokemini" to t(listOf(0xFFA8B898, 0xFF98A888), 0xFF182018, 0xFF485848, 0xFF182018, 0xFFA8B898, listOf(0xFF182018),
            Face.PIXEL, Head.BAR, Pick.ARROW, Pattern.NONE, "GAMES", lcd = true, upper = true),
        "gg" to t(listOf(0xFF10142A, 0xFF04060E), 0xFFFFFFFF, 0xFF8A90B8, 0xFF3A6AE0, 0xFFFFFFFF, listOf(0xFFE83030, 0xFF3A6AE0, 0xFFF0C020),
            Face.PIXEL, Head.STRIPES, Pick.BAR, Pattern.NONE, "GAME SELECT", lcd = true, upper = true),
        "lynx" to t(listOf(0xFF1E1E22, 0xFF0A0A0C), 0xFFF8E8D0, 0xFFA89880, 0xFFF07A1A, 0xFF1E1E22, listOf(0xFFF07A1A, 0xFFF0C020),
            Face.PIXEL, Head.BAR, Pick.BOX, Pattern.GRID, "GAME CARDS", lcd = true, upper = true, patternInk = 0x18F07A1A),
        "ngp" to t(listOf(0xFFC8CCC0, 0xFFB0B4A8), 0xFF202420, 0xFF606860, 0xFF202420, 0xFFC8CCC0, listOf(0xFF202420),
            Face.PIXEL, Head.BAR, Pick.BAR, Pattern.NONE, "SELECT", lcd = true, upper = true),
        "ngpc" to t(listOf(0xFF1A2A6A, 0xFF0A1438), 0xFFFFFFFF, 0xFFA0B0E8, 0xFFF07A1A, 0xFFFFFFFF, listOf(0xFFF07A1A, 0xFF3AC8F0),
            Face.PIXEL, Head.STRIPES, Pick.BOX, Pattern.NONE, "SELECT", lcd = true, upper = true),
        "ws" to t(listOf(0xFFC0C8C8, 0xFFA8B0B0), 0xFF1A2024, 0xFF5A6468, 0xFF1A2024, 0xFFC0C8C8, listOf(0xFF1A2024),
            Face.PIXEL, Head.BAR, Pick.ARROW, Pattern.NONE, "GAMES", lcd = true, upper = true),
        "wsc" to t(listOf(0xFFF0F4FF, 0xFFD8E0F8), 0xFF1A2A6A, 0xFF6A7AB8, 0xFF3A5AE0, 0xFFFFFFFF, listOf(0xFF3A5AE0, 0xFFE83A8A),
            Face.ROUND, Head.BAR, Pick.PILL, Pattern.DOTS, "GAMES", radius = 2f, lcd = true, patternInk = 0x123A5AE0),
        "supervision" to t(listOf(0xFFA0B0A0, 0xFF90A090), 0xFF1A241A, 0xFF4A5A4A, 0xFF1A241A, 0xFFA0B0A0, listOf(0xFF1A241A),
            Face.PIXEL, Head.BAR, Pick.BAR, Pattern.NONE, "GAME SELECT", lcd = true, upper = true),
        "arduboy" to t(listOf(0xFF000000, 0xFF000000), 0xFFFFFFFF, 0xFF8A8A8A, 0xFFFFFFFF, 0xFF000000, listOf(0xFFFFFFFF),
            Face.PIXEL, Head.CENTER, Pick.BAR, Pattern.NONE, "GAMES", lcd = true, upper = true),
        "pico8" to t(listOf(0xFF1D2B53, 0xFF000000), 0xFFFFF1E8, 0xFF83769C, 0xFFFF004D, 0xFFFFF1E8,
            listOf(0xFFFF004D, 0xFFFFA300, 0xFFFFEC27, 0xFF00E436, 0xFF29ADFF, 0xFFFF77A8),
            Face.PIXEL, Head.STRIPES, Pick.BAR, Pattern.NONE, "CARTS", upper = true),
        "nds" to t(listOf(0xFFFFFFFF, 0xFFE3E3E3), 0xFF1C2026, 0xFF565C64, 0xFF3A8AE0, 0xFFFFFFFF, listOf(0xFF3A8AE0, 0xFFC8D0D8),
            Face.CLEAN, Head.BAR, Pick.PILL, Pattern.MENU_GRID, "GAME CARDS", radius = 1.5f, patternInk = 0xFFC2C2C2),
        "n3ds" to t(listOf(0xFFE8EAEE, 0xFFC8CCD4), 0xFF2A2E36, 0xFF7A808A, 0xFFE8404A, 0xFFFFFFFF, listOf(0xFFE8404A, 0xFF9AA0AA),
            Face.ROUND, Head.BAR, Pick.BOX, Pattern.DOTS, "GAMES", radius = 3f, patternInk = 0x12000000),
        "psp" to t(listOf(0xFF3A1A6A, 0xFF0A0420), 0xFFFFFFFF, 0xFFB8A8E0, 0x33FFFFFF, 0xFFFFFFFF, listOf(0xFFFFFFFF),
            Face.CLEAN, Head.NONE, Pick.GLOW, Pattern.WAVES, "GAMES", radius = 1f, patternInk = 0x40FFFFFF),
        "psvita" to t(listOf(0xFF1A5ACA, 0xFF0A2A6A), 0xFFFFFFFF, 0xFFB8D0FF, 0xFFFFFFFF, 0xFF1A4AAA, listOf(0xFFFFFFFF),
            Face.ROUND, Head.CENTER, Pick.PILL, Pattern.BUBBLES, "GAMES", radius = 6f, patternInk = 0x22FFFFFF),
        // ---- Arcade boards and the computers: after the cabinet and the desk of the Game Room ----
        "arcade" to t(listOf(0xFF14103A, 0xFF04050A), 0xFFE8E8F0, 0xFF9A9AB0, 0xFFE0407A, 0xFFFFFFFF, listOf(0xFFE0407A, 0xFF3FD0EC, 0xFFE8C030),
            Face.PIXEL, Head.STRIPES, Pick.BAR, Pattern.VECTOR, "SELECT GAME", upper = true, patternInk = 0x383FD0EC),
        "neogeo" to t(listOf(0xFF1A1408, 0xFF000000), 0xFFF4E6B8, 0xFFA89868, 0xFFC8102E, 0xFFFFFFFF, listOf(0xFFD4AF37, 0xFFC8102E),
            Face.TECH, Head.STRIPES, Pick.BAR, Pattern.NONE, "SELECT YOUR GAME", crt = true, upper = true),
        "naomi" to t(listOf(0xFFF0F4FA, 0xFFD0DAEA), 0xFF1E2A44, 0xFF5E6E90, 0xFF2A6AD8, 0xFFFFFFFF, listOf(0xFF2A6AD8, 0xFFF07A1A),
            Face.TECH, Head.BAR, Pick.BAR, Pattern.GRID, "SELECT GAME", patternInk = 0x142A6AD8),
        "atomiswave" to t(listOf(0xFF3A0E08, 0xFF120402), 0xFFFFF0E0, 0xFFD0A088, 0xFFF0502A, 0xFFFFFFFF, listOf(0xFFF0502A, 0xFFF0C020),
            Face.TECH, Head.BAR, Pick.BOX, Pattern.WAVES, "SELECT GAME", patternInk = 0x30F0502A),
        "msx" to t(listOf(0xFF4A4AE6, 0xFF3A3AC8), 0xFFFFFFFF, 0xFFD0D0FF, 0xFFFFFFFF, 0xFF4A4AE6, listOf(0xFFFFFFFF),
            Face.PIXEL, Head.NONE, Pick.BAR, Pattern.NONE, "FILES", crt = true),
        "c64" to t(listOf(0xFF3E31A2, 0xFF34288C), 0xFFB9B0FA, 0xFFA69CF2, 0xFFB9B0FA, 0xFF3E31A2, listOf(0xFFB9B0FA),
            Face.PIXEL, Head.CENTER, Pick.BAR, Pattern.NONE, "DISK MENU", crt = true, upper = true),
        "vic20" to t(listOf(0xFFF2F2F2, 0xFFE2E6E6), 0xFF2B2BA8, 0xFF5A5AB8, 0xFF2B2BA8, 0xFFF2F2F2, listOf(0xFF6FC8C4, 0xFF2B2BA8),
            Face.PIXEL, Head.BAR, Pick.BAR, Pattern.NONE, "DISK MENU", crt = true, upper = true),
        "plus4" to t(listOf(0xFFF0F0F0, 0xFFDEDEE8), 0xFF141414, 0xFF55555F, 0xFF141414, 0xFFF0F0F0, listOf(0xFF9CA6EE, 0xFF141414),
            Face.PIXEL, Head.BAR, Pick.BAR, Pattern.NONE, "DISK MENU", crt = true, upper = true),
        "zxspectrum" to t(listOf(0xFFD7D7D7, 0xFFC8C8C8), 0xFF000000, 0xFF4A4A4A, 0xFF0000D7, 0xFFFFFFFF, listOf(0xFFD70000, 0xFFD7D700, 0xFF00B400, 0xFF00B4D7),
            Face.PIXEL, Head.STRIPES, Pick.BAR, Pattern.NONE, "TAPE LOADER", crt = true),
        "amiga" to t(listOf(0xFF0055AA, 0xFF00488F), 0xFFFFFFFF, 0xFFB8D4F0, 0xFFFF8800, 0xFF000022, listOf(0xFFFFFFFF, 0xFFFF8800),
            Face.PIXEL, Head.BAR, Pick.BAR, Pattern.NONE, "GAME DISKS", crt = true),
        "atarist" to t(listOf(0xFFFFFFFF, 0xFFF0F0F0), 0xFF000000, 0xFF505050, 0xFF000000, 0xFFFFFFFF, listOf(0xFF14A050),
            Face.PIXEL, Head.BAR, Pick.BAR, Pattern.CHECK, "FLOPPY DISK", crt = true, patternInk = 0x0814A050),
        "apple2" to t(listOf(0xFF06120A, 0xFF000000), 0xFF46F06A, 0xFF2EA84A, 0xFF46F06A, 0xFF000000, listOf(0xFF46F06A),
            Face.PIXEL, Head.CENTER, Pick.BAR, Pattern.NONE, "CATALOG", crt = true, upper = true),
        "bbcmicro" to t(listOf(0xFF101010, 0xFF000000), 0xFFFFFFFF, 0xFFA8A8A8, 0xFF00E0E0, 0xFF000000, listOf(0xFFE83030, 0xFFF0E020, 0xFF00E0E0),
            Face.PIXEL, Head.STRIPES, Pick.BAR, Pattern.NONE, "DISC CATALOGUE", crt = true),
        "cpc" to t(listOf(0xFF000080, 0xFF000060), 0xFFFFFF00, 0xFFC8C860, 0xFFFFFF00, 0xFF000080, listOf(0xFFE83030, 0xFF30B030, 0xFF3A6AF0),
            Face.PIXEL, Head.TABS, Pick.BAR, Pattern.NONE, "CATALOGUE", crt = true),
        "atari800" to t(listOf(0xFF1F5FA8, 0xFF174A86), 0xFFD6ECFF, 0xFFB4DCFF, 0xFFB4DCFF, 0xFF123E72, listOf(0xFFB4DCFF),
            Face.PIXEL, Head.CENTER, Pick.BAR, Pattern.NONE, "DISK MENU", crt = true, upper = true),
        "dos" to t(listOf(0xFF0A0A0A, 0xFF000000), 0xFFC8C8C8, 0xFF909090, 0xFFC8C8C8, 0xFF000000, listOf(0xFFC8C8C8),
            Face.PIXEL, Head.NONE, Pick.BAR, Pattern.NONE, "DIR GAMES", crt = true, upper = true),
        "win98" to t(listOf(0xFF008080, 0xFF006E6E), 0xFFFFFFFF, 0xFFC8E8E8, 0xFF000080, 0xFFFFFFFF, listOf(0xFF000080, 0xFFC0C0C0),
            Face.SANS, Head.BAR, Pick.BAR, Pattern.NONE, "MY GAMES", crt = true),
        // ---- Looks that a console had before: still in the list of looks, no longer any console's own ----
        "n64$OLD" to t(listOf(0xFF16161C, 0xFF050508), 0xFFF0F0F0, 0xFF9A9AA8, 0xFF2A5AD8, 0xFFFFFFFF, listOf(0xFFE02828, 0xFFF0C020, 0xFF28A848, 0xFF2A5AD8),
            Face.TECH, Head.TABS, Pick.BOX, Pattern.CUBES, "GAME SELECT", radius = 1f, crt = true, patternInk = 0x14FFFFFF),
        "genesis$OLD" to t(listOf(0xFF0A0A14, 0xFF000000), 0xFFFFFFFF, 0xFF9A9AB0, 0xFF1E50D8, 0xFFFFFFFF, listOf(0xFF1E50D8, 0xFFE01818, 0xFFFFFFFF),
            Face.TECH, Head.STRIPES, Pick.BAR, Pattern.DIAG, "SELECT GAME", crt = true, upper = true, patternInk = 0x141E50D8),
        "nds$OLD" to t(listOf(0xFFF4F6F8, 0xFFDDE2E8), 0xFF2A3038, 0xFF7A8490, 0xFF3A8AE0, 0xFFFFFFFF, listOf(0xFF3A8AE0, 0xFFC8D0D8),
            Face.CLEAN, Head.BAR, Pick.PILL, Pattern.GRID, "GAME CARDS", radius = 3f, patternInk = 0x103A8AE0),
    )

    private val DEFAULT = t(listOf(0xFF22262E, 0xFF0E1014), 0xFFF0F2F6, 0xFF9098A8, 0xFF4A7AE0, 0xFFFFFFFF, listOf(0xFF4A7AE0),
        Face.SANS, Head.BAR, Pick.BAR, Pattern.NONE, "GAMES")

    val ids: Set<String> get() = THEMES.keys
    /** The consoles that have a look of their own. */
    fun has(system: String?): Boolean = system in THEMES
    fun of(system: String?): Theme = system?.let { THEMES[it] } ?: DEFAULT
}

private val F_PIXEL = FontFamily(Font(R.font.vt323))
private val F_ROUND = APP_FONT
private val F_SANS = FontFamily(Font(R.font.oxygen_regular))
private val F_TECH = FontFamily(Font(R.font.exo2_semibold))
private val F_CLEAN = APP_FONT
private val F_SWITCH = APP_FONT

internal fun family(f: RoomThemes.Face) = when (f) {
    RoomThemes.Face.PIXEL -> F_PIXEL; RoomThemes.Face.ROUND -> F_ROUND; RoomThemes.Face.SANS -> F_SANS
    RoomThemes.Face.TECH -> F_TECH; RoomThemes.Face.CLEAN -> F_CLEAN; RoomThemes.Face.SWITCH -> F_SWITCH
}

// ---- the music pages in a console's look -------------------------------------------------------------------------------

/**
 * How the music pages look (Settings → Look): in the app's own colours, each console's pages in that console's look
 * (the consoles' list and everything of several consoles in the app's own), or one console's look for all of them.
 */
object SoundLook {
    const val CUSTOM = "custom"
    const val EACH = "each"
    var theme by mutableStateOf(EACH)
        private set
    /** The consoles as tiles instead of rows; the 3D models' pictures instead of the logos. */
    var grid by mutableStateOf(false)
        private set
    var models by mutableStateOf(false)
        private set
    private var loaded = false

    fun load(c: Context) {
        if (loaded) return
        loaded = true
        val p = Soundtracks.prefs(c)
        theme = p.getString("console_theme", EACH)?.takeIf { it == CUSTOM || RoomThemes.has(it) } ?: EACH
        grid = p.getBoolean("console_grid", false); models = p.getBoolean("console_models", false)
    }
    fun setTheme(c: Context, t: String) { theme = t; Soundtracks.prefs(c).edit().putString("console_theme", t).apply() }
    fun setGrid(c: Context, on: Boolean) { grid = on; Soundtracks.prefs(c).edit().putBoolean("console_grid", on).apply() }
    fun setModels(c: Context, on: Boolean) { models = on; Soundtracks.prefs(c).edit().putBoolean("console_models", on).apply() }

    /** The look of a page about [console] (null: about none, or several). */
    fun of(console: String?): RoomThemes.Theme? = when (theme) {
        CUSTOM -> null
        EACH -> console?.takeIf { RoomThemes.has(it) }?.let { RoomThemes.of(it) }
        else -> RoomThemes.of(theme)
    }
}

/** The console look of the page on show (null: the app's own colours). */
val LocalConsoleTheme = compositionLocalOf<RoomThemes.Theme?> { null }

/** Which console a page is about: a console's games, a game's songs, the song that plays. */
@Composable
fun pageConsole(shell: Shell, s: Screen): String? {
    val c = LocalContext.current
    if (s == Screen.NowPlaying) return SoundtrackPlayer.now?.album?.system
    return remember(s) {
        runCatching {
            when (s) {
                is Screen.SoundtrackConsole -> s.system
                is Screen.Soundtrack -> s.albumId?.let { Soundtracks.db(c).album(it)?.system } ?: s.gameId?.let { shell.db.game(it)?.system }
                else -> null
            }
        }.getOrNull()
    }
}

/** How well [a] reads on [b] (1: not at all; 4.5 and more: small print does). */
internal fun reads(a: Color, b: Color): Float { val x = a.luminance() + 0.05f; val y = b.luminance() + 0.05f; return if (x > y) x / y else y / x }

/** [ink], moved towards black or white just as far as it takes to read on all of [on]. */
internal fun readable(ink: Color, on: List<Color>, least: Float): Color {
    if (on.all { reads(ink, it) >= least }) return ink
    // (Towards whichever end reads better on them.)
    val end = if (on.minOf { reads(Color.White, it) } > on.minOf { reads(Color.Black, it) }) Color.White else Color.Black
    for (i in 1..20) { val c = lerp(ink, end, i / 20f); if (on.all { reads(c, it) >= least }) return c }
    return end
}

/** The app's colours in a console's look. */
internal fun consoleColors(th: RoomThemes.Theme): ColorScheme {
    val on = th.bg.map { Color(it) }
    val back = lerp(on.first(), on.last(), 0.5f)
    val ink = readable(Color(th.ink), on, 4.5f)
    val dim = readable(Color(th.dim), on, 3.6f)
    // The chosen line's colour marks what is on; where it is see-through or hardly shows, the look's first colour does.
    val marks = (listOf(th.hiBg) + th.accents).map { Color(it) }.filter { it.alpha > 0.99f }
    val pick = marks.firstOrNull { m -> on.all { reads(m, it) >= 1.7f } } ?: ink
    val main = readable(pick, on, 3f)
    val onMain = Color(th.hiInk).takeIf { pick == Color(th.hiBg) && reads(it, main) >= 3.6f } ?: if (reads(Color.White, main) >= 3.6f) Color.White else Color(0xFF101010)
    val other = marks.firstOrNull { m -> m != pick && on.all { reads(m, it) >= 1.7f } }?.let { readable(it, on, 3f) } ?: main
    fun over(a: Float) = ink.copy(alpha = a).compositeOver(back)
    val low = main.copy(alpha = 0.32f).compositeOver(back)
    val dark = back.luminance() < 0.3f
    return (if (dark) darkColorScheme() else lightColorScheme()).copy(
        primary = main, onPrimary = onMain, primaryContainer = low, onPrimaryContainer = readable(ink, listOf(low), 4.5f), inversePrimary = main,
        secondary = other, onSecondary = readable(back, listOf(other), 3.6f), secondaryContainer = main, onSecondaryContainer = onMain,
        tertiary = other, onTertiary = readable(back, listOf(other), 3.6f),
        background = back, onBackground = ink, surface = back, onSurface = ink, surfaceTint = main,
        surfaceVariant = over(0.13f), onSurfaceVariant = dim, outline = dim.copy(alpha = 0.7f).compositeOver(back), outlineVariant = over(0.24f),
        surfaceContainerLowest = over(0.03f), surfaceContainerLow = over(0.05f), surfaceContainer = over(0.07f), surfaceContainerHigh = over(0.1f), surfaceContainerHighest = over(0.15f),
        surfaceBright = over(0.15f), surfaceDim = back, inverseSurface = ink, inverseOnSurface = readable(back, listOf(ink), 4.5f),
        error = readable(Color(0xFFE05050), on, 3.6f))
}

/**
 * The looks as the app's colours and letters, kept once worked out. The songs beside the one that plays have theirs made
 * ready ahead ([ready]), so the page changes at once when they begin.
 */
internal object ReadyLooks {
    private val colors = java.util.concurrent.ConcurrentHashMap<RoomThemes.Theme, ColorScheme>()
    private val written = java.util.concurrent.ConcurrentHashMap<RoomThemes.Face, Pair<Typography, Typography>>()

    fun colors(th: RoomThemes.Theme): ColorScheme = colors.getOrPut(th) { consoleColors(th) }
    /** [own] in the look's letters. */
    fun letters(own: Typography, th: RoomThemes.Theme): Typography =
        written[th.face]?.takeIf { it.first === own }?.second ?: letters(own, th.face).also { written[th.face] = own to it }

    /** Not for the screen's thread: reading a typeface takes a moment. */
    suspend fun ready(th: RoomThemes.Theme, fonts: FontFamily.Resolver) { colors(th); runCatching { fonts.preload(family(th.face)) } }
}

private operator fun TextUnit.times(k: Float): TextUnit = if (this == TextUnit.Unspecified) this else (value * k).let { v -> TextUnit(v, type) }

/** [own] in a look's letters (the pixel ones a size up: they read smaller than the rest). */
private fun letters(own: Typography, face: RoomThemes.Face): Typography {
    val fam = family(face)
    val k = if (face == RoomThemes.Face.PIXEL) 1.2f else 1f
    // (No made-up bold: pixels thickened by the system turn into smudges.)
    fun TextStyle.ours() = copy(fontFamily = fam, fontSize = fontSize * k, letterSpacing = TextUnit.Unspecified,
        lineHeight = if (k > 1f) fontSize * 1.32f else lineHeight, fontSynthesis = if (k > 1f) FontSynthesis.None else fontSynthesis)
    return Typography(own.displayLarge.ours(), own.displayMedium.ours(), own.displaySmall.ours(), own.headlineLarge.ours(), own.headlineMedium.ours(), own.headlineSmall.ours(),
        own.titleLarge.ours(), own.titleMedium.ours(), own.titleSmall.ours(), own.bodyLarge.ours(), own.bodyMedium.ours(), own.bodySmall.ours(),
        own.labelLarge.ours(), own.labelMedium.ours(), own.labelSmall.ours())
}

/** [content] in the look [th], or as it is (null). Always the same layers, so changing the look keeps every page's place. */
@Composable
fun ConsoleThemed(th: RoomThemes.Theme?, content: @Composable () -> Unit) {
    val colors = MaterialTheme.colorScheme; val type = MaterialTheme.typography
    val scheme = remember(th, colors) { th?.let(ReadyLooks::colors) ?: colors }
    val text = remember(th, type) { th?.let { ReadyLooks.letters(type, it) } ?: type }
    val ink = if (th == null) LocalContentColor.current else scheme.onBackground
    MaterialTheme(colorScheme = scheme, typography = text) {
        CompositionLocalProvider(LocalConsoleTheme provides th, LocalContentColor provides ink, content = content)
    }
}

/**
 * A look's background: its colours, its pattern (still: nothing moves behind a list) and a handheld's pixels. A picture of
 * its own ([stillPicture]): hundreds of lines, drawn once and not again for every frame of what moves over them.
 */
@Composable
fun ThemeBackdrop(th: RoomThemes.Theme, modifier: Modifier = Modifier) {
    Canvas(modifier.stillPicture().background(Brush.verticalGradient(th.bg.map { Color(it) }))) {
        val u = min(size.width, size.height) / 82f
        pattern(th, u, 0.12f)
        if (th.lcd) {
            val gap = max(3f, u * 0.9f); val w = max(1f, gap * 0.18f); val c = Color.Black.copy(alpha = 0.05f)
            var x = 0f; while (x < size.width) { drawRect(c, Offset(x, 0f), Size(w, size.height)); x += gap }
            var y = 0f; while (y < size.height) { drawRect(c, Offset(0f, y), Size(size.width, w)); y += gap }
        }
    }
}

/** A music page: over a console's look (drawn behind the whole app), else over the app's own background. */
@Composable
fun SoundPage(content: @Composable BoxScope.() -> Unit) {
    Box(Modifier.fillMaxSize()) {
        if (LocalConsoleTheme.current == null) Page {}
        content()
    }
}

/** [text] as the look writes it: in capitals, or as it is. */
@Composable
fun cased(text: String): String = if (LocalConsoleTheme.current?.upper == true) text.uppercase() else text

/** Drawn once and kept as a picture, for what covers the whole screen and never moves. */
internal fun Modifier.stillPicture(): Modifier = graphicsLayer { compositingStrategy = CompositingStrategy.Offscreen }

/** This style for one line in a place [height] high: no larger than fits there, whatever the look's letters (and the phone's text size). */
@Composable
fun withinHeight(style: TextStyle, height: Dp): TextStyle {
    val most = with(LocalDensity.current) { (height / 1.35f).toSp() }
    return style.copy(fontSize = if (style.fontSize.value > most.value) most else style.fontSize, lineHeight = TextUnit.Unspecified)
}

/**
 * One line of text in a place [height] high that stays as it is in every look: letters that are too large or too wide are made
 * smaller (down to [least] of their size, then "…"), and nothing around it moves.
 */
@Composable
fun FitText(text: String, height: Dp, style: TextStyle, modifier: Modifier = Modifier, color: Color = Color.Unspecified, least: Float = 0.6f) {
    val own = withinHeight(style, height)
    val ink = if (color == Color.Unspecified) LocalContentColor.current else color
    Box(modifier.height(height), contentAlignment = Alignment.Center) {
        BasicText(text, style = own.copy(color = ink), maxLines = 1, overflow = TextOverflow.Ellipsis,
            autoSize = TextAutoSize.StepBased(minFontSize = own.fontSize * least, maxFontSize = own.fontSize, stepSize = 0.5.sp))
    }
}

/** The corners of rows and pictures: the look's, else rounded by [own]. */
@Composable
fun lookShape(own: Dp = 10.dp): Shape {
    val th = LocalConsoleTheme.current ?: return RoundedCornerShape(own)
    return RoundedCornerShape(min(th.radius * 2.6f, 16f).dp)
}

/** The chosen line's words and what they stand on (for the test of all looks). */
internal fun rowColors(th: RoomThemes.Theme, s: ColorScheme): Pair<Color, Color> = when (th.pick) {
    RoomThemes.Pick.ARROW -> s.primary to s.background
    RoomThemes.Pick.BOX -> s.onSurface to s.background
    RoomThemes.Pick.GLOW -> Color(th.hiInk) to Color(th.hiBg).compositeOver(s.background)
    else -> s.onPrimary to s.primary
}

/** What the four colours of a controller's buttons stand for on the pages, in the order of the look's accents. */
enum class ButtonColor { HEART, SHUFFLE, PLAY, OTHER }

/** The colour of a page's button in a look with a controller's colours (null: the look has none, the button is as ever). */
@Composable
fun buttonColor(b: ButtonColor?): Color? = LocalConsoleTheme.current?.takeIf { it.buttons && b != null }?.accents?.getOrNull(b!!.ordinal)?.let { Color(it) }

/** The colours of a row's words, and whether an arrow points at it. */
class RowInk(val ink: Color, val dim: Color, val arrow: Boolean = false)

@Composable
fun rowInk(chosen: Boolean): RowInk {
    val s = MaterialTheme.colorScheme
    val th = LocalConsoleTheme.current
    if (th == null || !chosen) return RowInk(s.onSurface, s.onSurfaceVariant)
    return when (th.pick) {
        RoomThemes.Pick.ARROW -> RowInk(s.primary, s.onSurfaceVariant, arrow = true)
        RoomThemes.Pick.BOX -> RowInk(s.onSurface, s.onSurfaceVariant)
        RoomThemes.Pick.GLOW -> RowInk(Color(th.hiInk), Color(th.hiInk).copy(alpha = 0.75f))
        else -> RowInk(s.onPrimary, s.onPrimary.copy(alpha = 0.82f))
    }
}

/** The chosen row as its look shows it: on a bar, in a box, glowing (or by its arrow and colour alone). */
@Composable
fun Modifier.picked(chosen: Boolean, shape: Shape): Modifier {
    val th = LocalConsoleTheme.current ?: return this
    // (Over a grid every row has its paper: the lines pass behind the words.)
    if (!chosen) return if (th.pattern == RoomThemes.Pattern.MENU_GRID) this.menuBox(shape) else this
    val main = MaterialTheme.colorScheme.primary
    return when (th.pick) {
        RoomThemes.Pick.ARROW -> this
        RoomThemes.Pick.BOX -> this.border(2.dp, main, shape)
        RoomThemes.Pick.GLOW -> this.background(Color(th.hiBg), shape)
        else -> this.background(main, shape)
    }
}

/** A row as a box of that menu: white running into grey, in a thin line. */
private fun Modifier.menuBox(shape: Shape): Modifier = this.padding(vertical = 1.dp)
    .background(Brush.verticalGradient(listOf(Color(0xF2FFFFFF), Color(0xF2E4E4E4))), shape).border(1.dp, Color(0xFFA6A6A6), shape)

/** The arrow of looks that point at the chosen line. */
@Composable
fun PickArrow(modifier: Modifier = Modifier) {
    val c = MaterialTheme.colorScheme.primary
    Canvas(modifier) { drawPath(Path().apply { moveTo(size.width * 0.15f, 0f); lineTo(size.width * 0.85f, size.height / 2); lineTo(size.width * 0.15f, size.height); close() }, c) }
}

/** The top bar in a console's look ([TopBar] draws this in its place): the look's own way of heading a list. */
@Composable
fun ConsoleHead(th: RoomThemes.Theme, title: String, sub: String?, onBack: (() -> Unit)?, actions: @Composable () -> Unit) {
    val shell = LocalShell.current
    val pad = LocalPadMode.current
    val s = MaterialTheme.colorScheme
    val first = th.accents.firstOrNull() ?: th.hiBg
    val bar = th.head == RoomThemes.Head.BAR
    val ink = when (th.head) {
        RoomThemes.Head.BAR -> Color(contrast(first))
        RoomThemes.Head.BIG -> readable(Color(first), th.bg.map { Color(it) }, 3f)
        else -> if (th.pattern == RoomThemes.Pattern.WOOD) Color(0xFFF2E2C4) else s.onBackground
    }
    val dim = if (bar) ink.copy(alpha = 0.85f) else if (th.pattern == RoomThemes.Pattern.WOOD) Color(0xFFD8BE96) else s.onSurfaceVariant
    Column(Modifier.fillMaxWidth()) {
        CompositionLocalProvider(LocalContentColor provides ink) {
            // (The bar lies behind: Back and the menu are in the same place in every look.)
            Box(Modifier.fillMaxWidth().padding(vertical = if (bar) 4.dp else 0.dp)) {
            if (bar) Box(Modifier.matchParentSize().padding(horizontal = 8.dp).clip(lookShape()).background(Color(first)))
            Row(Modifier.fillMaxWidth().heightIn(min = if (sub == null) 44.dp else 52.dp).padding(horizontal = 4.dp), verticalAlignment = Alignment.CenterVertically) {
                if (onBack != null && !pad) BarIcon(Icons.AutoMirrored.Outlined.ArrowBack, tr("Back"), onClick = onBack) else Spacer(Modifier.width(if (pad) 12.dp else 8.dp))
                if (th.head == RoomThemes.Head.TABS) Row(Modifier.padding(start = 4.dp, end = 4.dp), horizontalArrangement = Arrangement.spacedBy(3.dp)) {
                    for (c in th.accents) Box(Modifier.size(11.dp).clip(RoundedCornerShape(if (th.buttons) 6.dp else 2.dp)).background(Color(c)))
                }
                val centred = th.head == RoomThemes.Head.CENTER
                Column(Modifier.weight(1f).padding(horizontal = 6.dp), horizontalAlignment = if (centred) Alignment.CenterHorizontally else Alignment.Start) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        if (centred) Box(Modifier.width(26.dp).height(2.dp).background(Color(first)))
                        Text(cased(tr(title)), Modifier.weight(1f, fill = false).padding(horizontal = if (centred) 10.dp else 0.dp),
                            style = (if (th.head == RoomThemes.Head.BIG) MaterialTheme.typography.titleLarge else MaterialTheme.typography.titleMedium).let { if (th.shadow) it.copy(shadow = Shadow(Color.Black, Offset(5f, 5f), 0.5f)) else it },
                            fontWeight = if (th.head == RoomThemes.Head.NONE) null else FontWeight.SemiBold, maxLines = 1, overflow = TextOverflow.Ellipsis)
                        if (centred) Box(Modifier.width(26.dp).height(2.dp).background(Color(first)))
                    }
                    if (sub != null) Text(cased(sub), color = dim, style = MaterialTheme.typography.labelMedium, maxLines = 1, overflow = TextOverflow.Ellipsis)
                }
                actions()
                if (shell?.menuProvider != null) BarIcon(Icons.Outlined.MoreVert, tr("Menu (Start)")) { shell.menuOpen = true }
            }
            }
        }
        // (All the stripes together 13 high at most, however many: every console's page begins at about the same place.)
        if (th.head == RoomThemes.Head.STRIPES) {
            val gap = if (th.accents.size > 3) 1f else 2f
            val each = ((13f - gap * (th.accents.size - 1)) / th.accents.size).coerceAtMost(3f)
            Column(Modifier.padding(start = 12.dp, end = 12.dp, top = 1.dp, bottom = 4.dp), verticalArrangement = Arrangement.spacedBy(gap.dp)) {
                for (c in th.accents) Box(Modifier.fillMaxWidth().height(each.dp).background(Color(c)))
            }
        }
    }
}

/** A console's 3D model as a picture (tools/models3d/stills makes them), or its logo: as chosen in the settings. */
@Composable
fun ConsolePicture(id: String, name: String, modifier: Modifier = Modifier, alignment: Alignment = Alignment.Center) {
    val c = LocalContext.current
    val there = remember { runCatching { c.assets.list("console3d").orEmpty().toSet() }.getOrDefault(emptySet()) }
    val file = (if (id == "win98") "dos" else id) + ".webp"
    if (SoundLook.models && file in there) AsyncImage("file:///android_asset/console3d/$file", null, modifier, alignment = alignment, contentScale = ContentScale.Fit)
    else ConsoleLogo(id, name, modifier, tint = LocalContentColor.current, alignment = alignment)
}

/** A look in the list of looks: its name in its own letters on its own colours. */
@Composable
fun LookSample(th: RoomThemes.Theme?, name: String, note: String?) {
    val s = MaterialTheme.colorScheme
    val shape = RoundedCornerShape(if (th == null) 8.dp else min(th.radius * 2.6f, 12f).dp)
    Row(Modifier.fillMaxWidth().clip(shape).background(if (th == null) Brush.verticalGradient(listOf(s.surfaceContainerHigh, s.surfaceContainerHigh)) else Brush.verticalGradient(th.bg.map { Color(it) }))
        .padding(horizontal = 12.dp, vertical = 9.dp), verticalAlignment = Alignment.CenterVertically) {
        Column(Modifier.weight(1f)) {
            Text(if (th?.upper == true) name.uppercase() else name, color = if (th == null) s.onSurface else Color(th.ink), style = MaterialTheme.typography.bodyLarge.let {
                if (th == null) it else it.copy(fontFamily = family(th.face), fontSize = it.fontSize * (if (th.face == RoomThemes.Face.PIXEL) 1.2f else 1f)) }, maxLines = 1, overflow = TextOverflow.Ellipsis)
            if (note != null) Text(note, color = s.onSurfaceVariant, style = MaterialTheme.typography.bodySmall)
        }
        if (th != null) Row(Modifier.padding(start = 10.dp), horizontalArrangement = Arrangement.spacedBy(4.dp)) {
            for (c in (listOf(th.hiBg) + th.accents).distinct().take(5)) Box(Modifier.size(13.dp).clip(RoundedCornerShape(3.dp)).background(Color(c)))
        }
    }
}

// ---- drawing them ------------------------------------------------------------------------------------------------------

/** Black or white, whichever reads on [argb]. */
internal fun contrast(argb: Int): Int {
    val l = 0.299f * ((argb shr 16) and 255) + 0.587f * ((argb shr 8) and 255) + 0.114f * (argb and 255)
    return if (l > 150f) 0xFF101010.toInt() else 0xFFFFFFFF.toInt()
}

/** The faint pattern behind a screen's list ([t] 0..1, slowly round, for the moving ones). */
internal fun DrawScope.pattern(th: RoomThemes.Theme, u: Float, t: Float) {
    val c = Color(th.patternInk)
    val w = size.width; val h = size.height
    when (th.pattern) {
        RoomThemes.Pattern.NONE -> Unit
        RoomThemes.Pattern.GRID -> {
            val s = u * 6f
            var x = 0f; while (x < w) { drawRect(c, Offset(x, 0f), Size(max(1f, u * 0.15f), h)); x += s }
            var y = 0f; while (y < h) { drawRect(c, Offset(0f, y), Size(w, max(1f, u * 0.15f))); y += s }
        }
        RoomThemes.Pattern.DOTS -> {
            val s = u * 4f
            var y = s / 2; var row = 0
            while (y < h) { var x = if (row % 2 == 0) s / 2 else s; while (x < w) { drawCircle(c, u * 0.5f, Offset(x, y)); x += s }; y += s; row++ }
        }
        RoomThemes.Pattern.DIAG -> {
            val s = u * 5f
            var x = -h
            while (x < w) { drawLine(c, Offset(x, h), Offset(x + h, 0f), strokeWidth = u * 1.2f); x += s }
        }
        RoomThemes.Pattern.STARS -> {
            val r = java.util.Random(7)
            repeat(70) { drawCircle(c.copy(alpha = c.alpha * (0.5f + r.nextFloat())), u * (0.2f + r.nextFloat() * 0.35f), Offset(r.nextFloat() * w, r.nextFloat() * h)) }
        }
        RoomThemes.Pattern.WAVES -> {
            for (k in 0 until 4) {
                val p = Path()
                val y0 = h * (0.55f + k * 0.07f)
                var x = 0f
                p.moveTo(0f, y0)
                while (x <= w) {
                    p.lineTo(x, y0 + sin(x / w * 2f * PI.toFloat() * (1.2f + k * 0.3f) + t * 2f * PI.toFloat() + k).toFloat() * h * 0.06f)
                    x += w / 60f
                }
                drawPath(p, c.copy(alpha = c.alpha * (1f - k * 0.18f)), style = Stroke(u * (0.5f + k * 0.2f)))
            }
        }
        RoomThemes.Pattern.CHECK -> {
            val s = u * 6f
            var y = 0f; var j = 0
            while (y < h) { var x = 0f; var i = 0; while (x < w) { if ((i + j) % 2 == 0) drawRect(c, Offset(x, y), Size(s, s)); x += s; i++ }; y += s; j++ }
        }
        RoomThemes.Pattern.RINGS -> {
            val o = Offset(w * 0.86f, h * 0.84f)
            for (k in 1..7) drawCircle(c, u * 9f * k, o, style = Stroke(u * 0.6f))
        }
        RoomThemes.Pattern.SWIRL -> {
            val o = Offset(w * 0.84f, h * 0.7f)
            val p = Path()
            var a = 0f
            p.moveTo(o.x, o.y)
            while (a < 6f * PI.toFloat()) {
                val r = u * 1.6f * a
                p.lineTo(o.x + r * kotlin.math.cos(a + t * 2 * PI.toFloat()), o.y + r * sin(a + t * 2 * PI.toFloat()))
                a += 0.15f
            }
            drawPath(p, c, style = Stroke(u * 1.4f))
        }
        RoomThemes.Pattern.TOWERS -> {
            val r = java.util.Random(3)
            var x = u * 2f
            while (x < w) {
                val th2 = h * (0.15f + r.nextFloat() * 0.45f) * (0.85f + 0.15f * sin(t * 2 * PI.toFloat() + x))
                drawRect(Brush.verticalGradient(listOf(Color.Transparent, c), startY = h - th2, endY = h), Offset(x, h - th2), Size(u * 2.2f, th2))
                x += u * (4f + r.nextFloat() * 5f)
            }
        }
        RoomThemes.Pattern.CUBES -> {
            val s = u * 9f
            var y = 0f; var j = 0
            while (y < h + s) {
                var x = if (j % 2 == 0) 0f else s * 0.87f
                while (x < w + s) {
                    val p = Path().apply {
                        moveTo(x, y - s / 2); lineTo(x + s * 0.87f / 2 * 2 / 2, y - s / 4); lineTo(x + s * 0.435f, y + s / 4); lineTo(x, y + s / 2)
                        lineTo(x - s * 0.435f, y + s / 4); lineTo(x - s * 0.435f, y - s / 4); close()
                        moveTo(x, y); lineTo(x, y + s / 2); moveTo(x, y); lineTo(x + s * 0.435f, y - s / 4); moveTo(x, y); lineTo(x - s * 0.435f, y - s / 4)
                    }
                    drawPath(p, c, style = Stroke(u * 0.25f))
                    x += s * 1.74f
                }
                y += s * 0.75f; j++
            }
        }
        RoomThemes.Pattern.BUBBLES -> {
            val r = java.util.Random(9)
            repeat(16) {
                val x = r.nextFloat() * w
                val y = (r.nextFloat() * h - t * h * (0.3f + r.nextFloat() * 0.3f)).mod(h)
                drawCircle(c, u * (2f + r.nextFloat() * 7f), Offset(x, y))
            }
        }
        RoomThemes.Pattern.VECTOR -> {
            // A wireframe floor running away to the horizon, as drawn by a beam.
            val hy = h * 0.62f
            for (k in -8..8) drawLine(c, Offset(w / 2 + k * w * 0.02f, hy), Offset(w / 2 + k * w * 0.16f, h), strokeWidth = u * 0.2f)
            var y = hy; var s = u * 0.8f
            while (y < h) { drawLine(c, Offset(0f, y), Offset(w, y), strokeWidth = u * 0.2f); y += s; s *= 1.35f }
        }
        RoomThemes.Pattern.MENU_GRID -> {
            // Paper with a fine stripe on every third line, and a grid of 48 with a dot where its lines cross: 256 wide, as that screen was.
            val p = max(1f, (min(w, h) / 256f).roundToInt().toFloat()); val s = p * 48f
            drawRect(Color.White)
            var y = ((h / 2f) % (p * 3f)).roundToInt() - p * 3f
            while (y < h) { drawRect(Color(0xFFEAEAEA), Offset(0f, y), Size(w, p)); y += p * 3f }
            val x0 = ((w / 2f) % s).roundToInt() - p / 2f; val y0 = ((h / 2f) % s).roundToInt() - p / 2f
            var x = x0; while (x < w) { drawRect(c, Offset(x, 0f), Size(p, h)); x += s }
            y = y0; while (y < h) { drawRect(c, Offset(0f, y), Size(w, p)); y += s }
            y = y0; while (y < h) { x = x0; while (x < w) { drawRect(lerp(c, Color.Black, 0.14f), Offset(x - p, y - p), Size(p * 3f, p * 3f)); x += s }; y += s }
        }
        RoomThemes.Pattern.BANDS -> {
            // Two colours in broad slanting bands, from edge to edge.
            drawRect(Color(th.bg.first()))
            val s = u * 40f; val rise = w * 0.84f
            var y = -rise
            while (y < h + rise) {
                drawPath(Path().apply { moveTo(0f, y + rise); lineTo(w, y); lineTo(w, y + s / 2f); lineTo(0f, y + rise + s / 2f); close() }, c)
                y += s
            }
        }
        RoomThemes.Pattern.WOOD -> {
            // A wood-grain band across the top, under the heading.
            drawRect(Brush.verticalGradient(listOf(Color(0xFF5A3A1E), Color(0xFF3A2410))), Offset.Zero, Size(w, u * 13f))
            val r = java.util.Random(4)
            repeat(14) { val y = r.nextFloat() * u * 13f; drawLine(Color(0x33000000), Offset(0f, y), Offset(w, y + r.nextFloat() * u * 2f), strokeWidth = u * 0.3f) }
        }
    }
}
