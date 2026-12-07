package dev.zgw.hmi

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.view.View

/** Line icons drawn on a 24 x 24 grid (own artwork, no icon packs). */
enum class Icon { HOME, DRIVE, CLIMATE, MEDIA, SHIELD, PLAY, PAUSE, NEXT, PREV, BOLT, FUEL, VOLUME, DEFROST, MINUS, PLUS, LIGHT, LOCK, SUN, CLOSE }

class IconView(ctx: Context, var icon: Icon, color: Int = Pal.muted) : View(ctx) {
    var color = color
        set(v) { field = v; invalidate() }
    private val p = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeCap = Paint.Cap.ROUND
        strokeJoin = Paint.Join.ROUND
    }
    private val path = Path()
    private val r = RectF()

    override fun onDraw(c: Canvas) {
        val s = minOf(width, height) / 24f
        c.save()
        c.translate((width - 24 * s) / 2, (height - 24 * s) / 2)
        c.scale(s, s)
        p.color = color
        p.strokeWidth = 1.8f
        p.style = Paint.Style.STROKE
        path.reset()
        when (icon) {
            Icon.HOME -> {
                path.moveTo(4f, 11f); path.lineTo(12f, 4f); path.lineTo(20f, 11f)
                path.moveTo(6.5f, 9.5f); path.lineTo(6.5f, 20f); path.lineTo(17.5f, 20f); path.lineTo(17.5f, 9.5f)
                path.moveTo(10.5f, 20f); path.lineTo(10.5f, 15f); path.lineTo(13.5f, 15f); path.lineTo(13.5f, 20f)
                c.drawPath(path, p)
            }
            Icon.DRIVE -> { // steering wheel
                c.drawCircle(12f, 12f, 8.5f, p)
                c.drawCircle(12f, 12f, 2.2f, p)
                path.moveTo(3.8f, 10.5f); path.quadTo(12f, 7.5f, 20.2f, 10.5f)
                path.moveTo(12f, 14.2f); path.lineTo(12f, 20.5f)
                c.drawPath(path, p)
            }
            Icon.CLIMATE -> { // fan, three blades
                for (k in 0 until 3) {
                    c.save(); c.rotate(k * 120f, 12f, 12f)
                    path.reset()
                    path.moveTo(12f, 10f)
                    path.cubicTo(9f, 7f, 10f, 3.5f, 13f, 3.8f)
                    path.cubicTo(15.5f, 4.2f, 15f, 8f, 12f, 10f)
                    c.drawPath(path, p)
                    c.restore()
                }
                c.drawCircle(12f, 12f, 1.6f, p)
            }
            Icon.MEDIA -> { // two notes
                path.moveTo(9f, 17f); path.lineTo(9f, 6f); path.lineTo(19f, 4f); path.lineTo(19f, 15f)
                c.drawPath(path, p)
                c.drawCircle(7f, 17f, 2.2f, p)
                c.drawCircle(17f, 15f, 2.2f, p)
            }
            Icon.SHIELD -> {
                path.moveTo(12f, 3f); path.lineTo(19.5f, 6f); path.lineTo(19.5f, 11f)
                path.cubicTo(19.5f, 15.5f, 16.5f, 19f, 12f, 21f)
                path.cubicTo(7.5f, 19f, 4.5f, 15.5f, 4.5f, 11f); path.lineTo(4.5f, 6f); path.close()
                path.moveTo(8.5f, 12f); path.lineTo(11f, 14.5f); path.lineTo(15.5f, 9.5f)
                c.drawPath(path, p)
            }
            Icon.PLAY -> {
                p.style = Paint.Style.FILL
                path.moveTo(8f, 5f); path.lineTo(19f, 12f); path.lineTo(8f, 19f); path.close()
                c.drawPath(path, p)
            }
            Icon.PAUSE -> {
                p.style = Paint.Style.FILL
                r.set(6.5f, 5f, 10f, 19f); c.drawRoundRect(r, 1f, 1f, p)
                r.set(14f, 5f, 17.5f, 19f); c.drawRoundRect(r, 1f, 1f, p)
            }
            Icon.NEXT, Icon.PREV -> {
                if (icon == Icon.PREV) c.scale(-1f, 1f, 12f, 12f)
                p.style = Paint.Style.FILL
                path.moveTo(5f, 6f); path.lineTo(15f, 12f); path.lineTo(5f, 18f); path.close()
                c.drawPath(path, p)
                r.set(16f, 6f, 18.5f, 18f); c.drawRoundRect(r, 1f, 1f, p)
            }
            Icon.BOLT -> {
                path.moveTo(13f, 3f); path.lineTo(6f, 13.5f); path.lineTo(11.5f, 13.5f)
                path.lineTo(10.5f, 21f); path.lineTo(18f, 10.5f); path.lineTo(12.5f, 10.5f); path.close()
                c.drawPath(path, p)
            }
            Icon.VOLUME -> {
                path.moveTo(4f, 9.5f); path.lineTo(8f, 9.5f); path.lineTo(13f, 5.5f); path.lineTo(13f, 18.5f)
                path.lineTo(8f, 14.5f); path.lineTo(4f, 14.5f); path.close()
                path.moveTo(16f, 9f); path.quadTo(18.5f, 12f, 16f, 15f)
                path.moveTo(18.5f, 6.5f); path.quadTo(22.5f, 12f, 18.5f, 17.5f)
                c.drawPath(path, p)
            }
            Icon.DEFROST -> { // windscreen with rising air
                path.moveTo(3.5f, 8f); path.quadTo(12f, 4.5f, 20.5f, 8f); path.lineTo(18.5f, 16f)
                path.quadTo(12f, 14f, 5.5f, 16f); path.close()
                for (x in floatArrayOf(8f, 12f, 16f)) {
                    path.moveTo(x, 21f); path.quadTo(x - 1.6f, 18.5f, x, 16f); path.quadTo(x + 1.6f, 13.5f, x, 11f)
                }
                c.drawPath(path, p)
            }
            Icon.LIGHT -> { // headlamp with beams
                path.moveTo(11f, 5f); path.cubicTo(3f, 5.5f, 3f, 18.5f, 11f, 19f); path.close()
                path.moveTo(14f, 7f); path.lineTo(20.5f, 5.5f)
                path.moveTo(14f, 12f); path.lineTo(21f, 12f)
                path.moveTo(14f, 17f); path.lineTo(20.5f, 18.5f)
                c.drawPath(path, p)
            }
            Icon.LOCK -> {
                r.set(5.5f, 10.5f, 18.5f, 20.5f); c.drawRoundRect(r, 2f, 2f, p)
                path.moveTo(8.5f, 10.5f); path.lineTo(8.5f, 7.5f)
                path.cubicTo(8.5f, 2.8f, 15.5f, 2.8f, 15.5f, 7.5f); path.lineTo(15.5f, 10.5f)
                path.moveTo(12f, 14.5f); path.lineTo(12f, 16.8f)
                c.drawPath(path, p)
            }
            Icon.SUN -> {
                c.drawCircle(12f, 12f, 3.6f, p)
                for (k in 0 until 8) {
                    val a = Math.toRadians(k * 45.0)
                    c.drawLine(12f + (6.2 * Math.cos(a)).toFloat(), 12f + (6.2 * Math.sin(a)).toFloat(),
                        12f + (8.6 * Math.cos(a)).toFloat(), 12f + (8.6 * Math.sin(a)).toFloat(), p)
                }
            }
            Icon.CLOSE -> { c.drawLine(6.5f, 6.5f, 17.5f, 17.5f, p); c.drawLine(17.5f, 6.5f, 6.5f, 17.5f, p) }
            Icon.MINUS -> c.drawLine(6f, 12f, 18f, 12f, p)
            Icon.PLUS -> { c.drawLine(6f, 12f, 18f, 12f, p); c.drawLine(12f, 6f, 12f, 18f, p) }
            Icon.FUEL -> {
                path.moveTo(5f, 20f); path.lineTo(5f, 5f); path.lineTo(13f, 5f); path.lineTo(13f, 20f)
                path.moveTo(4f, 20f); path.lineTo(14f, 20f)
                path.moveTo(5f, 10f); path.lineTo(13f, 10f)
                path.moveTo(13f, 8f); path.lineTo(17f, 11f); path.lineTo(17f, 17f)
                path.quadTo(17f, 18.5f, 18.2f, 18.5f); path.quadTo(19.4f, 18.5f, 19.4f, 17f)
                path.lineTo(19.4f, 9f); path.lineTo(16.5f, 6f)
                c.drawPath(path, p)
            }
        }
        c.restore()
    }
}
