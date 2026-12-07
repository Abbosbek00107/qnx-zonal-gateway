package dev.zgw.hmi

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RectF
import android.graphics.Typeface
import android.view.Gravity
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.LinearLayout
import android.widget.TextView

/** What every page can reach in the shell. */
interface Host {
    val ctx: Context
    val state: VehicleState?
    val drive: DriveController
    val media: MediaModel
    fun send(line: String)
    fun go(page: Int)
}

abstract class Page(protected val host: Host) {
    protected val ctx: Context get() = host.ctx
    abstract val root: View
    open fun onState(s: VehicleState) {}
    open fun onReply(line: String) {}
    open fun onConnection(connected: Boolean, info: String) {}
}

// ---- small shared helpers ------------------------------------------------------

fun Context.row(gravity: Int = Gravity.CENTER_VERTICAL) = LinearLayout(this).apply {
    orientation = LinearLayout.HORIZONTAL
    this.gravity = gravity
}

fun Context.column() = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }

fun Context.lp(w: Int = MATCH_PARENT, h: Int = WRAP_CONTENT, top: Int = 0, end: Int = 0, weight: Float = 0f) =
    LinearLayout.LayoutParams(w, h, weight).apply { topMargin = dpi(top); marginEnd = dpi(end) }

/** Static meter (battery, fuel). */
class Meter(ctx: Context, private val color: Int) : View(ctx) {
    var fraction = 0f
        set(v) { field = v.coerceIn(0f, 1f); invalidate() }
    private val p = Paint(Paint.ANTI_ALIAS_FLAG)
    private val r = RectF()
    override fun onMeasure(wSpec: Int, hSpec: Int) =
        setMeasuredDimension(MeasureSpec.getSize(wSpec), context.dpi(8))
    override fun onDraw(c: Canvas) {
        val h = height.toFloat()
        p.color = Pal.faint
        r.set(0f, 0f, width.toFloat(), h); c.drawRoundRect(r, h, h, p)
        p.color = color
        r.set(0f, 0f, maxOf(h, width * fraction), h); c.drawRoundRect(r, h, h, p)
    }
}

/** Round icon button. */
fun Context.iconButton(icon: Icon, size: Int, filled: Boolean = false, onClick: () -> Unit) =
    IconView(this, icon, if (filled) Pal.bg else Pal.text).apply {
        background = rounded(if (filled) Pal.text else Pal.card, dp(size / 2f), if (filled) 0 else dpi(1), Pal.cardEdge)
        val pad = dpi(size / 4)
        setPadding(pad, pad, pad, pad)
        isClickable = true
        setOnClickListener { onClick() }
        layoutParams = LinearLayout.LayoutParams(dpi(size), dpi(size))
    }

fun driveStatusColor(s: DriveController.Status?) = when (s?.ok) {
    true -> Pal.good; false -> Pal.critical; else -> Pal.muted
}

// =================================================================================
//  Drive
// =================================================================================

class DrivePage(host: Host) : Page(host) {
    private val cards = listOf(
        ModeCard(ctx, 0, "Gentle response, maximum electric range, stronger regeneration."),
        ModeCard(ctx, 1, "Balanced response for everyday driving."),
        ModeCard(ctx, 2, "Sharp throttle response. The VCU refuses it below 15 % battery."),
    )
    private val status = ctx.label("", 18f, bold = true)
    private val path = RequestPathView(ctx)
    private val vehicle = ctx.label("", 14f, Pal.muted)

    override val root: View = ctx.column().apply {
        val r = ctx.row(Gravity.TOP)
        cards.forEachIndexed { i, c ->
            c.setOnClickListener { host.drive.request(c.mode) }
            r.addView(c, ctx.lp(0, MATCH_PARENT, end = if (i < 2) 14 else 0, weight = 1f))
        }
        addView(r, ctx.lp(h = ctx.dpi(190)))
        addView(status, ctx.lp(top = 22))
        addView(vehicle, ctx.lp(top = 4))
        addView(ctx.card("Request path").apply {
            addView(path, ctx.lp(top = 10))
            addView(ctx.label("The head unit only asks. QNX checks the request twice (bridge, gateway) " +
                "before it reaches the chassis bus, and the VCU has the last word. The active mode " +
                "comes back from the VCU and is shown on the QNX instrument cluster too.", 13f, Pal.muted),
                ctx.lp(top = 8))
        }, ctx.lp(top = 18))
    }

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
    }
}

// =================================================================================
//  Climate
// =================================================================================

class ClimatePage(host: Host) : Page(host) {
    private val dial = CabinDial(ctx)
    private val setText = ctx.label("set --", 22f, bold = true).apply { gravity = Gravity.CENTER; minWidth = ctx.dpi(130) }
    private val fanText = ctx.label("Fan", 14f, Pal.muted)
    private val fanBar = LevelBar(ctx, 7, Pal.safety, segments = true).apply { onPick = { host.send("HVAC fan=$it") } }
    private val acChip = Chip(ctx, "A/C").apply { setOnClickListener { host.send("HVAC ac=${if (on) 0 else 1}") } }
    private val recircChip = Chip(ctx, "Recirculate").apply { setOnClickListener { host.send("HVAC recirc=${if (on) 0 else 1}") } }
    private val modeChips = listOf("Face", "Feet", "Both", "Defrost").mapIndexed { i, n ->
        Chip(ctx, n).apply { setOnClickListener { host.send("HVAC mode=$i") } }
    }
    private val compressor = ctx.label("", 14f, Pal.muted)
    private var target = 22.0

    override val root: View = ctx.row(Gravity.TOP).apply {
        addView(ctx.card("Cabin temperature").apply {
            addView(dial, ctx.lp(h = 0, weight = 1f, top = 6))
            val r = ctx.row(Gravity.CENTER)
            r.addView(Chip(ctx, "   −   ").apply { setOnClickListener { setTarget(target - 0.5) } })
            r.addView(setText)
            r.addView(Chip(ctx, "   +   ").apply { setOnClickListener { setTarget(target + 0.5) } })
            addView(r, ctx.lp(top = 6))
        }, ctx.lp(0, MATCH_PARENT, end = 14, weight = 1.1f))
        addView(ctx.card("Air").apply {
            addView(fanText, ctx.lp(top = 10))
            addView(fanBar, ctx.lp(top = 4))
            val t = ctx.row()
            t.addView(acChip, ctx.lp(0, end = 8, weight = 1f))
            t.addView(recircChip, ctx.lp(0, weight = 1f))
            addView(t, ctx.lp(top = 18))
            addView(ctx.label("Air distribution", 14f, Pal.muted), ctx.lp(top = 20))
            val m = ctx.row()
            modeChips.forEachIndexed { i, c -> m.addView(c, ctx.lp(0, end = if (i < 3) 8 else 0, weight = 1f)) }
            addView(m, ctx.lp(top = 8))
            addView(compressor, ctx.lp(top = 20))
            addView(ctx.label("The HVAC ECU (zgw-comfort on QNX) runs the cabin model; this screen sends " +
                "requests and shows its status.", 12.5f, Pal.muted), ctx.lp(top = 10))
        }, ctx.lp(0, MATCH_PARENT, weight = 1f))
    }

    private fun setTarget(t: Double) {
        target = t.coerceIn(16.0, 30.0)
        setText.text = "set %.1f°".format(target)
        host.send("HVAC temp=%.1f".format(java.util.Locale.US, target))
    }

    override fun onState(s: VehicleState) {
        val h = s.hvac
        dial.cabin = h?.cabin
        dial.target = h?.target
        dial.invalidate()
        if (h != null) {
            target = h.target
            setText.text = "set %.1f°".format(h.target)
            fanBar.value = h.fan
            fanText.text = "Fan  ${h.fan}/7"
            acChip.on = h.ac
            recircChip.on = h.recirc
            modeChips.forEachIndexed { i, c -> c.on = i == h.mode }
            compressor.text = if (h.compressorW > 0) "Compressor ${h.compressorW} W" else "Compressor off"
        } else {
            setText.text = "set --"
            compressor.text = "HVAC ECU silent"
        }
    }
}

// =================================================================================
//  Media
// =================================================================================

class MediaPage(host: Host) : Page(host) {
    private val cover = CoverView(ctx)
    private val title = ctx.label("", 24f, bold = true).apply { isSingleLine = true }
    private val artist = ctx.label("", 15f, Pal.muted)
    private val progress = ProgressLine(ctx, Pal.comfort)
    private val posText = ctx.label("0:00", 12f, Pal.muted)
    private val lenText = ctx.label("0:00", 12f, Pal.muted)
    private val playBtn = ctx.iconButton(Icon.PLAY, 64, filled = true) { host.media.toggle() }
    private val srcChips = listOf("FM", "Bluetooth", "USB", "AUX").mapIndexed { i, n ->
        Chip(ctx, n, Pal.comfort).apply { setOnClickListener { host.send("AUDIO src=$i") } }
    }
    private val volBar = LevelBar(ctx, 40, Pal.comfort, segments = false).apply { onPick = { host.send("AUDIO vol=$it") } }
    private val volText = ctx.label("Volume --", 14f, Pal.muted)
    private val rows = mutableListOf<TextView>()

    override val root: View = ctx.row(Gravity.TOP).apply {
        addView(ctx.card("Now playing").apply {
            val top = ctx.row(Gravity.TOP)
            top.addView(cover, LinearLayout.LayoutParams(ctx.dpi(190), ctx.dpi(190)).apply { marginEnd = ctx.dpi(20) })
            val info = ctx.column()
            info.addView(title, ctx.lp(top = 20))
            info.addView(artist, ctx.lp(top = 4))
            info.addView(ctx.label("Simulated playback  ·  source and volume go to the audio ECU on QNX", 12f, Pal.muted), ctx.lp(top = 14))
            top.addView(info, ctx.lp(0, weight = 1f))
            addView(top, ctx.lp(top = 10))
            addView(progress, ctx.lp(top = 18))
            val times = ctx.row()
            times.addView(posText, ctx.lp(0, weight = 1f))
            times.addView(lenText)
            addView(times)
            val ctl = ctx.row(Gravity.CENTER)
            ctl.addView(ctx.iconButton(Icon.PREV, 52) { host.media.prev() }, LinearLayout.LayoutParams(ctx.dpi(52), ctx.dpi(52)).apply { marginEnd = ctx.dpi(22) })
            ctl.addView(playBtn, LinearLayout.LayoutParams(ctx.dpi(64), ctx.dpi(64)).apply { marginEnd = ctx.dpi(22) })
            ctl.addView(ctx.iconButton(Icon.NEXT, 52) { host.media.next() }, LinearLayout.LayoutParams(ctx.dpi(52), ctx.dpi(52)))
            addView(ctl, ctx.lp(top = 10))
            addView(volText, ctx.lp(top = 14))
            addView(volBar)
        }, ctx.lp(0, MATCH_PARENT, end = 14, weight = 1.2f))

        addView(ctx.card("Library").apply {
            val src = ctx.row()
            srcChips.forEachIndexed { i, c -> src.addView(c, ctx.lp(0, end = if (i < 3) 6 else 0, weight = 1f)) }
            addView(src, ctx.lp(top = 8))
            host.media.library.forEachIndexed { i, t ->
                val row = ctx.label("${t.title}\n${t.artist}  ·  ${MediaModel.mmss(t.seconds.toDouble())}", 14f).apply {
                    setPadding(ctx.dpi(12), ctx.dpi(9), ctx.dpi(12), ctx.dpi(9))
                    isClickable = true
                    setOnClickListener { host.media.select(i) }
                }
                rows += row
                addView(row, ctx.lp(top = 6))
            }
        }, ctx.lp(0, MATCH_PARENT, weight = 1f))
    }

    init {
        host.media.listen(::show)
        show()
    }

    private fun show() {
        val m = host.media
        val t = m.track
        cover.colors = t.colors
        cover.initials = t.title.split(' ').take(2).joinToString("") { it.take(1) }
        title.text = t.title
        artist.text = t.artist
        progress.fraction = (m.position / t.seconds).toFloat()
        posText.text = MediaModel.mmss(m.position)
        lenText.text = MediaModel.mmss(t.seconds.toDouble())
        playBtn.icon = if (m.playing) Icon.PAUSE else Icon.PLAY
        playBtn.invalidate()
        rows.forEachIndexed { i, r ->
            r.background = if (i == m.index) rounded(Pal.bg, ctx.dp(10f), ctx.dpi(1), Pal.comfort) else null
            r.setTextColor(if (i == m.index) Pal.comfort else Pal.text)
        }
    }

    override fun onState(s: VehicleState) {
        val a = s.audio ?: run { volText.text = "Audio ECU silent"; return }
        volBar.value = a.vol
        srcChips.forEachIndexed { i, c -> c.on = i == a.src }
        val extra = a.eff - a.vol
        volText.text = when {
            a.mute -> "Muted"
            a.comp && extra > 0 -> "Volume ${a.vol}  ·  amplifier ${a.eff} (+$extra for speed)"
            else -> "Volume ${a.vol}"
        }
    }
}

// =================================================================================
//  Security
// =================================================================================

class SecurityPage(host: Host) : Page(host) {
    val boundary = BoundaryView(ctx)
    private val counters = ctx.label("", 14f)
    private val qnx = ctx.label("", 13.5f, Pal.muted)
    private val log = ctx.label("", 12.5f, Pal.muted).apply { typeface = Typeface.MONOSPACE }
    private val lines = ArrayDeque<String>()

    override val root: View = ctx.row(Gravity.TOP).apply {
        addView(ctx.card("Trust boundary").apply {
            addView(boundary, ctx.lp(top = 10))
            addView(counters, ctx.lp(top = 14))
            addView(qnx, ctx.lp(top = 6))
        }, ctx.lp(0, MATCH_PARENT, end = 14, weight = 1.1f))
        addView(ctx.card("Self-test").apply {
            addView(ctx.label("These buttons make this app behave like a compromised head unit.", 13f, Pal.muted), ctx.lp(top = 6))
            val t = ctx.row()
            t.addView(Chip(ctx, "Send brake frame", Pal.critical).apply {
                setOnClickListener { host.send("RAW 100#FF00000000000000") }
            }, ctx.lp(0, end = 8, weight = 1f))
            t.addView(Chip(ctx, "Command burst", Pal.critical).apply {
                setOnClickListener { repeat(30) { host.send("AUDIO vol=${host.state?.audio?.vol ?: 12}") } }
            }, ctx.lp(0, weight = 1f))
            addView(t, ctx.lp(top = 10))
            addView(ctx.label("Replies from QNX", 13f, Pal.muted), ctx.lp(top = 18))
            addView(log, ctx.lp(top = 6))
        }, ctx.lp(0, MATCH_PARENT, weight = 1f))
    }

    fun addLog(line: String) {
        lines.addFirst(line)
        while (lines.size > 14) lines.removeLast()
        log.text = lines.joinToString("\n")
    }

    override fun onReply(line: String) {
        when {
            line.startsWith("OK ") -> boundary.flash(true, "ACCEPTED")
            line.startsWith("DENY") -> boundary.flash(false, "DENIED BY QNX")
            line.startsWith("ERR") -> boundary.flash(false, "REJECTED")
        }
        addLog(line)
    }

    override fun onConnection(connected: Boolean, info: String) {
        boundary.connected = connected
        addLog(if (connected) "connected: $info" else info)
    }

    override fun onState(s: VehicleState) {
        val b = s.bridge
        boundary.permissive = b.permissive
        counters.text = "accepted ${b.accepted}   ·   denied ${b.denied}   ·   rate-limited ${b.rateLimited}"
        val gw = s.gw
        qnx.text = buildString {
            if (gw != null) append("QNX safety path  avg %.0f µs · max %.0f µs · %d missed\n"
                .format(gw.safetyAvgUs, gw.safetyMaxUs, gw.miss))
            // alerts = distinct alerts after de-duplication; hmi = every reported violation
            s.idsAlerts?.let { append("IDS: $it alerts · ${s.idsHmi ?: 0} HMI violations reported") }
            if (b.lastDeny.isNotEmpty()) append("\nlast denial: ${b.lastDeny}")
        }
    }
}
