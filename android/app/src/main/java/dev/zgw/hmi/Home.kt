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
import android.view.Gravity
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView

/**
 * The home-screen hero: a side view of a generic crossover on a night stage.
 * Own vector drawing (no OEM artwork), on a 100 x 46 unit grid.  The light
 * blade along the sill and the glow on the floor take the drive-mode colour;
 * the pressures of the two visible wheels sit under them.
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

    private val wheelX = floatArrayOf(22f, 77f)
    private val wheelY = 27f
    private val tyreR = 7.3f
    private val ground = wheelY + tyreR

    init {
        val arch = 8.6f
        body.moveTo(4f, 28f)
        body.cubicTo(2.2f, 27.5f, 2.2f, 22f, 3.2f, 20.5f)      // front bumper
        body.cubicTo(4f, 18.2f, 8f, 17.2f, 12f, 16.6f)         // nose
        body.quadTo(21f, 14.6f, 28.5f, 13.8f)                  // bonnet
        body.cubicTo(33f, 10f, 38f, 5.6f, 44f, 5f)             // windscreen
        body.quadTo(56f, 3.6f, 68f, 5f)                        // roof
        body.cubicTo(76f, 6.4f, 82f, 9.5f, 87f, 12.2f)         // rear screen
        body.quadTo(92f, 12.6f, 95.5f, 13.6f)                  // tail lip
        body.cubicTo(97.6f, 15.5f, 97.8f, 22f, 96.6f, 27f)     // tail
        body.lineTo(96f, 28f)
        for (i in 1 downTo 0) {                                // wheel arches, rear first
            r.set(wheelX[i] - arch, wheelY - arch, wheelX[i] + arch, wheelY + arch)
            body.arcTo(r, 6.7f, -193.4f)
        }
        body.close()

        glass.moveTo(30.2f, 13.6f)
        glass.cubicTo(34f, 10.4f, 39f, 6.9f, 44.5f, 6.4f)
        glass.quadTo(56f, 5.2f, 67f, 6.3f)
        glass.cubicTo(73.5f, 7.4f, 79f, 10f, 83.5f, 12.6f)
        glass.close()
    }

    private fun alpha(color: Int, a: Int) = Color.argb(a, Color.red(color), Color.green(color), Color.blue(color))

    override fun onDraw(c: Canvas) {
        val w = width.toFloat()
        val h = height.toFloat()
        val u = minOf(w / 128f, h / 50f)
        val ox = (w - 100 * u) / 2
        val oy = (h - 46 * u) / 2
        val gy = oy + ground * u
        val cx = w / 2

        // stage: glow behind the car, horizon line, light pool on the floor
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
        p.shader = RadialGradient(cx, gy, 49 * u, intArrayOf(Color.argb(230, 0, 0, 0), Color.argb(200, 0, 0, 0), Color.TRANSPARENT),
            floatArrayOf(0f, 0.8f, 1f), Shader.TileMode.CLAMP)
        c.drawCircle(cx, gy, 49 * u, p)
        c.restore()
        p.shader = null

        c.save()
        c.translate(ox, oy)
        c.scale(u, u)

        // body
        p.shader = LinearGradient(0f, 4f, 0f, 29f,
            intArrayOf(Color.parseColor("#EDF1F6"), Color.parseColor("#B4BECC"), Color.parseColor("#566173")),
            floatArrayOf(0f, 0.42f, 1f), Shader.TileMode.CLAMP)
        c.drawPath(body, p)
        // glass
        p.shader = LinearGradient(30f, 5f, 80f, 14f, Color.parseColor("#22304A"), Color.parseColor("#070B12"), Shader.TileMode.CLAMP)
        c.drawPath(glass, p)
        p.shader = null

        // pillars
        p.style = Paint.Style.STROKE
        p.strokeCap = Paint.Cap.BUTT
        p.color = Color.parseColor("#AAB5C4")
        p.strokeWidth = 1.2f
        c.drawLine(54.6f, 5.6f, 55.4f, 13.3f, p)
        p.strokeWidth = 1.5f
        c.drawLine(69.6f, 6.6f, 72.4f, 13f, p)

        // shoulder highlight and door shut lines
        p.strokeCap = Paint.Cap.ROUND
        p.strokeWidth = 0.25f
        p.color = Color.argb(150, 255, 255, 255)
        path.reset(); path.moveTo(9f, 18.4f); path.quadTo(50f, 15.8f, 94.5f, 16.3f)
        c.drawPath(path, p)
        p.color = Color.argb(90, 0, 0, 0)
        p.strokeWidth = 0.22f
        path.reset()
        path.moveTo(36.4f, 13.8f); path.quadTo(35.4f, 21f, 36.2f, 25.2f)
        path.moveTo(55.5f, 13.5f); path.lineTo(55.8f, 25.2f)
        path.moveTo(72.4f, 13.1f); path.cubicTo(73f, 17f, 69.6f, 19f, 68.3f, 22.6f)
        c.drawPath(path, p)

        // sill, arch cladding
        p.style = Paint.Style.FILL
        p.color = Color.parseColor("#151A23")
        c.drawRect(30f, 25.4f, 69f, 28f, p)
        p.style = Paint.Style.STROKE
        p.strokeWidth = 1.3f
        for (x in wheelX) {
            r.set(x - 8f, wheelY - 8f, x + 8f, wheelY + 8f)
            c.drawArc(r, 173.3f, 193.4f, false, p)
        }
        // light blade in the drive-mode colour
        p.color = accent
        p.strokeWidth = 0.4f
        c.drawLine(31.5f, 26.3f, 67.5f, 26.3f, p)

        // handles, mirror
        p.style = Paint.Style.FILL
        p.color = Color.parseColor("#465264")
        r.set(47.5f, 16.9f, 51.5f, 17.6f); c.drawRoundRect(r, 0.3f, 0.3f, p)
        r.set(64.5f, 16.7f, 68.5f, 17.4f); c.drawRoundRect(r, 0.3f, 0.3f, p)
        p.color = Color.parseColor("#2B3545")
        r.set(32.2f, 11.9f, 36f, 14.1f); c.drawOval(r, p)

        // head and tail lights
        p.color = Color.WHITE
        path.reset(); path.moveTo(4.2f, 19.5f); path.lineTo(12.6f, 17.6f); path.lineTo(12.9f, 18.5f); path.lineTo(4.8f, 20.4f); path.close()
        c.drawPath(path, p)
        p.color = Color.parseColor("#FF3B3B")
        path.reset(); path.moveTo(91.5f, 14.3f); path.lineTo(97f, 15.3f); path.lineTo(97.3f, 16.4f); path.lineTo(91.7f, 15.3f); path.close()
        c.drawPath(path, p)

        // wheels
        for ((i, x) in wheelX.withIndex()) {
            val low = tpms?.get(i * 2)?.let { it < 1.9 } ?: false
            p.style = Paint.Style.FILL
            p.color = Color.parseColor("#07090D")
            c.drawCircle(x, wheelY, tyreR, p)
            p.color = Color.parseColor("#1B212C")
            c.drawCircle(x, wheelY, 5.3f, p)
            p.style = Paint.Style.STROKE
            p.strokeCap = Paint.Cap.ROUND
            p.color = Color.parseColor("#C6CFDB")
            p.strokeWidth = 1.05f
            for (k in 0 until 5) {
                val a = Math.toRadians(k * 72.0 - 90.0)
                c.drawLine(x + (1.2 * Math.cos(a)).toFloat(), wheelY + (1.2 * Math.sin(a)).toFloat(),
                    x + (4.8 * Math.cos(a)).toFloat(), wheelY + (4.8 * Math.sin(a)).toFloat(), p)
            }
            p.strokeWidth = 0.5f
            p.color = if (low) Pal.warning else Color.parseColor("#C6CFDB")
            c.drawCircle(x, wheelY, 5.3f, p)
            p.style = Paint.Style.FILL
            p.color = Color.parseColor("#E4E9F0")
            c.drawCircle(x, wheelY, 1.3f, p)
        }
        c.restore()

        // tyre pressures under the two visible wheels (left side: FL, RL)
        for ((i, x) in wheelX.withIndex()) {
            val bar = tpms?.get(i * 2)
            val low = bar != null && bar < 1.9
            val px = ox + x * u
            t.typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            t.textSize = context.dp(17f)
            t.color = if (low) Pal.warning else Pal.text
            c.drawText(bar?.let { "%.1f bar".format(it) } ?: "-- bar", px, gy + 4.2f * u, t)
            t.typeface = Typeface.DEFAULT
            t.textSize = context.dp(11f)
            t.color = if (low) Pal.warning else Pal.muted
            c.drawText(if (low) "LOW PRESSURE" else if (i == 0) "FRONT" else "REAR", px, gy + 4.2f * u + context.dp(16f), t)
        }
    }
}

// =================================================================================
//  Home: the car on its stage, a row of live widgets underneath
// =================================================================================

class HomePage(host: Host) : Page(host) {
    private val hero = HeroCarView(ctx)
    private val mini = CarTopView(ctx).apply { compact = true }
    private val gearText = ctx.label("-", 56f, bold = true)
    private val readyText = ctx.label("", 13f, Pal.good, bold = true).apply { letterSpacing = 0.16f }
    private val modeText = ctx.label("", 15f, Pal.muted)
    private val socMeter = Meter(ctx, ModeColor.eco)
    private val fuelMeter = Meter(ctx, Pal.safety)
    private val socText = ctx.label("--", 14f)
    private val fuelText = ctx.label("--", 14f)
    private val modeChips = MODE_NAMES.indices.map { m ->
        Chip(ctx, MODE_NAMES[m], ModeColor.of(m)).apply { setOnClickListener { host.drive.request(m) } }
    }
    private val driveStatus = ctx.label("", 12.5f, Pal.muted)
    private val cover = CoverView(ctx)
    private val trackTitle = ctx.label("", 16f, bold = true).apply { isSingleLine = true }
    private val trackArtist = ctx.label("", 13f, Pal.muted).apply { isSingleLine = true }
    private val playBtn = ctx.iconButton(Icon.PLAY, 44, filled = true) { host.media.toggle() }
    private val qnxSafety = ctx.label("--", 14f)
    private val qnxIds = ctx.label("--", 14f)
    private val qnxBridge = ctx.label("--", 14f)

    override val root: View = ctx.column().apply {
        // stage
        val stage = FrameLayout(ctx)
        stage.addView(hero, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
        val info = ctx.column()
        val g = ctx.row()
        g.addView(gearText, ctx.lp(WRAP_CONTENT, end = 14))
        g.addView(readyText)
        info.addView(g)
        info.addView(modeText)
        stage.addView(info, FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT).apply { leftMargin = ctx.dpi(6) })
        addView(stage, ctx.lp(h = 0, weight = 1f))

        // widgets
        val widgets = ctx.row(Gravity.TOP)
        widgets.addView(ctx.card("Vehicle").apply {
            fun energy(icon: Icon, meter: Meter, text: TextView, color: Int) = ctx.column().apply {
                val head = ctx.row()
                head.addView(IconView(ctx, icon, color), LinearLayout.LayoutParams(ctx.dpi(18), ctx.dpi(18)).apply { marginEnd = ctx.dpi(8) })
                head.addView(text)
                addView(head)
                addView(meter, ctx.lp(top = 6))
            }
            val r = ctx.row()
            val left = ctx.column()
            left.addView(energy(Icon.BOLT, socMeter, socText, ModeColor.eco))
            left.addView(energy(Icon.FUEL, fuelMeter, fuelText, Pal.safety), ctx.lp(top = 14))
            r.addView(left, ctx.lp(0, weight = 1f, end = 12))
            r.addView(mini, LinearLayout.LayoutParams(ctx.dpi(150), MATCH_PARENT))
            addView(r, ctx.lp(h = 0, weight = 1f, top = 6))
        }, ctx.lp(0, MATCH_PARENT, end = 14, weight = 1.2f))

        widgets.addView(ctx.card("Drive mode").apply {
            val chips = ctx.row()
            modeChips.forEachIndexed { i, c -> chips.addView(c, ctx.lp(0, end = if (i < 2) 8 else 0, weight = 1f)) }
            addView(chips, ctx.lp(top = 12))
            addView(driveStatus, ctx.lp(top = 12))
            setOnClickListener { host.go(1) }
        }, ctx.lp(0, MATCH_PARENT, end = 14, weight = 1f))

        widgets.addView(ctx.card("Now playing").apply {
            val r = ctx.row()
            r.addView(cover, LinearLayout.LayoutParams(ctx.dpi(48), ctx.dpi(48)).apply { marginEnd = ctx.dpi(12) })
            val txt = ctx.column()
            txt.addView(trackTitle); txt.addView(trackArtist)
            r.addView(txt, ctx.lp(0, weight = 1f))
            addView(r, ctx.lp(top = 8))
            val ctl = ctx.row(Gravity.CENTER)
            ctl.addView(ctx.iconButton(Icon.PREV, 40) { host.media.prev() }, LinearLayout.LayoutParams(ctx.dpi(40), ctx.dpi(40)).apply { marginEnd = ctx.dpi(22) })
            ctl.addView(playBtn, LinearLayout.LayoutParams(ctx.dpi(46), ctx.dpi(46)).apply { marginEnd = ctx.dpi(22) })
            ctl.addView(ctx.iconButton(Icon.NEXT, 40) { host.media.next() }, LinearLayout.LayoutParams(ctx.dpi(40), ctx.dpi(40)))
            addView(ctl, ctx.lp(top = 10))
            setOnClickListener { host.go(3) }
        }, ctx.lp(0, MATCH_PARENT, end = 14, weight = 1f))

        widgets.addView(ctx.card("QNX vehicle side").apply {
            fun line(name: String, value: TextView) = ctx.column().apply {
                addView(ctx.label(name, 12f, Pal.muted))
                addView(value)
            }
            addView(line("Safety path", qnxSafety), ctx.lp(top = 8))
            addView(line("Intrusion detection", qnxIds), ctx.lp(top = 6))
            addView(line("Requests from this app", qnxBridge), ctx.lp(top = 6))
            setOnClickListener { host.go(4) }
        }, ctx.lp(0, MATCH_PARENT, weight = 0.9f))
        addView(widgets, ctx.lp(h = ctx.dpi(182), top = 4))
    }

    init {
        host.media.listen(::showTrack)
        showTrack()
    }

    private fun showTrack() {
        val t = host.media.track
        cover.colors = t.colors
        cover.initials = t.title.split(' ').take(2).joinToString("") { it.take(1) }
        trackTitle.text = t.title
        trackArtist.text = t.artist
        playBtn.icon = if (host.media.playing) Icon.PAUSE else Icon.PLAY
        playBtn.invalidate()
    }

    fun onDrive() {
        val pend = host.drive.pendingMode
        val active = host.state?.drive?.mode
        modeChips.forEachIndexed { i, c -> c.on = (pend ?: active) == i }
        val s = host.drive.status
        driveStatus.text = s?.text ?: "Requests go through the QNX gateway to the VCU"
        driveStatus.setTextColor(driveStatusColor(s))
    }

    override fun onState(s: VehicleState) {
        val mode = s.drive?.mode
        val accent = ModeColor.of(mode ?: 1)
        hero.tpms = s.tpms
        hero.accent = accent
        mini.tpms = s.tpms
        mini.accent = accent
        val v = s.vehicle
        gearText.text = v?.gear ?: "-"
        readyText.text = if (v?.ready == true) "READY" else if (v == null) "NO DATA" else "OFF"
        readyText.setTextColor(if (v?.ready == true) Pal.good else Pal.muted)
        modeText.text = mode?.let { "${MODE_NAMES[it]} mode" } ?: ""
        modeText.setTextColor(if (mode != null) accent else Pal.muted)
        socMeter.fraction = ((v?.soc ?: 0.0) / 100).toFloat()
        fuelMeter.fraction = ((v?.rangeFuel ?: 0) / 540f)
        socText.text = v?.let { "%.0f %%  ·  %d km".format(it.soc, it.rangeEv) } ?: "--"
        fuelText.text = v?.let { "${it.rangeFuel} km" } ?: "--"

        val gw = s.gw
        qnxSafety.text = gw?.let { "%.0f µs avg · %d missed".format(it.safetyAvgUs, it.miss) } ?: "no data"
        qnxSafety.setTextColor(if (gw != null && gw.miss == 0L) Pal.good else Pal.warning)
        qnxIds.text = s.idsAlerts?.let { if (it == 0L) "no alerts" else "$it alerts" } ?: "no data"
        qnxIds.setTextColor(if (s.idsAlerts == 0L) Pal.good else Pal.warning)
        qnxBridge.text = "${s.bridge.accepted} accepted · ${s.bridge.denied} denied"
        onDrive()
    }
}
