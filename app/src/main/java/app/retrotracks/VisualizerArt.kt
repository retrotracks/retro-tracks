package app.retrotracks

import android.content.Context
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.exp
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt
import kotlin.math.sin
import kotlin.random.Random

// The visualizers themselves. Every sprite, shape and colour scheme here is Retro Tracks's own: they take after kinds of
// old games (shoot the rocks, a formation of aliens, a brick wall, falling blocks, a jungle run), not any one game.

private fun mix(a: Int, b: Int, t: Float) = Pixels.mix(a, b, t)

// ---- 1. Pixel Bars ----------------------------------------------------------------------------------------------------

class PixelBarsViz : Visualizer() {
    override val id = "bars"
    override val edge = BG
    private val n = 16
    private val v = FloatArray(n)
    private val peak = FloatArray(n)
    private val hold = FloatArray(n)

    override fun step(s: SoundFrame, dt: Float) {
        s.bandsOf(n, v)
        for (i in 0 until n) {
            if (v[i] >= peak[i]) { peak[i] = v[i]; hold[i] = 0.45f }
            else if (hold[i] > 0f) hold[i] -= dt
            else peak[i] = max(0f, peak[i] - dt * 0.55f)
        }
    }

    override fun paint(p: Pixels) {
        p.clear(BG)
        for (x in 0 until p.w step 6) for (y in 0 until p.h step 6) p.set(x, y, 0x1A1A3A)
        val bw = 9; val gap = 2; val x0 = (p.w - (n * (bw + gap) - gap)) / 2
        val base = p.h - 14; val seg = 4; val sgap = 1; val segs = (base - 16) / (seg + sgap)
        for (i in 0 until n) {
            val x = x0 + i * (bw + gap)
            val lit = (v[i] * segs).roundToInt()
            for (k in 0 until segs) {
                val y = base - (k + 1) * (seg + sgap) + sgap
                val f = k / segs.toFloat()
                val col = if (f < 0.55f) 0x38D838 else if (f < 0.8f) 0xF8D838 else 0xF83800
                if (k < lit) { p.rect(x, y, x + bw - 1, y + seg - 1, col); p.rect(x, y, x + bw - 1, y, mix(col, 0xFFFFFF, 0.45f)) }
                else p.rect(x, y, x + bw - 1, y + seg - 1, mix(BG, col, 0.13f))
            }
            val pk = (peak[i] * segs).roundToInt()
            if (pk > lit && pk > 0) { val y = base - pk * (seg + sgap) + sgap; p.rect(x, y, x + bw - 1, y + seg - 2, 0xFAFAFA) }
            for (k in 0 until 3) p.rect(x, base + 2 + k * 3, x + bw - 1, base + 2 + k * 3, mix(BG, 0x38D838, (v[i] * 0.5f) * (0.35f - k * 0.1f) / 0.35f))
        }
    }
    private companion object { const val BG = 0x0A0A1C }
}

// ---- 2. Rock Field (glowing vector rocks, a ship that fires on the beat) -------------------------------------------------

class RockFieldViz : Visualizer() {
    override val id = "rocks"
    override val vector = true
    private class Rock(var x: Float, var y: Float, var vx: Float, var vy: Float, var size: Float, val shape: FloatArray, var rot: Float, val spin: Float, val band: Int) { var now = size }
    private class Dot(var x: Float, var y: Float, var vx: Float, var vy: Float, var life: Float)
    private val rnd = Random(4)
    private val rocks = mutableListOf<Rock>()
    private val shots = mutableListOf<Dot>()
    private val bits = mutableListOf<Dot>()
    private val bands = FloatArray(9)
    private var angle = -0.6f
    private var aim = -0.6f
    private var cool = 0f
    private var quiet = 0f
    private var score = 0
    private var spawn = 0f
    private var level = 0f
    private val shipX = 0.46f; private val shipY = 0.52f

    private fun newRock(size: Float, x: Float? = null, y: Float? = null): Rock {
        val k = 9 + rnd.nextInt(3)
        val edge = rnd.nextInt(4)
        val px = x ?: when (edge) { 0 -> -0.1f; 1 -> 1.1f; else -> rnd.nextFloat() }
        val py = y ?: when (edge) { 2 -> -0.1f; 3 -> 1.1f; else -> rnd.nextFloat() }
        val a = rnd.nextFloat() * 2 * PI.toFloat(); val sp = 0.03f + rnd.nextFloat() * 0.05f
        return Rock(px, py, cos(a) * sp, sin(a) * sp, size, FloatArray(k) { 0.72f + 0.28f * rnd.nextFloat() }, rnd.nextFloat() * 6f,
            (rnd.nextFloat() - 0.5f) * 0.8f, rnd.nextInt(9))
    }

    init { repeat(8) { rocks += newRock(0.05f + rnd.nextFloat() * 0.06f, rnd.nextFloat(), rnd.nextFloat()).also { r -> if (hypot(r.x - shipX, r.y - shipY) < 0.2f) r.x = (r.x + 0.5f) % 1f } } }

    override fun step(s: SoundFrame, dt: Float) {
        s.bandsOf(9, bands)
        level = s.level
        val go = 0.5f + s.level * 1.2f
        for (r in rocks) {
            r.x += r.vx * dt * go; r.y += r.vy * dt * go; r.rot += r.spin * dt * go
            r.now = r.size * (0.75f + 0.6f * bands[r.band])
            if (r.x < -0.15f) r.x += 1.3f; if (r.x > 1.15f) r.x -= 1.3f
            if (r.y < -0.15f) r.y += 1.3f; if (r.y > 1.15f) r.y -= 1.3f
        }
        cool -= dt; quiet += dt
        // On a beat (or now and then when there is none) the ship turns to the biggest rock near it and fires.
        if (s.playing && cool <= 0f && (s.beat || quiet > 1.3f)) {
            rocks.filter { it.x in 0f..1f && it.y in 0f..1f }.maxByOrNull { it.now / (0.3f + hypot(it.x - shipX, it.y - shipY)) }?.let { t ->
                aim = atan2(t.y - shipY, t.x - shipX)
            }
            shots += Dot(shipX + cos(angle) * 0.05f, shipY + sin(angle) * 0.05f, cos(aim) * 0.9f, sin(aim) * 0.9f, 1.1f)
            cool = 0.14f; quiet = 0f
        }
        var d = aim - angle
        while (d > PI) d -= (2 * PI).toFloat(); while (d < -PI) d += (2 * PI).toFloat()
        angle += d * min(1f, dt * 10f)
        val hit = mutableListOf<Rock>()
        val it = shots.iterator()
        while (it.hasNext()) {
            val b = it.next()
            b.x += b.vx * dt; b.y += b.vy * dt; b.life -= dt
            val r = rocks.firstOrNull { r -> r !in hit && hypot(r.x - b.x, r.y - b.y) < r.now }
            if (r != null) { hit += r; it.remove() } else if (b.life <= 0f) it.remove()
        }
        for (r in hit) {
            rocks.remove(r)
            score += if (r.size > 0.07f) 20 else if (r.size > 0.045f) 50 else 100
            repeat(14) { val a = rnd.nextFloat() * 6.3f; val sp = 0.1f + rnd.nextFloat() * 0.3f; bits += Dot(r.x, r.y, cos(a) * sp, sin(a) * sp, 0.4f + rnd.nextFloat() * 0.4f) }
            if (r.size > 0.04f) repeat(2) { k ->
                rocks += newRock(r.size * 0.6f, r.x, r.y).also { n -> val a = atan2(r.vy, r.vx) + (if (k == 0) 1.2f else -1.2f); n.vx = cos(a) * 0.09f; n.vy = sin(a) * 0.09f }
            }
        }
        bits.removeAll { b -> b.x += b.vx * dt; b.y += b.vy * dt; b.life -= dt; b.life <= 0f }
        spawn -= dt
        if (rocks.size < 7 && spawn <= 0f) { rocks += newRock(0.06f + rnd.nextFloat() * 0.06f); spawn = 0.6f }
    }

    override fun DrawScope.draw(s: SoundFrame) {
        drawRect(Color.Black)
        val side = min(size.width, size.height)
        val ox = (size.width - side) / 2f; val oy = (size.height - side) / 2f
        val u = side / 360f
        fun P(x: Float, y: Float) = Offset(ox + x * side, oy + y * side)
        fun glow(path: Path) {
            drawPath(path, Color(0.45f, 0.72f, 1f, 0.10f), style = Stroke(10f * u, cap = StrokeCap.Round, join = StrokeJoin.Round))
            drawPath(path, Color(0.6f, 0.82f, 1f, 0.28f), style = Stroke(5f * u, cap = StrokeCap.Round, join = StrokeJoin.Round))
            drawPath(path, Color(0.93f, 0.97f, 1f), style = Stroke(2.2f * u, cap = StrokeCap.Round, join = StrokeJoin.Round))
        }
        for (r in rocks) {
            val path = Path()
            r.shape.forEachIndexed { j, f ->
                val a = r.rot + j * 2 * PI.toFloat() / r.shape.size
                val o = P(r.x + cos(a) * r.now * f, r.y + sin(a) * r.now * f)
                if (j == 0) path.moveTo(o.x, o.y) else path.lineTo(o.x, o.y)
            }
            path.close(); glow(path)
        }
        // The ship.
        fun S(dx: Float, dy: Float) = P(shipX + (dx * cos(angle) - dy * sin(angle)) / 360f, shipY + (dx * sin(angle) + dy * cos(angle)) / 360f)
        val ship = Path().apply {
            val a = S(16f, 0f); moveTo(a.x, a.y)
            listOf(S(-11f, -10f), S(-6f, 0f), S(-11f, 10f), S(16f, 0f)).forEach { lineTo(it.x, it.y) }
        }
        glow(ship)
        if (level > 0.15f && (s.time * 20f).toInt() % 2 == 0) {
            val f = Path().apply { val a = S(-8f, -4f); moveTo(a.x, a.y); val b = S(-8f - 10f * level, 0f); lineTo(b.x, b.y); val c = S(-8f, 4f); lineTo(c.x, c.y) }
            drawPath(f, Color(0.5f, 0.8f, 1f), style = Stroke(2f * u))
        }
        for (b in shots) drawCircle(Color.White, 2.6f * u, P(b.x, b.y))
        for (b in bits) drawCircle(Color(1f, 1f, 1f, (b.life * 1.6f).coerceIn(0f, 1f)), 1.6f * u, P(b.x, b.y))
        // The score in seven-segment strokes.
        val digits = score.coerceAtMost(99999).toString().padStart(5, '0')
        val seg = mapOf('0' to "abcdef", '1' to "bc", '2' to "abged", '3' to "abgcd", '4' to "fgbc", '5' to "afgcd", '6' to "afgedc", '7' to "abc", '8' to "abcdefg", '9' to "abcdfg")
        digits.forEachIndexed { i, ch ->
            val x = 0.06f + i * 0.04f; val y = 0.05f; val w = 0.026f; val h = 0.046f
            val ends = mapOf('a' to floatArrayOf(0f, 0f, w, 0f), 'b' to floatArrayOf(w, 0f, w, h / 2), 'c' to floatArrayOf(w, h / 2, w, h),
                'd' to floatArrayOf(0f, h, w, h), 'e' to floatArrayOf(0f, h / 2, 0f, h), 'f' to floatArrayOf(0f, 0f, 0f, h / 2), 'g' to floatArrayOf(0f, h / 2, w, h / 2))
            for (sn in seg[ch].orEmpty()) {
                val e = ends[sn]!!
                drawLine(Color(0.93f, 0.97f, 1f), P(x + e[0], y + e[1]), P(x + e[2], y + e[3]), 2.2f * u, StrokeCap.Round)
            }
        }
        // Faint scan lines.
        var y = oy; val line = Color(0f, 0f, 0f, 0.35f)
        while (y < oy + side) { drawRect(line, Offset(ox, y), Size(side, u * 1.2f)); y += u * 4f }
    }
}

// ---- 3. Formation (own pixel aliens, a column for each band) ------------------------------------------------------------

class FormationViz : Visualizer() {
    override val id = "formation"
    override val w = 136
    override val h = 136
    override val edge = BG
    private val kinds = listOf(
        listOf(Sprite("...1111...", ".11111111.", "11.1111.11", "1111111111", ".1.1..1.1.", "1..1..1..1"),
            Sprite("...1111...", ".11111111.", "11.1111.11", "1111111111", "..1.11.1..", ".1......1.")),
        listOf(Sprite("1........1", ".1.1111.1.", "..11..11..", ".11111111.", "11.1111.11", "1..1..1..1"),
            Sprite("..1....1..", ".1.1111.1.", "..11..11..", ".11111111.", "11.1111.11", ".1.1..1.1.")),
        listOf(Sprite("....11....", "..111111..", ".11.11.11.", "1111111111", "..1.11.1..", ".1......1."),
            Sprite("....11....", "..111111..", ".11.11.11.", "1111111111", "..1.11.1..", "1........1")),
        listOf(Sprite(".11111111.", "11..11..11", "1111111111", ".1.1111.1.", "1.1....1.1", ".........."),
            Sprite(".11111111.", "11..11..11", "1111111111", ".1.1111.1.", ".1.1..1.1.", "..........")),
        listOf(Sprite("..1....1..", "1111111111", "1.11..11.1", "1111111111", ".11.11.11.", "1........1"),
            Sprite("..1....1..", "1111111111", "1.11..11.1", "1111111111", ".11.11.11.", ".1......1.")),
    )
    private val colours = intArrayOf(0xFF5AC8, 0x5ADCFF, 0xFFE650, 0x6EF06E, 0xFF963C)
    private val cannon = Sprite("...11...", "..1111..", ".111111.", "11111111", "11.11.11")
    private val cols = 8; private val rows = 5
    private val alive = Array(cols) { BooleanArray(rows) { true } }
    private val bands = FloatArray(cols)
    private val hop = FloatArray(cols)
    private val rnd = Random(2)
    private var shift = 0f; private var dir = 1; private var drop = 0
    private var frame = 0
    private var gunX = 60f
    private var shotY = -1f; private var shotX = 0f
    private val drops = mutableListOf<FloatArray>()      // x, y of the aliens' shots
    private var boom = 0f; private var boomX = 0; private var boomY = 0
    private var score = 0; private var best = 0; private var wave = 1
    private var nextWave = 0f
    private var cool = 0f
    private val shields = Array(4) { BooleanArray(18 * 10) }
    private val stars = Array(40) { intArrayOf(rnd.nextInt(136), rnd.nextInt(136), rnd.nextInt(3)) }

    init { resetShields() }
    private fun resetShields() {
        for (s in shields) for (y in 0 until 10) for (x in 0 until 18) s[y * 18 + x] = !(y >= 6 && x in 5..12) && !(y == 0 && (x == 0 || x == 17))
    }
    private fun colX(c: Int) = 7 + c * 16 + shift.toInt()
    private fun rowY(r: Int, c: Int) = 22 + drop + r * 12 - hop[c].toInt()

    override fun step(s: SoundFrame, dt: Float) {
        s.bandsOf(cols, bands)
        for (c in 0 until cols) hop[c] += (bands[c] * 9f - hop[c]) * min(1f, dt * 14f)
        if (s.beat) {
            frame = 1 - frame
            shift += 2f * dir
            if (shift > 6f || shift < -6f) { dir = -dir; drop = (drop + 2).coerceAtMost(14) }
        }
        val any = alive.any { col -> col.any { it } }
        if (!any) {
            nextWave -= dt
            if (nextWave <= 0f) { for (col in alive) col.fill(true); drop = 0; wave++; resetShields() }
        }
        // The cannon goes under the loudest column that still has aliens and fires on the beat.
        val target = (0 until cols).filter { c -> alive[c].any { it } }.maxByOrNull { bands[it] }
        if (target != null) gunX += ((colX(target) + 1f) - gunX).coerceIn(-70f * dt, 70f * dt)
        cool -= dt
        if (shotY < 0f && target != null && cool <= 0f && (s.beat || s.pulse > 0.7f) && abs(gunX - colX(target) - 1f) < 3f) { shotY = h - 23f; shotX = gunX + 3f; cool = 0.2f }
        if (shotY >= 0f) {
            shotY -= 170f * dt
            val c = ((shotX - 7f - shift) / 16f).toInt()
            if (c in 0 until cols && shotX - colX(c) in 0f..10f) {
                for (r in rows - 1 downTo 0) if (alive[c][r] && shotY <= rowY(r, c) + 5) {
                    alive[c][r] = false; boom = 0.3f; boomX = colX(c) + 5; boomY = rowY(r, c) + 3
                    score += (rows - r) * 10; best = max(best, score); shotY = -1f
                    if (alive.none { col -> col.any { it } }) nextWave = 1.2f
                    break
                }
            }
            if (shotY < 10f) shotY = -1f
        }
        boom -= dt
        // Now and then an alien drops a shot that eats into the shields.
        if (s.playing && s.treble > 0.55f && rnd.nextFloat() < dt * 3f && drops.size < 3) {
            val c = rnd.nextInt(cols); val r = (rows - 1 downTo 0).firstOrNull { alive[c][it] }
            if (r != null) drops += floatArrayOf(colX(c) + 5f, rowY(r, c) + 7f)
        }
        val it = drops.iterator()
        while (it.hasNext()) {
            val d = it.next(); d[1] += 60f * dt
            val k = ((d[0] - 8f) / 34f).toInt(); val sx = 8 + k * 34; val sy = h - 34
            if (k in 0..3 && d[0].toInt() - sx in 0 until 18 && d[1].toInt() - sy in 0 until 10) {
                val px = d[0].toInt() - sx; val py = d[1].toInt() - sy
                if (shields[k][py * 18 + px]) { for (yy in -1..1) for (xx in -1..1) { val a = px + xx; val b = py + yy; if (a in 0 until 18 && b in 0 until 10) shields[k][b * 18 + a] = false }; it.remove(); continue }
            }
            if (d[1] > h - 13) it.remove()
        }
    }

    override fun paint(p: Pixels) {
        p.clear(BG)
        for (st in stars) p.set(st[0], st[1], intArrayOf(0x3C3C6E, 0x7878AA, 0xC8C8FF)[(st[2] + (frame)) % 3])
        p.text(3, 3, "SCORE " + score.toString().padStart(5, '0'), 0xF0F0F0)
        p.text(p.w - 31, 3, "HI " + best.coerceAtLeast(score).toString().padStart(4, '0').takeLast(4), 0xF8B800)
        for (c in 0 until cols) for (r in 0 until rows) if (alive[c][r]) {
            val col = if (bands[c] > 0.62f) mix(colours[r], 0xFFFFFF, 0.35f) else colours[r]
            p.sprite(colX(c), rowY(r, c), kinds[r][frame], intArrayOf(col))
        }
        if (boom > 0f) for ((dx, dy) in listOf(-3 to 0, 3 to 0, 0 to -3, 0 to 3, -2 to -2, 2 to 2, -2 to 2, 2 to -2)) p.set(boomX + dx, boomY + dy, 0xFFFFFF)
        for (k in 0 until 4) { val sx = 8 + k * 34; val sy = p.h - 34; for (y in 0 until 10) for (x in 0 until 18) if (shields[k][y * 18 + x]) p.set(sx + x, sy + y, 0x50DC78) }
        for (d in drops) p.rect(d[0].toInt(), d[1].toInt(), d[0].toInt(), d[1].toInt() + 2, 0xFF8080)
        p.sprite(gunX.toInt(), p.h - 19, cannon, intArrayOf(0x78C8FF))
        if (shotY >= 0f) p.rect(shotX.toInt(), shotY.toInt(), shotX.toInt(), shotY.toInt() + 3, 0xFFFFFF)
        p.rect(0, p.h - 13, p.w - 1, p.h - 13, 0x50DC78)
        p.text(3, p.h - 9, "WAVE $wave", 0xC8C8C8)
    }
    private companion object { const val BG = 0x060414 }
}

// ---- 4. Brick Breaker (bricks lit by the bands) ------------------------------------------------------------------------

class BrickBreakerViz : Visualizer() {
    override val id = "bricks"
    override val edge = BG
    private val cols = 14; private val rows = 12; private val bw = 11; private val bh = 5
    private val x0 = 4; private val y0 = 20
    private val lit = FloatArray(cols)
    private val bands = FloatArray(cols)
    private val flash = Array(cols) { FloatArray(rows) }
    private val rain = intArrayOf(0xFF3C3C, 0xFF7828, 0xFFBE28, 0xFAF03C, 0x8CE63C, 0x3CD26E, 0x28C8C8, 0x3296FF, 0x5A64FF, 0x9650FF, 0xD250E6, 0xFF50AA)
    private var bx = 90f; private var by = 140f; private var vx = 0.6f; private var vy = -0.8f
    private var boost = 0f
    private var padX = 80f
    private val trail = ArrayDeque<Pair<Int, Int>>()
    private var score = 0; private var round = 1

    override fun step(s: SoundFrame, dt: Float) {
        s.bandsOf(cols, bands)
        for (c in 0 until cols) lit[c] += (bands[c] * rows - lit[c]) * min(1f, dt * 12f)
        for (c in 0 until cols) for (r in 0 until rows) flash[c][r] = max(0f, flash[c][r] - dt * 4f)
        if (s.beat) boost = 0.35f
        boost -= dt
        val speed = (60f + s.level * 90f) * (if (boost > 0f) 1.35f else 1f) * (if (s.playing) 1f else 0.25f)
        val len = hypot(vx, vy); vx /= len; vy /= len
        var nx = bx + vx * speed * dt; var ny = by + vy * speed * dt
        if (nx < 4f) { nx = 4f; vx = abs(vx) }; if (nx > 175f) { nx = 175f; vx = -abs(vx) }
        if (ny < 14f) { ny = 14f; vy = abs(vy) }
        // The lit bricks of the ball's column: bounce off the lowest lit one.
        val c = ((nx - x0) / (bw + 1)).toInt()
        if (c in 0 until cols && vy < 0f) {
            val n = lit[c].roundToInt().coerceIn(0, rows)
            val bottom = y0 + rows * (bh + 1)
            val top = bottom - n * (bh + 1)
            if (n > 0 && ny <= bottom && ny >= top - 2) { vy = abs(vy); flash[c][n - 1] = 1f; score += 10; ny = bottom.toFloat() + 1f }
        }
        val padY = 162f
        if (vy > 0f && ny >= padY - 2f && by < padY - 2f) {
            if (abs(nx - padX) < 17f) { vy = -abs(vy); vx = ((nx - padX) / 17f) * 0.9f; ny = padY - 3f }
        }
        if (ny > 182f) { nx = padX; ny = padY - 4f; vx = 0.5f; vy = -0.8f; round++ }
        bx = nx; by = ny
        padX += ((bx + vx * 10f) - padX).coerceIn(-110f * dt, 110f * dt)
        padX = padX.coerceIn(18f, 162f)
        trail.addLast(bx.toInt() to by.toInt()); while (trail.size > 6) trail.removeFirst()
    }

    override fun paint(p: Pixels) {
        p.clear(BG)
        p.rect(0, 10, 2, p.h - 1, 0x6E6E82); p.rect(p.w - 3, 10, p.w - 1, p.h - 1, 0x6E6E82); p.rect(0, 10, p.w - 1, 12, 0x6E6E82)
        p.text(4, 3, "1UP " + score.coerceAtMost(99999).toString().padStart(5, '0'), 0xF0F0F0)
        p.text(p.w - 26, 3, "RD " + round.coerceAtMost(99).toString().padStart(2, '0'), 0x78DCFF)
        for (c in 0 until cols) {
            val n = lit[c].roundToInt().coerceIn(0, rows)
            for (r in 0 until rows) {
                val x = x0 + c * (bw + 1); val y = y0 + (rows - 1 - r) * (bh + 1)
                val col = rain[rows - 1 - r]
                if (r < n) {
                    val f = flash[c][r]
                    val cc = if (f > 0f) mix(col, 0xFFFFFF, f * 0.8f) else col
                    p.rect(x, y, x + bw - 1, y + bh - 1, cc)
                    p.rect(x, y, x + bw - 1, y, mix(cc, 0xFFFFFF, 0.5f)); p.rect(x, y + bh - 1, x + bw - 1, y + bh - 1, mix(cc, 0x000000, 0.4f))
                } else p.frame(x, y, x + bw - 1, y + bh - 1, mix(BG, col, 0.22f))
            }
        }
        trail.forEachIndexed { i, (x, y) -> p.rect(x, y, x + 1, y + 1, mix(BG, 0xFFFFFF, 0.12f + i * 0.12f)) }
        p.rect(bx.toInt() - 1, by.toInt() - 1, bx.toInt() + 2, by.toInt() + 2, 0xFFFFFF)
        val px = padX.toInt()
        p.rect(px - 15, 162, px + 15, 165, 0xC8C8DC); p.rect(px - 15, 162, px - 12, 165, 0xFF5050); p.rect(px + 12, 162, px + 15, 165, 0xFF5050)
    }
    private companion object { const val BG = 0x0C0C16 }
}

// ---- 5. Block Drop (falling blocks that stack to the music) ---------------------------------------------------------------

class BlockDropViz : Visualizer() {
    override val id = "blocks"
    override val edge = 0x101030
    private val cols = 18; private val rows = 21; private val cell = 8
    private val wx = (180 - cols * cell) / 2; private val wy = 8
    private val grid = IntArray(cols * rows)            // 0 empty, else a colour number
    private val colours = intArrayOf(0xFF5A5A, 0xFFAA3C, 0xF5E146, 0x5AD25A, 0x46C8F0, 0x6E78FF, 0xD264F0)
    private class Piece(val cells: List<Pair<Int, Int>>, var x: Int, var y: Float, val colour: Int)
    private val shapes = listOf(
        listOf(0 to 0), listOf(0 to 0, 1 to 0), listOf(0 to 0, 0 to 1), listOf(0 to 0, 1 to 0, 2 to 0), listOf(0 to 0, 0 to 1, 0 to 2),
        listOf(0 to 0, 1 to 0, 0 to 1), listOf(0 to 0, 1 to 0, 1 to 1), listOf(0 to 0, 0 to 1, 1 to 1), listOf(1 to 0, 0 to 1, 1 to 1),
    )
    private val falling = mutableListOf<Piece>()
    private val bands = FloatArray(cols)
    private val rnd = Random(9)
    private var spawn = 0f
    private var melt = 0f
    private var lines = 0
    private val clearing = mutableListOf<Int>()
    private var clearT = 0f

    private fun at(x: Int, y: Int) = if (x !in 0 until cols || y >= rows) 1 else if (y < 0) 0 else grid[y * cols + x]
    private fun height(x: Int): Int { for (y in 0 until rows) if (grid[y * cols + x] != 0) return rows - y; return 0 }

    override fun step(s: SoundFrame, dt: Float) {
        s.bandsOf(cols, bands)
        if (clearT > 0f) {
            clearT -= dt
            if (clearT <= 0f) {
                for (row in clearing.sorted()) { for (y in row downTo 1) for (x in 0 until cols) grid[y * cols + x] = grid[(y - 1) * cols + x]; for (x in 0 until cols) grid[x] = 0 }
                lines += clearing.size; clearing.clear()
            }
            return
        }
        // New pieces drop over the columns that are lower than their band wants, faster with louder music and at once on a beat.
        spawn -= dt
        if (s.playing && (spawn <= 0f || s.beat) && falling.size < 10) {
            val want = (0 until cols).map { it to (bands[it] * (rows - 3)).roundToInt() - height(it) }.filter { it.second > 0 }.sortedByDescending { it.second }
            if (want.isNotEmpty()) {
                val shape = shapes[rnd.nextInt(shapes.size)]
                val wide = shape.maxOf { it.first } + 1
                val x = (want[rnd.nextInt(min(3, want.size))].first - rnd.nextInt(wide)).coerceIn(0, cols - wide)
                if (falling.none { f -> abs(f.x - x) < 3 && f.y < 3f }) falling += Piece(shape, x, -3f, rnd.nextInt(colours.size) + 1)
            }
            spawn = (0.32f - s.level * 0.26f).coerceAtLeast(0.06f)
        }
        val speed = 9f + s.level * 16f
        val it = falling.iterator()
        while (it.hasNext()) {
            val f = it.next()
            val ny = f.y + speed * dt
            val blocked = f.cells.any { (cx, cy) -> at(f.x + cx, ny.toInt() + cy + 1) != 0 }
            if (blocked) {
                for ((cx, cy) in f.cells) { val y = ny.toInt() + cy; if (y in 0 until rows) grid[y * cols + f.x + cx] = f.colour }
                it.remove()
            } else f.y = ny
        }
        // Columns well above their band lose their top block.
        melt -= dt
        if (melt <= 0f) {
            for (x in 0 until cols) {
                val hgt = height(x)
                if (hgt > (bands[x] * (rows - 3)).roundToInt() + 3) grid[(rows - hgt) * cols + x] = 0
            }
            melt = 0.12f
        }
        for (y in 0 until rows) if ((0 until cols).all { grid[y * cols + it] != 0 }) clearing += y
        if (clearing.isNotEmpty()) clearT = 0.22f
    }

    private fun block(p: Pixels, x: Int, y: Int, c: Int) {
        p.rect(x, y, x + cell - 2, y + cell - 2, c)
        p.rect(x, y, x + cell - 2, y, mix(c, 0xFFFFFF, 0.55f)); p.rect(x, y, x, y + cell - 2, mix(c, 0xFFFFFF, 0.3f))
        p.rect(x, y + cell - 2, x + cell - 2, y + cell - 2, mix(c, 0x000000, 0.45f)); p.rect(x + cell - 2, y, x + cell - 2, y + cell - 2, mix(c, 0x000000, 0.3f))
    }

    override fun paint(p: Pixels) {
        p.clear(0x101030)
        p.text(2, 1, "LINES " + lines.coerceAtMost(999).toString().padStart(3, '0'), 0xE6E6FF)
        p.rect(wx - 3, wy - 1, wx - 1, wy + rows * cell, 0x7A7AA0); p.rect(wx + cols * cell, wy - 1, wx + cols * cell + 2, wy + rows * cell, 0x7A7AA0)
        p.rect(wx - 3, wy + rows * cell, wx + cols * cell + 2, wy + rows * cell + 2, 0x7A7AA0)
        p.rect(wx, wy, wx + cols * cell - 1, wy + rows * cell - 1, 0x0A0A22)
        for (x in 0 until cols) for (y in 0 until rows) p.set(wx + x * cell + cell / 2, wy + y * cell + cell / 2, 0x1C1C44)
        for (y in 0 until rows) for (x in 0 until cols) {
            val v = grid[y * cols + x]
            if (v != 0) block(p, wx + x * cell, wy + y * cell, if (y in clearing && ((clearT * 20).toInt() % 2 == 0)) 0xFFFFFF else colours[v - 1])
        }
        for (f in falling) for ((cx, cy) in f.cells) { val y = f.y.toInt() + cy; if (y >= 0) block(p, wx + (f.x + cx) * cell, wy + y * cell, colours[f.colour - 1]) }
        // A small level meter at the top right.
        for (i in 0 until 12) { val v = bands[i * cols / 12]; p.rect(130 + i * 4, 6 - (v * 5).toInt(), 132 + i * 4, 6, if (v > 0.7f) 0xFF7A5A else 0x6EE6A0) }
    }
}

// ---- 6. Jungle Run (an explorer in an old-console jungle) ------------------------------------------------------------------

class JungleRunViz : Visualizer() {
    override val id = "jungle"
    override val w = 90
    override val h = 180
    override val aspect = 2f
    override val edge = 0x000000
    // The explorer: hat, skin, shirt, trousers, boots. Own design.
    private val runA = Sprite("..11..", ".1111.", "..22..", "..2...", ".335..", "3335..", "2.35..", "..33..", "..44..", ".4.44.", ".4..4.", "4...4.", "55..55")
    private val runB = Sprite("..11..", ".1111.", "..22..", "..2...", ".335..", ".335..", ".335..", ".233..", "..44..", "..44..", "..44..", "..4...", "..55..")
    private val jump = Sprite("..11..", ".1111.", "..22..", "2.2..2", "33533.", ".335..", ".335..", "..33..", "..44..", ".4444.", "4....4", "55..55", "......")
    private val swing = Sprite("2....2", "2.11.2", ".1111.", ".322..", ".335..", ".335..", ".335..", "..33..", "..44..", "..44..", ".4..4.", ".4..4.", "55..55")
    private val explorer = intArrayOf(0xC8A060, 0xE6A878, 0xC83C3C, 0x2C3E8C, 0x5A3A1A)
    private val gem = Sprite(".1.", "121", ".1.")
    private var world = 0f
    private var bass = 0f
    private var jumpT = -1f
    private var frameT = 0f
    private var score = 0f
    private var sparkle = 0f
    private val bands = FloatArray(15)
    private val wall = FloatArray(15)
    private val stones = mutableListOf<Float>()      // world x
    private val gems = mutableListOf<Float>()
    private var swingPhase = 0f
    private var tempo = 120f
    private val rnd = Random(11)
    private val heroX = 18f
    private val groundY = 116

    private fun pitCentre(k: Int): Float = 60f + k * 95f + ((k * 7919) % 31)
    private fun pitWidth() = 9f + bass * 16f

    override fun step(s: SoundFrame, dt: Float) {
        s.bandsOf(15, bands)
        for (i in 0 until 15) wall[i] += (bands[i] * 46f - wall[i]) * min(1f, dt * 12f)
        bass += (s.bass - bass) * min(1f, dt * 6f)
        tempo = s.tempo
        val speed = (12f + s.level * 22f) * (if (s.playing) 1f else 0.15f)
        world += speed * dt
        frameT += dt * (2f + s.level * 6f)
        swingPhase += dt * PI.toFloat() * tempo / 60f
        score += speed * dt * 10f
        // Stones roll in on beats; the explorer jumps them.
        if (s.beat && stones.none { it > world + heroX + 30f } && rnd.nextFloat() < 0.7f) stones += world + 100f
        for (i in stones.indices) stones[i] -= 10f * dt
        stones.removeAll { it < world - 10f }
        val heroW = world + heroX
        if (jumpT < 0f && stones.any { it - heroW in 2f..9f } && !overPit(heroW)) jumpT = 0f
        if (jumpT >= 0f) { jumpT += dt; if (jumpT > 0.55f) jumpT = -1f }
        if (s.pulse > 0.95f && s.level > 0.45f && gems.none { it > heroW }) gems += heroW + 70f
        if (gems.removeAll { it < heroW }) { score += 500f; sparkle = 0.5f }
        sparkle -= dt
    }

    private fun overPit(wx: Float): Boolean {
        val k = ((wx - 60f) / 95f).roundToInt()
        return k >= 0 && abs(wx - pitCentre(k)) < pitWidth() / 2f + 2f
    }

    override fun paint(p: Pixels) {
        p.clear(0x000000)
        // Canopy, trunks (half speed) and the air of the jungle.
        p.rect(0, 9, p.w - 1, groundY - 1, 0x2E6E1E)
        for (x in 0 until p.w) {
            val wx = x + world * 0.5f
            val bottom = 44 + (3 * sin(wx / 5f) + 2 * sin(wx / 2.3f)).toInt()
            p.rect(x, 9, x, bottom, 0x1C5A14)
            if (((x + (world * 0.5f).toInt()) / 2 + bottom) % 5 == 0) p.set(x, bottom - 2, 0x3C8C28)
        }
        var t = -((world * 0.5f) % 23f)
        while (t < p.w) {
            val x = t.toInt()
            p.rect(x, 40, x + 2, groundY - 1, 0x6B3E1E); p.rect(x, 40, x, groundY - 1, 0x8C5A2E)
            t += 23f
        }
        // Pits with water, and a vine over each to swing on.
        val heroW = world + heroX
        val pw = pitWidth()
        val kFirst = ((world - 60f) / 95f).toInt() - 1
        p.rect(0, groundY, p.w - 1, groundY + 4, 0xB4A440)
        p.rect(0, groundY + 5, p.w - 1, groundY + 10, 0x6B4423)
        var hanging: Pair<Int, Int>? = null
        for (k in kFirst..kFirst + 3) {
            if (k < 0) continue
            val cx = pitCentre(k) - world
            val a = (cx - pw / 2).toInt(); val b = (cx + pw / 2).toInt()
            p.rect(a, groundY, b, groundY + 4, 0x1C3F94)
            for (x in a..b) if ((x + (world * 2).toInt()) % 6 == 0) p.set(x, groundY + 1, 0x5A82D2)
            // The vine: idle swing by the tempo, or carrying the explorer across.
            val pivotX = cx; val pivotY = 26f; val len = 64f
            val across = (heroW - (pitCentre(k) - pw / 2 - 8f)) / (pw + 16f)
            val ang = if (across in 0f..1f) -0.85f + 1.7f * across else 0.85f * sin(swingPhase + k)
            val ex = pivotX + len * sin(ang) / 2f; val ey = pivotY + len * cos(ang)     // (half: the pixels are twice as wide)
            p.line(pivotX.toInt(), pivotY.toInt(), ex.toInt(), ey.toInt(), 0x7A8C28)
            if (across in 0f..1f) hanging = ex.toInt() to ey.toInt()
        }
        for (st in stones) {
            val x = (st - world).toInt(); val roll = ((world + st) / 2f).toInt() % 2
            p.disc(x, groundY - 3, 2, 0x8C8C8C); p.set(x - 1 + roll, groundY - 4, 0xC8C8C8)
        }
        for (g in gems) p.sprite((g - world).toInt() - 1, groundY - 5, gem, intArrayOf(0xF0D23C, 0xFFFFFF))
        // The explorer.
        val hx = heroX.toInt()
        val hang = hanging
        when {
            hang != null -> p.sprite(hang.first - 3, hang.second, swing, explorer)
            jumpT >= 0f -> { val hgt = (sin(jumpT / 0.55f * PI) * 11f).toInt(); p.sprite(hx - 3, groundY - 13 - hgt, jump, explorer) }
            else -> p.sprite(hx - 3, groundY - 13, if (frameT.toInt() % 2 == 0) runA else runB, explorer)
        }
        if (sparkle > 0f) for ((dx, dy) in listOf(-4 to -16, 4 to -16, 0 to -19, -5 to -10, 5 to -10)) p.set(hx + dx, groundY + dy, 0xFFF0A0)
        // Underground: the brick walls are the bars.
        val top = groundY + 11
        p.rect(0, top, p.w - 1, p.h - 1, 0x000000)
        for (i in 0 until 15) {
            val x = 1 + i * 6; val hgt = wall[i].toInt().coerceIn(0, p.h - top - 4)
            for (y in p.h - 3 - hgt until p.h - 3) {
                val row = (p.h - 3 - y) / 3
                if ((p.h - 3 - y) % 3 == 0) p.rect(x, y, x + 4, y, 0x5A1E14)
                else { p.rect(x, y, x + 4, y, 0xB43C28); p.set(x + (if (row % 2 == 0) 4 else 2), y, 0x5A1E14) }
            }
        }
        p.rect(0, p.h - 3, p.w - 1, p.h - 1, 0x6B4423)
        p.rect(0, 0, p.w - 1, 8, 0x000000)
        p.text(2, 2, score.toInt().coerceAtMost(999999).toString().padStart(6, '0'), 0xE6E6E6)
    }
}

// ---- 7. Horizon (a 16-bit sunset) ---------------------------------------------------------------------------------------

class HorizonViz : Visualizer() {
    override val id = "horizon"
    override val edge = 0x14062A
    private val hz = 104
    private val sky = intArrayOf(0x14062A, 0x2C0A4A, 0x541068, 0x8C1A76, 0xC83278, 0xF86268, 0xFF965A)
    private val stars = Array(40) { intArrayOf(Random(it).nextInt(180), Random(it * 7).nextInt(hz / 2), Random(it * 3).nextInt(100)) }
    private val mount = FloatArray(180)
    private val bands = FloatArray(8)
    private var scroll = 0f
    private var flash = 0f
    private var time = 0f

    override fun step(s: SoundFrame, dt: Float) {
        s.bandsOf(8, bands)
        time = s.time
        scroll = (scroll + dt * (0.25f + s.level * 1.1f)) % 1f
        if (s.beat) flash = 1f
        flash = max(0f, flash - dt * 3f)
        for (x in 0 until 180) {
            val wv = s.wave[(x * s.wave.size / 180).coerceAtMost(s.wave.size - 1)]
            val target = 9f + 6f * sin(x / 9f + time * 0.2f) + 3f * sin(x / 3.7f) + wv * 7f * s.level
            mount[x] += (target - mount[x]) * min(1f, dt * 8f)
        }
    }

    override fun paint(p: Pixels) {
        for (y in 0 until hz) {
            val f = y / hz.toFloat() * (sky.size - 1); val k = f.toInt(); val frac = f - k
            val a = sky[k]; val b = sky[min(k + 1, sky.size - 1)]
            for (x in 0 until p.w) p.set(x, y, if (frac > 0.8f || (frac > 0.5f && (x + y) % 2 == 0)) b else a)
        }
        for (st in stars) if ((st[2] + (time * 3).toInt()) % 7 != 0) p.set(st[0], st[1], if (st[2] < 30) 0xFFFFFF else 0xB496DC)
        // The sun: stripes in its lower half, as wide as the bands are loud.
        val cx = p.w / 2; val cy = hz - 8; val r = 38 + (flash * 2).toInt()
        for (y in cy - r..cy) {
            val dy = y - cy; val half = kotlin.math.sqrt((r * r - dy * dy).toFloat()).toInt()
            val t = (y - (cy - r)) / r.toFloat()
            if (t > 0.45f) { val band = ((t - 0.45f) / 0.55f * 7.99f).toInt(); val gap = 1 + (bands[band] * 3).toInt(); if (((y - cy) % 6 + 6) % 6 < gap) continue }
            p.rect(cx - half, y, cx + half, y, mix(0xFFF05A, 0xFF4696, t))
        }
        for (x in 0 until p.w) { val top = hz - 6 - mount[x].toInt(); p.rect(x, top, x, hz - 1, 0x28084A); p.set(x, top, 0xFF6EC8) }
        p.rect(0, hz, p.w - 1, p.h - 1, 0x0E021E)
        for (k in 0 until 14) {
            val f = ((k + scroll) / 13f); val y = hz + (Math.pow(f.toDouble(), 2.2) * (p.h - hz)).toInt()
            if (y in hz until p.h) p.rect(0, y, p.w - 1, y, if (k > 2) 0xFF28C8 else 0x961E8C)
        }
        for (k in -14..14) p.line(p.w / 2 + k * 3, hz, p.w / 2 + k * 26, p.h - 1, 0xFF28C8)
        p.rect(0, hz, p.w - 1, hz, mix(0xFFC8FF, 0xFFFFFF, flash))
    }
}

// ---- 8. Pocket Scope (a four-green handheld screen) ----------------------------------------------------------------------

class PocketScopeViz : Visualizer() {
    override val id = "scope"
    override val edge = 0x56586E
    private val g = intArrayOf(0x9BBC0F, 0x8BAC0F, 0x306230, 0x0F380F)
    private val lx = 10; private val ly = 10; private val lw = 160; private val lh = 144
    private val shade = FloatArray(lw * lh)
    private val now = IntArray(lw * lh)
    private val line = BooleanArray(lw * lh)          // the wave: drawn fresh each frame, no ghosting
    private val bands = FloatArray(20)
    private val peaks = FloatArray(20)
    private val note = Sprite("..111", "..1.1", "..1..", "111..", "111..", ".1...")
    private var hopY = 0f

    override fun step(s: SoundFrame, dt: Float) {
        s.bandsOf(20, bands)
        for (i in 0 until 20) peaks[i] = if (bands[i] > peaks[i]) bands[i] else max(0f, peaks[i] - dt * 0.5f)
        hopY = s.pulse * 4f
        now.fill(0)
        fun put(x: Int, y: Int, v: Int) { if (x in 0 until lw && y in 0 until lh && now[y * lw + x] < v) now[y * lw + x] = v }
        for (x in 0 until lw step 8) for (y in 10..92) put(x, y, 1)
        for (y in 10..92 step 12) for (x in 0 until lw) put(x, y, 1)
        line.fill(false)
        var prev = -1
        val wn = s.wave.size
        for (x in 0 until lw) {
            val j = (x * wn / lw).coerceIn(1, wn - 2)
            val v = (s.wave[j - 1] + s.wave[j] + s.wave[j + 1]) / 3f
            val y = (51 - v * 34f * min(1f, s.level * 2.5f + 0.15f)).toInt().coerceIn(11, 91)
            if (prev >= 0) for (yy in min(prev, y)..max(prev, y)) line[yy * lw + x] = true else line[y * lw + x] = true
            prev = y
        }
        for (i in 0 until 20) {
            val x = 2 + i * 8; val hgt = (bands[i] * 40).toInt()
            for (y in 140 - hgt until 140) for (xx in x until x + 6) put(xx, y, if (y > 140 - hgt / 2) 3 else 2)
            val py = 138 - (peaks[i] * 40).toInt()
            for (xx in x until x + 6) put(xx, py, 3)
        }
        // Ghosting: the old screen fades a pixel slowly back to light.
        for (i in shade.indices) shade[i] = if (now[i] >= shade[i]) now[i].toFloat() else max(now[i].toFloat(), shade[i] - dt * 9f)
    }

    override fun paint(p: Pixels) {
        p.clear(0x56586E)
        p.rect(3, 3, p.w - 4, p.h - 4, 0x6E7088)
        p.rect(lx - 2, ly - 2, lx + lw + 1, ly + lh + 1, 0x1E2028)
        for (y in 0 until lh) for (x in 0 until lw) p.set(lx + x, ly + y, if (line[y * lw + x]) g[3] else g[shade[y * lw + x].roundToInt().coerceIn(0, 3)])
        p.text(lx + 3, ly + 2, "CH1 CH2 WAVE NOISE", g[2])
        p.sprite(lx + lw - 12, ly + 3 - hopY.toInt(), note, intArrayOf(g[3]))
        p.disc(16, p.h - 14, 2, 0xE62832); p.set(15, p.h - 15, 0xFF9696)
        p.text(22, p.h - 16, "POWER", 0xA0A2BE)
    }

    override fun DrawScope.over(scale: Float, at: Offset) {
        if (scale < 4f) return
        val c = Color(0xFFA9C64A.toInt()).copy(alpha = 0.45f)
        val wpx = max(1f, scale * 0.14f)
        for (x in 0..lw) drawRect(c, Offset(at.x + (lx + x) * scale - wpx / 2, at.y + ly * scale), Size(wpx, lh * scale))
        for (y in 0..lh) drawRect(c, Offset(at.x + lx * scale, at.y + (ly + y) * scale - wpx / 2), Size(lw * scale, wpx))
    }
}

// ---- 9. Pixel Fire -------------------------------------------------------------------------------------------------------

class PixelFireViz : Visualizer() {
    override val id = "fire"
    override val edge = 0x06040A
    private val fire = IntArray(180 * 180)
    private val pal = IntArray(36).also { pal ->
        val stops = listOf(0 to 0x06040A, 5 to 0x3C0810, 11 to 0x96140A, 17 to 0xDC3C08, 23 to 0xFA8214, 29 to 0xFFC83C, 33 to 0xFFF096, 35 to 0xFFFFFF)
        for (k in 0 until 36) for (j in 0 until stops.size - 1) {
            val (a, ca) = stops[j]; val (b, cb) = stops[j + 1]
            if (k in a..b) { pal[k] = mix(ca, cb, (k - a) / (b - a).toFloat()); break }
        }
    }
    private val bands = FloatArray(12)
    private val rnd = Random(3)
    private val embers = mutableListOf<FloatArray>()

    override fun step(s: SoundFrame, dt: Float) {
        s.bandsOf(12, bands)
        val w = 180; val h = 180
        for (x in 0 until w) {
            val b = bands[min(11, x * 12 / w)]
            fire[(h - 1) * w + x] = if (!s.playing) max(0, fire[(h - 1) * w + x] - 2) else if (rnd.nextFloat() < 0.25f + b * 0.75f) 35 else (35 * b).toInt()
        }
        for (y in 1 until h) for (x in 0 until w) {
            val src = fire[y * w + x]
            if (src == 0) { fire[(y - 1) * w + x] = 0; continue }
            val r = rnd.nextInt(3)
            val dst = (x - r + 1).coerceIn(0, w - 1)
            val b = bands[min(11, x * 12 / w)]
            val decay = if (rnd.nextFloat() < 0.13f + (1f - b) * 0.5f) 1 else 0
            fire[(y - 1) * w + dst] = max(0, src - decay)
        }
        if (s.beat) repeat(8) { embers += floatArrayOf(rnd.nextFloat() * 180f, 150f + rnd.nextFloat() * 20f, (rnd.nextFloat() - 0.5f) * 20f, -40f - rnd.nextFloat() * 50f, 1f + rnd.nextFloat()) }
        embers.removeAll { e -> e[0] += e[2] * dt; e[1] += e[3] * dt; e[4] -= dt; e[4] <= 0f || e[1] < 0f }
    }

    override fun paint(p: Pixels) {
        for (i in fire.indices) p.px[i] = pal[fire[i]] or Pixels.OPAQUE
        for (e in embers) p.set(e[0].toInt(), e[1].toInt(), if (e[4] > 0.6f) 0xFFDC64 else 0xFF8C28)
    }
}

// ---- 10. Chip Lanes (a lane for low, middle and high notes and the drums) ------------------------------------------------

class ChipLanesViz : Visualizer() {
    override val id = "lanes"
    override val edge = 0x0E0E18
    private class Note(var x0: Float, var x1: Float, val y: Int, var on: Boolean)
    private val names = listOf("P1", "P2", "TRI", "NOI")
    private val colours = intArrayOf(0xFF5A5A, 0xFFAA3C, 0x5AAAFF, 0xC8C8D2)
    private val ranges = listOf(18 until 28, 9 until 18, 0 until 9)
    private val lanes = List(4) { mutableListOf<Note>() }
    private val held = IntArray(3) { -1 }
    private val energy = FloatArray(4)
    private val last = FloatArray(SoundFrame.BANDS)
    private val play = 150f
    private var gridPhase = 0f
    private var tempo = 120f
    private val speed = 46f

    override fun step(s: SoundFrame, dt: Float) {
        tempo = s.tempo
        for (lane in lanes) { for (n in lane) { n.x0 -= speed * dt; if (!n.on) n.x1 -= speed * dt }; lane.removeAll { it.x1 < 0f } }
        gridPhase = (gridPhase + speed * dt) % (speed * 60f / tempo)
        for (l in 0 until 3) {
            val range = ranges[l]
            val top = range.maxByOrNull { s.bands[it] } ?: range.first
            val v = s.bands[top]
            energy[l] = v
            val pitch = top - range.first
            val current = lanes[l].lastOrNull()?.takeIf { it.on }
            if (v > 0.42f && s.playing) {
                if (current == null || held[l] != pitch) {
                    current?.on = false
                    lanes[l] += Note(play, play, pitch, true); held[l] = pitch
                }
            } else { current?.on = false; held[l] = -1 }
        }
        // The drums: sudden rises of the highest bands.
        var flux = 0f
        for (b in 22 until SoundFrame.BANDS) flux += max(0f, s.bands[b] - last[b])
        energy[3] = (flux * 2f).coerceIn(0f, 1f)
        if (flux > 0.35f && s.playing) lanes[3] += Note(play, play + 2f, (flux * 10).toInt() % 5, false)
        System.arraycopy(s.bands, 0, last, 0, SoundFrame.BANDS)
        for (lane in lanes) for (n in lane) if (n.on) n.x1 = play
    }

    override fun paint(p: Pixels) {
        p.clear(0x0E0E18)
        p.text(4, 3, "CHANNELS", 0xB4B4C8)
        p.text(p.w - 30, 3, "BPM " + tempo.roundToInt().coerceIn(0, 999), 0xB4B4C8)
        val lh = (p.h - 16) / 4; val y0 = 11
        for (l in 0 until 4) {
            val top = y0 + l * lh
            p.rect(0, top, p.w - 1, top + lh - 2, 0x161624)
            var gx = play - gridPhase
            while (gx > 22) { p.rect(gx.toInt(), top, gx.toInt(), top + lh - 2, 0x1E1E30); gx -= speed * 60f / tempo }
            for (n in lanes[l]) {
                val y = if (l == 3) top + lh / 2 - 6 + n.y * 3 else top + lh - 7 - (n.y * (lh - 10) / 9)
                val a = max(22, n.x0.toInt()); val b = max(a, n.x1.toInt())
                if (b < 22) continue
                val hot = n.on
                val c = if (hot) mix(colours[l], 0xFFFFFF, 0.55f) else colours[l]
                p.rect(a, y, max(a, b - 1), y + 2, c)
                if (hot) p.frame(a - 1, y - 1, b, y + 3, 0xFFFFFF)
            }
            p.rect(0, top, 20, top + lh - 2, 0x161624)
            p.text(3, top + 2, names[l], colours[l])
            p.rect(3, top + lh - 7, 3 + (energy[l] * 15).toInt(), top + lh - 5, colours[l])
        }
        p.rect(play.toInt(), y0, play.toInt(), p.h - 6, 0xFFFFFF)
        p.rect(play.toInt() - 2, y0 - 3, play.toInt() + 2, y0 - 3, 0xFFFFFF); p.rect(play.toInt() - 1, y0 - 2, play.toInt() + 1, y0 - 2, 0xFFFFFF)
    }
}

// ---- 11. Cover Mosaic (the game's own cover in big tiles) -----------------------------------------------------------------

class CoverMosaicViz : Visualizer() {
    override val id = "mosaic"
    override val vector = true
    @Volatile private var tiles: IntArray? = null
    @Volatile private var cols = 21
    @Volatile private var rows = 30
    private val rings = mutableListOf<FloatArray>()      // radius in tiles, strength
    private var bass = 0f

    override fun album(context: Context, a: Soundtrack) {
        val bmp = SoundtrackArt.bitmap(context, a, 256) ?: return
        val r = 30
        val c = (r * bmp.width / bmp.height.toFloat()).roundToInt().coerceIn(8, 40)
        val out = IntArray(c * r)
        for (y in 0 until r) for (x in 0 until c) {
            var rs = 0L; var gs = 0L; var bs = 0L; var n = 0
            val xa = x * bmp.width / c; val xb = max(xa + 1, (x + 1) * bmp.width / c)
            val ya = y * bmp.height / r; val yb = max(ya + 1, (y + 1) * bmp.height / r)
            var yy = ya
            while (yy < yb) { var xx = xa; while (xx < xb) { val v = bmp.getPixel(xx, yy); rs += v shr 16 and 255; gs += v shr 8 and 255; bs += v and 255; n++; xx += 2 }; yy += 2 }
            out[y * c + x] = if (n == 0) 0x202020 else ((rs / n).toInt() shl 16) or ((gs / n).toInt() shl 8) or (bs / n).toInt()
        }
        cols = c; rows = r; tiles = out
    }

    override fun step(s: SoundFrame, dt: Float) {
        bass += (s.bass - bass) * min(1f, dt * 8f)
        if (s.beat) rings += floatArrayOf(0f, 0.6f + s.level * 0.6f)
        rings.removeAll { r -> r[0] += dt * 14f; r[1] -= dt * 0.5f; r[0] > 40f || r[1] <= 0f }
    }

    override fun DrawScope.draw(s: SoundFrame) {
        drawRect(Color(0xFF101016.toInt()))
        val t = tiles
        val c = cols; val r = rows
        val tile = min(size.width / c, size.height / r)
        val ox = (size.width - tile * c) / 2f; val oy = (size.height - tile * r) / 2f
        for (y in 0 until r) for (x in 0 until c) {
            val base = t?.get(y * c + x) ?: if ((x + y) % 2 == 0) 0x2A2A3A else 0x22222E
            val d = hypot(x - c / 2f + 0.5f, y - r / 2f + 0.5f)
            var boost = 0f
            for (ring in rings) boost += exp(-((d - ring[0]) / 1.4f).let { it * it }) * ring[1]
            boost += bass * 0.15f * exp(-d / 6f)
            boost = boost.coerceIn(0f, 1f)
            val col = mix(base, 0xFFFFFF, min(0.3f, boost * 0.35f))
            val gap = tile * (0.16f - 0.12f * boost)
            drawRoundRect(Color(Pixels.OPAQUE or col), Offset(ox + x * tile + gap / 2, oy + y * tile + gap / 2), Size(tile - gap, tile - gap), CornerRadius(tile * 0.18f))
        }
    }
}

// ---- 12. Green Screen (a grey handheld up close: a four-shade screen that is slow to clear, keys that press on the beat) --

class GreenScreenViz : Visualizer() {
    override val id = "pocket"
    override val most = 30
    override val w = 32
    override val h = 32
    override val edge = 0xB8B4AE
    private val n = 7; private val rows = 14
    private val v = FloatArray(n)
    private val peak = FloatArray(n)
    /** How dark every place on the screen still is: a slow screen takes a moment to forget. */
    private val ink = FloatArray(n * rows)
    private var a = 0f; private var b = 0f; private var cross = 0f; private var way = 0
    private var high = 0f; private var lamp = 0f

    override fun step(s: SoundFrame, dt: Float) {
        s.bandsOf(n, v)
        for (i in 0 until n) {
            peak[i] = if (v[i] > peak[i]) v[i] else max(0f, peak[i] - dt * 0.45f)
            val lit = v[i] * (rows - 1) * 1.05f
            for (k in 0 until rows) {
                val on = (lit - k).coerceIn(0f, 1f)
                val at = i * rows + k
                ink[at] = if (on > ink[at]) on else max(on, ink[at] - dt * 4.2f)
            }
        }
        if (s.beat) { a = 1f; way = (way + 1) % 4; cross = 1f }
        if (s.treble > high * 1.35f && s.treble > 0.25f && b < 0.2f) b = 1f
        high += (s.treble - high) * min(1f, dt * 4f)
        a = max(0f, a - dt * 5f); b = max(0f, b - dt * 6f); cross = max(0f, cross - dt * 4f)
        lamp += ((if (s.playing) 0.45f + s.pulse * 0.55f else 0.15f) - lamp) * min(1f, dt * 12f)
    }

    override fun paint(p: Pixels) {
        // The shell: grey, a little darker towards the bottom, the shades mixed as in the app's icon.
        for (y in 0 until 32) {
            val f = y / 31f * 5f
            for (x in 0 until 32) {
                val k = min(5, f.toInt() + if (f % 1f > (if ((x + y) % 2 == 1) 0.75f else 0.35f)) 1 else 0)
                p.set(x, y, mix(0xD6D2CA, 0xB0ACA8, k / 5f))
            }
        }
        p.rect(6, 5, 25, 20, 0x56586C); p.rect(5, 6, 26, 19, 0x56586C)
        p.rect(6, 6, 25, 19, 0x9BBC0F)
        for (i in 0 until n) for (k in 0 until rows) {
            val on = ink[i * rows + k]
            if (on < 0.12f) continue
            val c = if (on > 0.66f) (if (k % 2 == 0) 0x0F380F else 0x2B5212) else if (on > 0.36f) 0x306230 else 0x7A9A10
            p.rect(6 + i * 3, 19 - k, 7 + i * 3, 19 - k, c)
        }
        for (i in 0 until n) { val k = (peak[i] * (rows - 1)).roundToInt(); if (k > 0 && ink[i * rows + k] < 0.3f) p.rect(6 + i * 3, 19 - k, 7 + i * 3, 19 - k, 0x306230) }
        p.set(3, 9, mix(0x4A1420, 0xFF3448, lamp))
        // The keys.
        val dark = 0x2C2A36
        p.rect(10, 23, 11, 28, dark); p.rect(8, 25, 13, 26, dark); p.rect(10, 23, 11, 23, 0x545262)
        if (cross > 0.35f) when (way) { 0 -> p.rect(10, 23, 11, 24, 0x14131A); 1 -> p.rect(12, 25, 13, 26, 0x14131A); 2 -> p.rect(10, 27, 11, 28, 0x14131A); else -> p.rect(8, 25, 9, 26, 0x14131A) }
        key(p, 22, 22, a); key(p, 18, 25, b)
    }
    private fun key(p: Pixels, x: Int, y: Int, down: Float) {
        p.rect(x, y, x + 2, y + 2, mix(0x9E2058, 0x5E0F33, if (down > 0.3f) 1f else 0f))
        if (down <= 0.3f) p.set(x, y, 0xDE78A4)
    }
}
