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

// =================================================================================
//  Home: the car on its stage, a row of live widgets underneath
// =================================================================================

class HomePage(host: Host) : Page(host) {
    private val hero = Car3DView(ctx)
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
            addView(line("Head-unit requests (bridge)", qnxBridge), ctx.lp(top = 6))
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
        hero.drl = s.body?.drl ?: true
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
