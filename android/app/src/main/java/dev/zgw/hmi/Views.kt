package dev.zgw.hmi

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.RectF
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.widget.LinearLayout
import android.widget.TextView

/** Palette: dark surfaces, one hue per domain, reserved status colours. */
object Pal {
    val bg = Color.parseColor("#0D1117")
    val card = Color.parseColor("#161B24")
    val cardEdge = Color.parseColor("#232A36")
    val text = Color.parseColor("#E6EAF0")
    val muted = Color.parseColor("#8B95A5")
    val faint = Color.parseColor("#2C3442")
    val safety = Color.parseColor("#338CED")  // QNX / vehicle side
    val comfort = Color.parseColor("#E76624") // comfort functions
    val good = Color.parseColor("#0AAC23")
    val warning = Color.parseColor("#FBB315")
    val critical = Color.parseColor("#DC3C3D")
}

fun Context.dp(v: Float) = v * resources.displayMetrics.density
fun Context.dpi(v: Int) = (v * resources.displayMetrics.density).toInt()

fun rounded(color: Int, radius: Float, stroke: Int = 0, strokeColor: Int = 0) =
    GradientDrawable().apply {
        setColor(color)
        cornerRadius = radius
        if (stroke > 0) setStroke(stroke, strokeColor)
    }

fun Context.label(text: String, sizeSp: Float = 14f, color: Int = Pal.text, bold: Boolean = false) =
    TextView(this).apply {
        this.text = text
        textSize = sizeSp
        setTextColor(color)
        if (bold) typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
    }

/** Card with a small uppercase caption. */
fun Context.card(caption: String): LinearLayout = LinearLayout(this).apply {
    orientation = LinearLayout.VERTICAL
    background = rounded(Pal.card, dp(14f), dpi(1), Pal.cardEdge)
    setPadding(dpi(18), dpi(14), dpi(18), dpi(16))
    addView(label(caption.uppercase(), 12f, Pal.muted, bold = true).apply { letterSpacing = 0.12f })
}

/** Pill button; `on` state is drawn filled with the accent colour. */
class Chip(ctx: Context, text: String, private val accent: Int = Pal.safety) : TextView(ctx) {
    var on = false
        set(v) { field = v; restyle() }

    init {
        this.text = text
        textSize = 13.5f
        isSingleLine = true
        ellipsize = android.text.TextUtils.TruncateAt.END
        gravity = Gravity.CENTER
        minHeight = ctx.dpi(44) // comfortable touch target in a car
        setPadding(ctx.dpi(10), ctx.dpi(8), ctx.dpi(10), ctx.dpi(8))
        isClickable = true
        restyle()
    }

    private fun restyle() {
        background = rounded(if (on) accent else Pal.bg, context.dp(22f), context.dpi(1),
                             if (on) accent else Pal.faint)
        setTextColor(if (on) Color.WHITE else Pal.text)
    }
}

/**
 * Cabin temperature dial: the arc spans 16-30 C, the filled part shows the
 * measured cabin temperature, the tick shows the requested target.
 */
class CabinDial(ctx: Context) : View(ctx) {
    var cabin: Double? = null
    var target: Double? = null
    private val arc = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE; strokeCap = Paint.Cap.ROUND
    }
    private val txt = Paint(Paint.ANTI_ALIAS_FLAG).apply { textAlign = Paint.Align.CENTER }
    private val box = RectF()

    override fun onDraw(c: Canvas) {
        val w = width.toFloat()
        val h = height.toFloat()
        val r = minOf(w / 2f, h / 1.5f) - context.dp(12f)
        val cx = w / 2f
        val cy = context.dp(12f) + r
        box.set(cx - r, cy - r, cx + r, cy + r)
        val sweep = 240f
        val start = 150f
        arc.strokeWidth = context.dp(10f)
        arc.color = Pal.faint
        c.drawArc(box, start, sweep, false, arc)

        fun frac(t: Double) = ((t - 16.0) / 14.0).coerceIn(0.0, 1.0).toFloat()
        cabin?.let {
            arc.color = if (target != null && it > target!! + 0.5) Pal.comfort else Pal.safety
            c.drawArc(box, start, sweep * frac(it), false, arc)
        }
        target?.let {
            val a = Math.toRadians((start + sweep * frac(it)).toDouble())
            arc.color = Pal.text
            arc.strokeWidth = context.dp(3f)
            val r1 = r - context.dp(14f)
            val r2 = r + context.dp(10f)
            c.drawLine(cx + (r1 * Math.cos(a)).toFloat(), cy + (r1 * Math.sin(a)).toFloat(),
                       cx + (r2 * Math.cos(a)).toFloat(), cy + (r2 * Math.sin(a)).toFloat(), arc)
        }
        txt.color = Pal.text
        txt.textSize = context.dp(40f)
        c.drawText(cabin?.let { "%.1f°".format(it) } ?: "--", cx, cy + context.dp(10f), txt)
        txt.color = Pal.muted
        txt.textSize = context.dp(13f)
        c.drawText(if (cabin == null) "no data from HVAC ECU" else "cabin now", cx,
                   cy + context.dp(34f), txt)
    }
}

/** Tap-or-drag level bar (fan 0-7, volume 0-40). Calls onPick when released. */
class LevelBar(ctx: Context, private val max: Int, private val accent: Int,
               private val segments: Boolean) : View(ctx) {
    var value = 0
        set(v) { if (!dragging) { field = v; invalidate() } }
    var onPick: ((Int) -> Unit)? = null
    private var dragging = false
    private var dragValue = 0
    private val p = Paint(Paint.ANTI_ALIAS_FLAG)
    private val r = RectF()

    override fun onMeasure(wSpec: Int, hSpec: Int) {
        setMeasuredDimension(MeasureSpec.getSize(wSpec), context.dpi(40))
    }

    override fun onDraw(c: Canvas) {
        val v = if (dragging) dragValue else value
        val h = context.dp(14f)
        val top = (height - h) / 2f
        if (segments) {
            val gap = context.dp(4f)
            val sw = (width - gap * (max - 1)) / max
            for (i in 0 until max) {
                p.color = if (i < v) accent else Pal.faint
                r.set(i * (sw + gap), top, i * (sw + gap) + sw, top + h)
                c.drawRoundRect(r, context.dp(4f), context.dp(4f), p)
            }
        } else {
            p.color = Pal.faint
            r.set(0f, top, width.toFloat(), top + h)
            c.drawRoundRect(r, h / 2, h / 2, p)
            p.color = accent
            r.set(0f, top, maxOf(h, width * v / max.toFloat()), top + h)
            c.drawRoundRect(r, h / 2, h / 2, p)
        }
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(e: MotionEvent): Boolean {
        val v = (e.x / width * max + if (segments) 1f else 0.5f).toInt().coerceIn(0, max)
        when (e.action) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_MOVE -> {
                dragging = true; dragValue = v
                parent.requestDisallowInterceptTouchEvent(true)
            }
            MotionEvent.ACTION_UP -> {
                dragging = false; value = v; onPick?.invoke(v) // one command per gesture
            }
            MotionEvent.ACTION_CANCEL -> dragging = false
        }
        invalidate()
        return true
    }
}

/**
 * The trust boundary, drawn as three layers.  Every reply from the bridge
 * flashes the arrow green (accepted) or the barrier red (denied).
 */
class BoundaryView(ctx: Context) : View(ctx) {
    private var flashColor = 0
    private var flashUntil = 0L
    private var flashText = ""
    var connected = false
        set(v) { field = v; invalidate() }
    var permissive = false
    private val p = Paint(Paint.ANTI_ALIAS_FLAG)
    private val t = Paint(Paint.ANTI_ALIAS_FLAG)
    private val r = RectF()

    fun flash(accepted: Boolean, text: String) {
        flashColor = if (accepted) Pal.good else Pal.critical
        flashText = text
        flashUntil = System.currentTimeMillis() + 1500
        invalidate()
        postDelayed({ invalidate() }, 1600)
    }

    override fun onMeasure(wSpec: Int, hSpec: Int) {
        setMeasuredDimension(MeasureSpec.getSize(wSpec), context.dpi(200))
    }

    override fun onDraw(c: Canvas) {
        val w = width.toFloat()
        val bh = context.dp(46f)
        val gap = context.dp(30f)
        val rad = context.dp(10f)
        val now = System.currentTimeMillis()
        val flashing = now < flashUntil

        fun layer(y: Float, title: String, sub: String, color: Int) {
            p.style = Paint.Style.FILL
            p.color = Pal.bg
            r.set(0f, y, w, y + bh)
            c.drawRoundRect(r, rad, rad, p)
            p.style = Paint.Style.STROKE
            p.strokeWidth = context.dp(1.5f)
            p.color = color
            c.drawRoundRect(r, rad, rad, p)
            t.color = Pal.text
            t.textSize = context.dp(14f)
            t.typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            c.drawText(title, context.dp(14f), y + context.dp(20f), t)
            t.color = Pal.muted
            t.textSize = context.dp(11.5f)
            t.typeface = Typeface.DEFAULT
            c.drawText(sub, context.dp(14f), y + context.dp(37f), t)
        }

        fun arrow(y: Float, color: Int) {
            p.style = Paint.Style.STROKE
            p.strokeWidth = context.dp(3f)
            p.color = color
            val x = w * 0.3f
            c.drawLine(x, y + context.dp(5f), x, y + gap - context.dp(5f), p)
            c.drawLine(x - context.dp(6f), y + gap - context.dp(12f), x, y + gap - context.dp(5f), p)
            c.drawLine(x + context.dp(6f), y + gap - context.dp(12f), x, y + gap - context.dp(5f), p)
        }

        var y = 0f
        layer(y, "Android head unit", "this app · untrusted domain", Pal.comfort)
        y += bh
        arrow(y, if (flashing && flashColor == Pal.good) Pal.good else if (connected) Pal.muted else Pal.faint)
        y += gap
        layer(y, "zgw-hmi-bridge  ·  QNX 8.0",
              if (permissive) "allowlist OFF (demo) · gateway firewall still active"
              else "allowlist · range checks · rate limit · IDS", Pal.safety)
        y += bh
        arrow(y, if (flashing && flashColor == Pal.good) Pal.good else Pal.faint)
        y += gap
        layer(y, "Comfort CAN bus", "HVAC + audio ECUs  ·  brakes are unreachable", Pal.safety)

        if (flashing) { // verdict badge on the bridge layer
            val by = bh + gap
            t.textSize = context.dp(13f)
            t.typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            val tw = t.measureText(flashText) + context.dp(20f)
            r.set(w - tw - context.dp(8f), by + context.dp(9f), w - context.dp(8f), by + bh - context.dp(9f))
            p.style = Paint.Style.FILL
            p.color = flashColor
            c.drawRoundRect(r, context.dp(14f), context.dp(14f), p)
            t.color = Color.WHITE
            c.drawText(flashText, r.left + context.dp(10f), r.bottom - context.dp(8f), t)
        }
    }
}
