package dev.zgw.hmi

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RadialGradient
import android.graphics.RectF
import android.graphics.Shader
import android.graphics.Typeface
import android.view.View

/**
 * The home-screen hero: side view of a generic electric crossover on a night
 * stage.  Own vector drawing (no OEM artwork) on a 100 x 48 unit grid, to real
 * proportions: 4.6 m long, 1.6 m high, 2.8 m wheelbase, 19-inch wheels.
 *
 * The light blade along the sill and the glow on the floor take the drive-mode
 * colour; the pressures of the two visible wheels sit under them.
 */
class HeroCarView(ctx: Context) : View(ctx) {
    var accent = Pal.safety
        set(v) { if (field != v) { field = v; invalidate() } }
    var tpms: DoubleArray? = null
        set(v) { field = v; invalidate() }

    private val p = Paint(Paint.ANTI_ALIAS_FLAG)
    private val t = Paint(Paint.ANTI_ALIAS_FLAG).apply { textAlign = Paint.Align.CENTER }
    private val body = Path()
    private val glass = Path()
    private val path = Path()
    private val r = RectF()

    private val wheelX = floatArrayOf(21f, 79f)
    private val wheelY = 30.5f
    private val tyreR = 7.5f
    private val ground = wheelY + tyreR

    init {
        val arch = 8.7f
        body.moveTo(3.6f, 33.5f)
        body.cubicTo(2.4f, 32.5f, 2.2f, 28f, 2.8f, 25.5f)      // bumper face
        body.cubicTo(3.1f, 23.6f, 4.2f, 22.2f, 6f, 21.4f)      // nose
        body.cubicTo(12f, 19.3f, 22f, 17.9f, 30f, 17.2f)       // bonnet
        body.cubicTo(35f, 13.4f, 40.5f, 8.3f, 46.5f, 6.6f)     // A-pillar
        body.cubicTo(52f, 5.1f, 61f, 4.8f, 68f, 6.2f)          // roof
        body.cubicTo(75f, 7.6f, 81.5f, 10.2f, 86.5f, 12.8f)    // fastback
        body.lineTo(92.8f, 14.4f)                              // tail lip
        body.cubicTo(96.2f, 15.4f, 97.5f, 19f, 97.5f, 23f)     // tail
        body.cubicTo(97.6f, 27f, 97.2f, 31f, 96.2f, 33.5f)     // rear bumper
        for (i in 1 downTo 0) {                                // wheel arches, rear first
            r.set(wheelX[i] - arch, wheelY - arch, wheelX[i] + arch, wheelY + arch)
            body.arcTo(r, 20.2f, -220.4f)
        }
        body.close()

        glass.moveTo(34f, 17.1f)
        glass.cubicTo(38f, 13.6f, 42.5f, 9.6f, 47.5f, 8.2f)
        glass.cubicTo(53f, 6.8f, 61f, 6.6f, 67.5f, 7.7f)
        glass.cubicTo(73.5f, 8.8f, 78.5f, 11f, 82.5f, 13.6f)
        glass.close()
    }

    private fun alpha(color: Int, a: Int) = Color.argb(a, Color.red(color), Color.green(color), Color.blue(color))

    private fun poly(vararg xy: Float): Path {
        path.reset()
        path.moveTo(xy[0], xy[1])
        var i = 2
        while (i < xy.size) { path.lineTo(xy[i], xy[i + 1]); i += 2 }
        path.close()
        return path
    }

    override fun onDraw(c: Canvas) {
        val w = width.toFloat()
        val h = height.toFloat()
        val u = minOf(w / 124f, h / 50f)
        val ox = (w - 100 * u) / 2
        val oy = (h - 48 * u) / 2
        val gy = oy + ground * u
        val cx = w / 2

        // ---- stage: glow behind the car, horizon, light pool on the floor
        p.style = Paint.Style.FILL
        val gr = minOf(w * 0.5f, 64 * u)
        c.save()
        c.scale(1f, h * 0.5f / gr, cx, h * 0.5f)
        p.shader = RadialGradient(cx, h * 0.5f, gr, alpha(accent, 50), Color.TRANSPARENT, Shader.TileMode.CLAMP)
        c.drawCircle(cx, h * 0.5f, gr, p)
        c.restore()
        p.shader = LinearGradient(0f, 0f, w, 0f, intArrayOf(Color.TRANSPARENT, alpha(Pal.text, 40), Color.TRANSPARENT),
            null, Shader.TileMode.CLAMP)
        c.drawRect(0f, gy - 6 * u, w, gy - 6 * u + context.dp(1f), p)
        c.save()
        c.scale(1f, 0.085f, cx, gy)
        p.shader = RadialGradient(cx, gy, 60 * u, alpha(accent, 120), Color.TRANSPARENT, Shader.TileMode.CLAMP)
        c.drawCircle(cx, gy, 60 * u, p)
        p.shader = RadialGradient(cx, gy, 50 * u, intArrayOf(Color.argb(235, 0, 0, 0), Color.argb(205, 0, 0, 0), Color.TRANSPARENT),
            floatArrayOf(0f, 0.8f, 1f), Shader.TileMode.CLAMP)
        c.drawCircle(cx, gy, 50 * u, p)
        c.restore()
        p.shader = null

        c.save()
        c.translate(ox, oy)
        c.scale(u, u)

        // ---- behind the body: wheel wells, floor, light glow
        p.color = Color.parseColor("#040507")
        for (x in wheelX) c.drawCircle(x, wheelY, 8.6f, p)
        c.drawRect(22f, 32.6f, 78f, 34.4f, p)
        p.shader = RadialGradient(3.8f, 23.4f, 3.2f, Color.argb(70, 255, 255, 255), Color.TRANSPARENT, Shader.TileMode.CLAMP)
        c.drawCircle(3.8f, 23.4f, 3.2f, p)
        p.shader = RadialGradient(97f, 17.6f, 2.6f, Color.argb(90, 255, 40, 60), Color.TRANSPARENT, Shader.TileMode.CLAMP)
        c.drawCircle(97f, 17.6f, 2.6f, p)
        p.shader = null

        // ---- body, shaded inside its own outline
        c.save()
        c.clipPath(body)
        p.shader = LinearGradient(0f, 4f, 0f, 34f,
            intArrayOf(Color.parseColor("#F7F9FC"), Color.parseColor("#DDE3EB"), Color.parseColor("#C2CAD6"),
                Color.parseColor("#8F9AAB"), Color.parseColor("#5A6577")),
            floatArrayOf(0f, 0.33f, 0.53f, 0.77f, 1f), Shader.TileMode.CLAMP)
        c.drawRect(0f, 0f, 100f, 40f, p)
        p.shader = null
        // soft shadow under the shoulder, then the shoulder highlight
        p.style = Paint.Style.STROKE
        p.strokeCap = Paint.Cap.ROUND
        p.color = Color.argb(30, 0, 0, 0)
        p.strokeWidth = 1.8f
        path.reset(); path.moveTo(6f, 22.9f); path.quadTo(45f, 19.6f, 96f, 17f)
        c.drawPath(path, p)
        p.color = Color.argb(215, 255, 255, 255)
        p.strokeWidth = 0.34f
        path.reset(); path.moveTo(6.5f, 21.7f); path.quadTo(45f, 18.3f, 96f, 15.8f)
        c.drawPath(path, p)
        p.color = Color.argb(80, 255, 255, 255)
        p.strokeWidth = 0.3f
        path.reset(); path.moveTo(33f, 29.3f); path.quadTo(52f, 28.2f, 70f, 28.7f)
        c.drawPath(path, p)
        // dark lower cladding: sill, bumper bottoms, arch surrounds
        p.style = Paint.Style.FILL
        p.color = Color.parseColor("#10141B")
        c.drawRect(0f, 31.2f, 100f, 35f, p)
        c.drawPath(poly(0f, 28.6f, 12.6f, 29.8f, 12.6f, 35f, 0f, 35f), p)
        c.drawPath(poly(87.4f, 29.8f, 100f, 28.4f, 100f, 35f, 87.4f, 35f), p)
        p.style = Paint.Style.STROKE
        p.strokeWidth = 1.5f
        for (x in wheelX) c.drawCircle(x, wheelY, 9.3f, p)
        // light blade in the drive-mode colour
        p.color = accent
        p.strokeWidth = 0.4f
        c.drawLine(31.5f, 32.3f, 68.5f, 32.3f, p)
        c.restore()

        // ---- glass: one dark graphic, black pillars, two reflections
        p.style = Paint.Style.FILL
        p.shader = LinearGradient(34f, 7f, 80f, 17f, Color.parseColor("#2A3A56"), Color.parseColor("#090D15"), Shader.TileMode.CLAMP)
        c.drawPath(glass, p)
        p.shader = null
        c.save()
        c.clipPath(glass)
        p.color = Color.argb(30, 255, 255, 255)
        c.drawPath(poly(45f, 5f, 51f, 5f, 40f, 18f, 34f, 18f), p)
        p.color = Color.argb(18, 255, 255, 255)
        c.drawPath(poly(64f, 5f, 66f, 5f, 55f, 18f, 53f, 18f), p)
        p.color = Color.parseColor("#05070A")
        c.drawPath(poly(56.6f, 6f, 58.3f, 6f, 59.2f, 16f, 57.3f, 16f), p)
        c.drawPath(poly(71.4f, 8f, 72.6f, 8.2f, 75.2f, 15f, 73.8f, 15f), p)
        c.restore()
        p.style = Paint.Style.STROKE
        p.strokeWidth = 0.35f
        p.color = Color.parseColor("#0A0D12")
        c.drawPath(glass, p)

        // ---- shut lines, handles, charge flap, mirror
        p.color = Color.argb(95, 0, 0, 0)
        p.strokeWidth = 0.2f
        path.reset()
        path.moveTo(34.6f, 17.2f); path.cubicTo(33.2f, 22f, 32.4f, 27f, 32.8f, 31.2f)
        path.moveTo(58.3f, 15.5f); path.lineTo(58.6f, 31.2f)
        path.moveTo(75.2f, 14.3f); path.cubicTo(75.8f, 19f, 73f, 22.5f, 71.3f, 25.8f)
        c.drawPath(path, p)
        r.set(86.2f, 19.6f, 89.6f, 22.6f); c.drawRoundRect(r, 0.6f, 0.6f, p)
        p.style = Paint.Style.FILL
        p.color = Color.parseColor("#6F7A8B")
        r.set(51f, 19.4f, 55.5f, 20.1f); c.drawRoundRect(r, 0.35f, 0.35f, p)
        r.set(67.5f, 18.5f, 72f, 19.2f); c.drawRoundRect(r, 0.35f, 0.35f, p)
        p.color = Color.parseColor("#10141B")
        r.set(33.6f, 16.3f, 36.4f, 17.3f); c.drawRect(r, p)
        p.shader = LinearGradient(0f, 14.4f, 0f, 17.2f, Color.parseColor("#E3E8EF"), Color.parseColor("#7C8797"), Shader.TileMode.CLAMP)
        r.set(30.8f, 14.4f, 35.2f, 17.1f); c.drawOval(r, p)
        p.shader = null

        // ---- lights
        p.color = Color.WHITE
        c.drawPath(poly(3.5f, 23.3f, 12f, 20.8f, 12.7f, 21.4f, 5.4f, 24.1f, 3.5f, 24.2f), p)
        p.color = Color.parseColor("#FF3344")
        c.drawPath(poly(90.2f, 15.2f, 96.3f, 16.8f, 97.3f, 19f, 90.6f, 16.6f), p)

        // ---- wheels
        for ((i, x) in wheelX.withIndex()) {
            val low = tpms?.get(i * 2)?.let { it < 1.9 } ?: false
            val metal = Color.parseColor("#D9DFE8")
            p.style = Paint.Style.FILL
            p.color = Color.parseColor("#0B0D11")
            c.drawCircle(x, wheelY, tyreR, p)
            p.color = Color.parseColor("#20262F")
            c.drawCircle(x, wheelY, 5.7f, p)
            p.color = Color.parseColor("#4A5361")
            c.drawCircle(x, wheelY, 3.5f, p)
            p.style = Paint.Style.STROKE
            p.color = Color.parseColor("#1C212A")
            p.strokeWidth = 0.35f
            c.drawCircle(x, wheelY, 6.9f, p)
            p.color = metal
            p.strokeWidth = 0.62f
            for (k in 0 until 5) {             // five twin spokes
                for (d in doubleArrayOf(-9.0, 9.0)) {
                    val a0 = Math.toRadians(k * 72.0 - 90.0)
                    val a1 = Math.toRadians(k * 72.0 - 90.0 + d)
                    c.drawLine(x + (1.3 * Math.cos(a0)).toFloat(), wheelY + (1.3 * Math.sin(a0)).toFloat(),
                        x + (5.3 * Math.cos(a1)).toFloat(), wheelY + (5.3 * Math.sin(a1)).toFloat(), p)
                }
            }
            p.strokeWidth = 0.55f
            p.color = if (low) Pal.warning else metal
            c.drawCircle(x, wheelY, 5.6f, p)
            p.style = Paint.Style.FILL
            p.color = metal
            c.drawCircle(x, wheelY, 1.5f, p)
            p.color = accent
            c.drawCircle(x, wheelY, 0.5f, p)
        }
        c.restore()

        // ---- tyre pressures under the two visible wheels (left side: FL, RL)
        for ((i, x) in wheelX.withIndex()) {
            val bar = tpms?.get(i * 2)
            val low = bar != null && bar < 1.9
            val px = ox + x * u
            t.typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            t.textSize = context.dp(17f)
            t.color = if (low) Pal.warning else Pal.text
            c.drawText(bar?.let { "%.1f bar".format(it) } ?: "-- bar", px, gy + 4.4f * u, t)
            t.typeface = Typeface.DEFAULT
            t.textSize = context.dp(11f)
            t.color = if (low) Pal.warning else Pal.muted
            c.drawText(if (low) "LOW PRESSURE" else if (i == 0) "FRONT" else "REAR", px, gy + 4.4f * u + context.dp(16f), t)
        }
    }
}
