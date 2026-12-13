package dev.zgw.hmi

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.RectF
import android.view.Gravity
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView

/** On/off switch.  It only shows what QNX reports; a tap sends a request. */
class Toggle(ctx: Context) : View(ctx) {
    var on = false
        set(v) { if (field != v) { field = v; invalidate() } }
    private val p = Paint(Paint.ANTI_ALIAS_FLAG)
    private val r = RectF()

    override fun onMeasure(wSpec: Int, hSpec: Int) = setMeasuredDimension(context.dpi(54), context.dpi(30))

    override fun onDraw(c: Canvas) {
        val h = height.toFloat()
        p.color = if (on) Pal.safety else Pal.faint
        r.set(0f, 0f, width.toFloat(), h)
        c.drawRoundRect(r, h / 2, h / 2, p)
        p.color = Color.WHITE
        c.drawCircle(if (on) width - h / 2 else h / 2, h / 2, h / 2 - context.dp(3.5f), p)
    }
}

// =================================================================================
//  Vehicle settings: categories on the left, one pane on the right.
//  Every control is a request to an ECU on QNX; the switch moves when the ECU
//  reports the new state back.
// =================================================================================

class SettingsPage(host: Host) : Page(host) {
    private val sections = listOf("Drive" to Icon.DRIVE, "Lighting" to Icon.LIGHT, "Locks" to Icon.LOCK,
        "Battery" to Icon.BOLT, "Sound" to Icon.VOLUME, "Display" to Icon.SUN)
    private val panes = mutableListOf<View>()
    private val items = mutableListOf<Triple<LinearLayout, IconView, TextView>>()

    // drive
    private val cards = listOf(
        ModeCard(ctx, 0, "Gentle response, maximum electric range, stronger regeneration."),
        ModeCard(ctx, 1, "Balanced response for everyday driving."),
        ModeCard(ctx, 2, "Sharp throttle response. The VCU refuses it below 15 % battery."),
    )
    private val status = ctx.label("", 17f, bold = true)
    private val path = RequestPathView(ctx)
    private val vehicle = ctx.label("", 13.5f, Pal.muted)

    // body controller
    private val bodyToggles = LinkedHashMap<String, Toggle>()
    private val ambientBar = LevelBar(ctx, 10, Pal.comfort, segments = true).apply { onPick = { host.send("BODY ambient=$it") } }
    private val ambientText = ctx.label("Ambient light", 15f)
    private val dimmerBar = LevelBar(ctx, 10, Pal.safety, segments = true).apply { onPick = { host.send("BODY dimmer=${maxOf(1, it)}") } }
    private val dimmerText = ctx.label("Screen brightness", 15f)
    private val lockIcon = IconView(ctx, Icon.LOCK, Pal.muted)
    private val lockText = ctx.label("--", 20f, bold = true)
    private val lockHint = ctx.label("", 13f, Pal.muted)

    // battery
    private val socText = ctx.label("--", 44f, bold = true)
    private val socMeter = Meter(ctx, ModeColor.eco)
    private val rangeEv = ctx.label("--", 18f, bold = true)
    private val rangeFuel = ctx.label("--", 18f, bold = true)
    private val rangeTotal = ctx.label("--", 18f, bold = true)

    // sound
    private val compToggle = Toggle(ctx)
    private val bassBar = LevelBar(ctx, 20, Pal.comfort, segments = false).apply { onPick = { host.send("AUDIO bass=${it - 10}") } }
    private val trebleBar = LevelBar(ctx, 20, Pal.comfort, segments = false).apply { onPick = { host.send("AUDIO treble=${it - 10}") } }
    private val bassText = ctx.label("Bass", 15f)
    private val trebleText = ctx.label("Treble", 15f)
    private val ampText = ctx.label("", 13f, Pal.muted)

    override val root: View = ctx.row(Gravity.TOP).apply {
        // ---- categories
        val side = ctx.column()
        side.addView(ctx.label("Settings", 24f, bold = true), ctx.lp(top = 6).apply { marginStart = ctx.dpi(14); bottomMargin = ctx.dpi(14) })
        sections.forEachIndexed { i, (name, icon) ->
            val iv = IconView(ctx, icon)
            val tv = ctx.label(name, 16f, Pal.muted)
            val item = ctx.row().apply {
                setPadding(ctx.dpi(14), ctx.dpi(13), ctx.dpi(14), ctx.dpi(13))
                addView(iv, LinearLayout.LayoutParams(ctx.dpi(24), ctx.dpi(24)).apply { marginEnd = ctx.dpi(14) })
                addView(tv)
                isClickable = true
                setOnClickListener { select(i) }
            }
            items += Triple(item, iv, tv)
            side.addView(item, ctx.lp(top = 4))
        }
        addView(side, ctx.lp(ctx.dpi(220), MATCH_PARENT, end = 18))

        // ---- panes
        val stack = FrameLayout(ctx)
        listOf(drivePane(), lightingPane(), locksPane(), batteryPane(), soundPane(), displayPane()).forEach { content ->
            val sv = ScrollView(ctx).apply { isVerticalScrollBarEnabled = false; addView(content) }
            panes += sv
            stack.addView(sv, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
        }
        addView(stack, ctx.lp(0, MATCH_PARENT, weight = 1f))
    }

    init { select(0) }

    private fun select(i: Int) {
        panes.forEachIndexed { k, v -> v.visibility = if (k == i) View.VISIBLE else View.GONE }
        items.forEachIndexed { k, (item, icon, text) ->
            val on = k == i
            item.background = if (on) rounded(Pal.card, ctx.dp(14f), ctx.dpi(1), Pal.cardEdge) else null
            icon.color = if (on) Pal.safety else Pal.muted
            text.setTextColor(if (on) Pal.text else Pal.muted)
        }
    }

    // ---- building blocks -------------------------------------------------------

    private fun block() = ctx.column().apply {
        background = rounded(Pal.card, ctx.dp(14f), ctx.dpi(1), Pal.cardEdge)
        setPadding(ctx.dpi(20), ctx.dpi(16), ctx.dpi(20), ctx.dpi(16))
    }

    private fun tag(text: String) = ctx.label(text, 11f, Pal.muted).apply {
        background = rounded(Pal.bg, ctx.dp(10f), ctx.dpi(1), Pal.faint)
        setPadding(ctx.dpi(9), ctx.dpi(3), ctx.dpi(9), ctx.dpi(3))
    }

    /** Switch + title + explanation + the ECU that owns the setting. */
    private fun toggleRow(toggle: Toggle, title: String, desc: String, ecu: String, onTap: () -> Unit) = block().apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        addView(toggle, ctx.lp(WRAP_CONTENT, end = 20))
        val txt = ctx.column()
        txt.addView(ctx.label(title, 16f))
        txt.addView(ctx.label(desc, 13f, Pal.muted), ctx.lp(top = 2))
        addView(txt, ctx.lp(0, weight = 1f, end = 12))
        addView(tag(ecu))
        isClickable = true
        setOnClickListener { onTap() }
    }

    private fun bodyRow(key: String, title: String, desc: String): View {
        val t = Toggle(ctx)
        bodyToggles[key] = t
        // no BCM data = no known state to toggle from: ignore the tap
        return toggleRow(t, title, desc, "BCM · QNX") {
            if (host.state?.body != null) host.send("BODY $key=${if (t.on) 0 else 1}")
        }
    }

    private fun sliderBlock(text: TextView, bar: View, note: String, ecu: String) = block().apply {
        val head = ctx.row()
        head.addView(text, ctx.lp(0, weight = 1f))
        head.addView(tag(ecu))
        addView(head)
        addView(bar, ctx.lp(top = 4))
        if (note.isNotEmpty()) addView(ctx.label(note, 13f, Pal.muted))
    }

    private fun pane(vararg views: View) = ctx.column().apply {
        views.forEachIndexed { i, v -> addView(v, ctx.lp(top = if (i == 0) 0 else 12)) }
    }

    // ---- panes -----------------------------------------------------------------

    private fun drivePane(): View {
        val modes = ctx.row(Gravity.TOP)
        cards.forEachIndexed { i, c ->
            c.setOnClickListener { host.drive.request(c.mode) }
            modes.addView(c, ctx.lp(0, MATCH_PARENT, end = if (i < 2) 12 else 0, weight = 1f))
        }
        modes.layoutParams = ctx.lp(h = ctx.dpi(150))
        val answer = ctx.column().apply {
            addView(status, ctx.lp(top = 4))
            addView(vehicle, ctx.lp(top = 2))
        }
        val route = block().apply {
            addView(ctx.label("REQUEST PATH", 12f, Pal.muted, bold = true).apply { letterSpacing = 0.12f })
            addView(path, ctx.lp(top = 8))
            addView(ctx.label("The head unit only asks. QNX checks the request twice (bridge, gateway) " +
                "before it reaches the chassis bus, and the VCU has the last word. The active mode " +
                "is shown on the QNX instrument cluster too.", 13f, Pal.muted), ctx.lp(top = 6))
        }
        return ctx.column().apply {
            addView(modes)
            addView(answer, ctx.lp(top = 12))
            addView(route, ctx.lp(top = 14))
        }
    }

    private fun lightingPane() = pane(
        bodyRow("auto_lights", "Automatic headlights", "Low beam switches on by itself in the dark"),
        bodyRow("drl", "Daytime running lights", "Front light signature while driving"),
        bodyRow("welcome", "Welcome light", "Lights greet you when the car unlocks"),
        sliderBlock(ambientText, ambientBar, "", "BCM · QNX"),
    )

    private fun locksPane() = pane(
        block().apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            addView(lockIcon, LinearLayout.LayoutParams(ctx.dpi(34), ctx.dpi(34)).apply { marginEnd = ctx.dpi(18) })
            val txt = ctx.column()
            txt.addView(lockText)
            txt.addView(lockHint)
            addView(txt, ctx.lp(0, weight = 1f))
            addView(tag("live from BCM"))
        },
        bodyRow("auto_lock", "Lock when driving", "Doors lock above 15 km/h and unlock in P"),
        bodyRow("mirror_fold", "Fold mirrors on lock", "Mirrors fold in when the car is locked"),
        bodyRow("child_lock", "Rear child lock", "Rear doors cannot be opened from inside"),
    )

    private fun batteryPane(): View {
        fun figure(name: String, value: TextView) = ctx.column().apply {
            addView(ctx.label(name, 13f, Pal.muted))
            addView(value, ctx.lp(top = 2))
        }
        return pane(
            block().apply {
                val head = ctx.row()
                head.addView(ctx.label("HIGH-VOLTAGE BATTERY", 12f, Pal.muted, bold = true).apply { letterSpacing = 0.12f }, ctx.lp(0, weight = 1f))
                head.addView(tag("VCU · chassis bus"))
                addView(head)
                addView(socText, ctx.lp(top = 2))
                addView(socMeter, ctx.lp(top = 6))
                val figs = ctx.row()
                figs.addView(figure("Electric range", rangeEv), ctx.lp(0, weight = 1f))
                figs.addView(figure("Fuel range", rangeFuel), ctx.lp(0, weight = 1f))
                figs.addView(figure("Total", rangeTotal), ctx.lp(0, weight = 1f))
                addView(figs, ctx.lp(top = 18))
            },
            block().apply {
                addView(ctx.label("Read-only by design", 16f))
                addView(ctx.label("Battery data comes from the VCU on the chassis bus. The gateway forwards it " +
                    "to the comfort bus one way; the head unit can read it but has no path to change it. " +
                    "Sport mode is refused by the VCU below 15 %.", 13f, Pal.muted), ctx.lp(top = 4))
            },
        )
    }

    private fun soundPane() = pane(
        toggleRow(compToggle, "Speed-compensated volume", "The amplifier adds one step per 20 km/h", "Audio ECU · QNX") {
            host.send("AUDIO comp=${if (compToggle.on) 0 else 1}")
        },
        sliderBlock(bassText, bassBar, "", "Audio ECU · QNX"),
        sliderBlock(trebleText, trebleBar, "", "Audio ECU · QNX"),
        ampText,
    )

    private fun displayPane() = pane(
        sliderBlock(dimmerText, dimmerBar, "The BCM on QNX owns the dimmer signal. This screen sends a request and " +
            "then follows what the BCM reports, like every display in the car.", "BCM · QNX"),
    )

    // ---- live state ------------------------------------------------------------

    fun onDrive() {
        val pend = host.drive.pendingMode
        val active = host.state?.drive?.mode
        cards.forEach {
            it.active = active == it.mode && pend == null
            it.pending = pend == it.mode
        }
        val s = host.drive.status
        status.text = s?.text ?: (active?.let { "${MODE_NAMES[it]} is active" } ?: "Waiting for the VCU…")
        status.setTextColor(if (s == null) Pal.text else driveStatusColor(s))
        if (s != null && s.ok != null) path.show(s.reached, s.refusedAt)
    }

    override fun onState(s: VehicleState) {
        val v = s.vehicle
        vehicle.text = v?.let {
            "Gear ${it.gear}  ·  ${if (it.ready) "READY" else "not ready"}  ·  battery %.0f %%".format(it.soc)
        } ?: "No powertrain data from QNX"
        onDrive()

        val b = s.body
        val values = mapOf("auto_lights" to b?.autoLights, "drl" to b?.drl, "welcome" to b?.welcome,
            "auto_lock" to b?.autoLock, "mirror_fold" to b?.mirrorFold, "child_lock" to b?.childLock)
        bodyToggles.forEach { (k, t) -> t.on = values[k] == true; t.alpha = if (b == null) 0.35f else 1f }
        if (b != null) {
            ambientBar.value = b.ambient
            ambientText.text = if (b.ambient == 0) "Ambient light  off" else "Ambient light  ${b.ambient}/10"
            dimmerBar.value = b.dimmer
            dimmerText.text = "Screen brightness  ${b.dimmer}/10"
            lockIcon.color = if (b.locked) Pal.good else Pal.warning
            lockText.text = if (b.locked) "Doors locked" else "Doors unlocked"
            lockHint.text = if (b.autoLock) "Auto-lock is on" else "Auto-lock is off: the BCM leaves the doors as they are"
        } else {
            ambientText.text = "Ambient light  ·  BCM silent"
            dimmerText.text = "Screen brightness  ·  BCM silent"
            lockIcon.color = Pal.muted
            lockText.text = "--"
            lockHint.text = "No data from the BCM"
        }

        socText.text = v?.let { "%.0f %%".format(it.soc) } ?: "--"
        socMeter.fraction = ((v?.soc ?: 0.0) / 100).toFloat()
        rangeEv.text = v?.let { "${it.rangeEv} km" } ?: "--"
        rangeFuel.text = v?.let { "${it.rangeFuel} km" } ?: "--"
        rangeTotal.text = v?.let { "${it.rangeEv + it.rangeFuel} km" } ?: "--"

        val a = s.audio
        compToggle.on = a?.comp == true
        compToggle.alpha = if (a == null) 0.35f else 1f
        if (a != null) {
            bassBar.value = a.bass + 10
            trebleBar.value = a.treble + 10
            bassText.text = "Bass  %+d dB".format(a.bass)
            trebleText.text = "Treble  %+d dB".format(a.treble)
            ampText.text = "Volume ${a.vol}  ·  amplifier level ${a.eff}" + if (a.mute) "  ·  muted" else ""
        } else ampText.text = "Audio ECU silent"
    }
}
