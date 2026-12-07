package dev.zgw.hmi

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.graphics.Shader
import android.graphics.Typeface
import android.view.View

/** Drive-mode colours, shared with the instrument cluster. */
object ModeColor {
    val eco = Color.parseColor("#2FBF71")
    val comfort = Pal.safety
    val sport = Color.parseColor("#F05A28")
    fun of(mode: Int) = when (mode) { 0 -> eco; 2 -> sport; else -> comfort }
}

val MODE_NAMES = listOf("Eco", "Comfort", "Sport")

/**
 * Top view of the car (own line drawing) with the four tyre pressures.
 * A tyre below 1.9 bar is drawn amber - the same threshold as zgw-cluster.
 */
class CarTopView(ctx: Context) : View(ctx) {
    var tpms: DoubleArray? = null
        set(v) { field = v; invalidate() }
    var accent = Pal.safety
        set(v) { field = v; invalidate() }
    /** Small widget version: no glow, smaller numbers, no unit caption. */
    var compact = false
    private val p = Paint(Paint.ANTI_ALIAS_FLAG)
    private val t = Paint(Paint.ANTI_ALIAS_FLAG)
    private val r = RectF()
    private val path = Path()

    override fun onDraw(c: Canvas) {
        val h = height.toFloat()
        val big = context.dp(if (compact) 14f else 22f)
        val gap = context.dp(if (compact) 7f else 14f)
        val bw = h * 0.36f              // body width
        val cx = width / 2f
        val top = h * 0.04f
        val bot = h * 0.96f
        // glow under the car in the drive-mode colour
        p.style = Paint.Style.FILL
        p.shader = LinearGradient(cx, top, cx, bot, Color.TRANSPARENT,
            Color.argb(40, Color.red(accent), Color.green(accent), Color.blue(accent)), Shader.TileMode.CLAMP)
        r.set(cx - bw * 0.9f, top, cx + bw * 0.9f, bot)
        if (!compact) c.drawOval(r, p)
        p.shader = null

        // body
        p.style = Paint.Style.STROKE
        p.strokeWidth = context.dp(2f)
        p.color = Color.parseColor("#3A4658")
        r.set(cx - bw / 2, top, cx + bw / 2, bot)
        c.drawRoundRect(r, bw * 0.42f, bw * 0.42f, p)
        // windscreen and rear window
        path.reset()
        path.moveTo(cx - bw * 0.38f, top + h * 0.28f)
        path.quadTo(cx, top + h * 0.22f, cx + bw * 0.38f, top + h * 0.28f)
        path.moveTo(cx - bw * 0.36f, bot - h * 0.22f)
        path.quadTo(cx, bot - h * 0.17f, cx + bw * 0.36f, bot - h * 0.22f)
        c.drawPath(path, p)
        // roof line in the accent colour
        p.color = accent
        p.strokeWidth = context.dp(2.5f)
        c.drawLine(cx, top + h * 0.33f, cx, bot - h * 0.28f, p)

        // tyres + pressures
        val tw = bw * 0.16f
        val th = h * 0.15f
        val ys = floatArrayOf(top + h * 0.17f, bot - h * 0.17f - th)
        t.textSize = context.dp(22f)
        t.typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        for (i in 0 until 4) {
            val left = i % 2 == 0
            val y = ys[i / 2]
            val x = if (left) cx - bw / 2 - tw * 0.55f else cx + bw / 2 - tw * 0.45f
            val bar = tpms?.get(i)
            val low = bar != null && bar < 1.9
            p.style = Paint.Style.FILL
            p.color = when { bar == null -> Pal.faint; low -> Pal.warning; else -> Color.parseColor("#2A3A52") }
            r.set(x, y, x + tw, y + th)
            c.drawRoundRect(r, tw / 2, tw / 2, p)

            val label = bar?.let { "%.1f".format(it) } ?: "--"
            t.color = if (low) Pal.warning else Pal.text
            t.textSize = big
            t.textAlign = if (left) Paint.Align.RIGHT else Paint.Align.LEFT
            val tx = if (left) x - gap else x + tw + gap
            c.drawText(label, tx, y + th / 2 + big * 0.2f, t)
            if (compact) continue
            t.color = Pal.muted
            t.textSize = context.dp(11f)
            c.drawText("bar", tx, y + th / 2 + context.dp(20f), t)
        }
    }
}

/** Large selectable drive-mode tile. */
class ModeCard(ctx: Context, val mode: Int, desc: String) : android.widget.LinearLayout(ctx) {
    private val color = ModeColor.of(mode)
    private val title = ctx.label(MODE_NAMES[mode], 26f, bold = true)
    private val badge = ctx.label("", 11f, color, bold = true).apply { letterSpacing = 0.14f }
    var active = false
        set(v) { field = v; restyle() }
    var pending = false
        set(v) { field = v; restyle() }

    init {
        orientation = VERTICAL
        setPadding(ctx.dpi(20), ctx.dpi(18), ctx.dpi(20), ctx.dpi(18))
        isClickable = true
        addView(badge)
        addView(title, LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT).apply { topMargin = ctx.dpi(6) })
        addView(ctx.label(desc, 13f, Pal.muted), LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT).apply {
            topMargin = ctx.dpi(6)
        })
        restyle()
    }

    private fun restyle() {
        background = rounded(if (active) Color.argb(36, Color.red(color), Color.green(color), Color.blue(color)) else Pal.card,
            context.dp(18f), context.dpi(if (active) 2 else 1), if (active || pending) color else Pal.cardEdge)
        title.setTextColor(if (active) color else Pal.text)
        badge.text = when { active -> "ACTIVE"; pending -> "ASKING VCU…"; else -> " " }
    }
}

/**
 * The path of a drive-mode request: Android -> bridge -> gateway -> VCU.
 * After each request the stages light up green up to where it got, and the
 * stage that refused it turns red.
 */
class RequestPathView(ctx: Context) : View(ctx) {
    private val stages = listOf(
        "Android" to "this app asks",
        "zgw-hmi-bridge" to "range · rate limit",
        "zgw-gateway" to "request route · 4/s",
        "VCU" to "READY · battery · ABS",
    )
    private var reached = -1     // last stage that passed
    private var refusedAt = -1   // stage that refused, or -1
    private var until = 0L
    private val p = Paint(Paint.ANTI_ALIAS_FLAG)
    private val t = Paint(Paint.ANTI_ALIAS_FLAG)
    private val r = RectF()

    fun show(reached: Int, refusedAt: Int) {
        this.reached = reached
        this.refusedAt = refusedAt
        until = System.currentTimeMillis() + 4000
        invalidate()
        postDelayed({ invalidate() }, 4100)
    }

    override fun onMeasure(wSpec: Int, hSpec: Int) =
        setMeasuredDimension(MeasureSpec.getSize(wSpec), context.dpi(78))

    override fun onDraw(c: Canvas) {
        val live = System.currentTimeMillis() < until
        val gap = context.dp(28f)
        val bw = (width - gap * 3) / 4f
        val bh = context.dp(62f)
        val y = context.dp(8f)
        for ((i, st) in stages.withIndex()) {
            val x = i * (bw + gap)
            val col = when {
                !live -> Pal.cardEdge
                i == refusedAt -> Pal.critical
                i <= reached -> Pal.good
                else -> Pal.cardEdge
            }
            p.style = Paint.Style.FILL
            p.color = Pal.bg
            r.set(x, y, x + bw, y + bh)
            c.drawRoundRect(r, context.dp(12f), context.dp(12f), p)
            p.style = Paint.Style.STROKE
            p.strokeWidth = context.dp(1.6f)
            p.color = col
            c.drawRoundRect(r, context.dp(12f), context.dp(12f), p)
            t.color = Pal.text
            t.textSize = context.dp(14f)
            t.typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            c.drawText(st.first, x + context.dp(12f), y + context.dp(26f), t)
            t.color = Pal.muted
            t.textSize = context.dp(11.5f)
            t.typeface = Typeface.DEFAULT
            c.drawText(st.second, x + context.dp(12f), y + context.dp(46f), t)
            if (i < 3) {
                p.color = if (live && i < reached) Pal.good else Pal.faint
                p.strokeWidth = context.dp(2.5f)
                val ay = y + bh / 2
                val ax = x + bw + context.dp(6f)
                c.drawLine(ax, ay, ax + gap - context.dp(12f), ay, p)
                c.drawLine(ax + gap - context.dp(18f), ay - context.dp(5f), ax + gap - context.dp(12f), ay, p)
                c.drawLine(ax + gap - context.dp(18f), ay + context.dp(5f), ax + gap - context.dp(12f), ay, p)
            }
        }
    }
}

/** Generated cover art for the demo library: two-colour gradient + initials. */
class CoverView(ctx: Context) : View(ctx) {
    var colors = intArrayOf(Pal.safety, Pal.comfort)
        set(v) { field = v; invalidate() }
    var initials = ""
        set(v) { field = v; invalidate() }
    private val p = Paint(Paint.ANTI_ALIAS_FLAG)
    private val r = RectF()

    override fun onDraw(c: Canvas) {
        val w = width.toFloat()
        val h = height.toFloat()
        p.shader = LinearGradient(0f, 0f, w, h, colors[0], colors[1], Shader.TileMode.CLAMP)
        r.set(0f, 0f, w, h)
        c.drawRoundRect(r, context.dp(16f), context.dp(16f), p)
        p.shader = null
        p.style = Paint.Style.STROKE
        p.strokeWidth = context.dp(1.5f)
        p.color = Color.argb(60, 255, 255, 255)
        for (k in 1..4) c.drawCircle(w * 0.78f, h * 0.22f, k * w * 0.12f, p)
        p.style = Paint.Style.FILL
        p.color = Color.WHITE
        p.textSize = h * 0.26f
        p.typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        c.drawText(initials, w * 0.1f, h * 0.88f, p)
    }
}

/** Thin progress line for the media player. */
class ProgressLine(ctx: Context, private val accent: Int) : View(ctx) {
    var fraction = 0f
        set(v) { field = v.coerceIn(0f, 1f); invalidate() }
    private val p = Paint(Paint.ANTI_ALIAS_FLAG)
    private val r = RectF()

    override fun onMeasure(wSpec: Int, hSpec: Int) =
        setMeasuredDimension(MeasureSpec.getSize(wSpec), context.dpi(14))

    override fun onDraw(c: Canvas) {
        val h = context.dp(4f)
        val y = (height - h) / 2
        p.color = Pal.faint
        r.set(0f, y, width.toFloat(), y + h)
        c.drawRoundRect(r, h, h, p)
        p.color = accent
        r.set(0f, y, width * fraction, y + h)
        c.drawRoundRect(r, h, h, p)
        c.drawCircle(width * fraction, height / 2f, context.dp(6f), p)
    }
}
