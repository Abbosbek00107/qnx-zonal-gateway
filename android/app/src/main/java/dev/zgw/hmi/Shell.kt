package dev.zgw.hmi

import android.content.Context
import android.os.SystemClock
import android.view.Gravity
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

const val PAGE_HOME = 0
const val PAGE_DRIVE = 1
const val PAGE_CLIMATE = 2
const val PAGE_MEDIA = 3
const val PAGE_SECURITY = 4

/** Square dock button with a centred line icon. */
class DockButton(ctx: Context, icon: Icon, onClick: () -> Unit) : FrameLayout(ctx) {
    val iconView = IconView(ctx, icon, Pal.muted)
    var accent = Pal.safety
    var active = false
        set(v) {
            field = v
            iconView.color = if (v) accent else Pal.muted
            background = if (v) rounded(Pal.bg, context.dp(16f), context.dpi(1), Pal.cardEdge) else null
        }

    init {
        addView(iconView, LayoutParams(ctx.dpi(28), ctx.dpi(28), Gravity.CENTER))
        isClickable = true
        setOnClickListener { onClick() }
        layoutParams = LinearLayout.LayoutParams(ctx.dpi(56), ctx.dpi(56)).apply { marginEnd = ctx.dpi(6) }
    }
}

/**
 * Status bar (ours, the system bars are hidden): gear, speed, what is playing,
 * electric range, IDS state, QNX link, clock.
 */
class StatusBar(private val host: Host, onLinkTap: () -> Unit) {
    private val ctx = host.ctx
    private val gears = "PRND".map { ctx.label(it.toString(), 17f, Pal.faint, bold = true).apply {
        gravity = Gravity.CENTER; minWidth = ctx.dpi(26) } }
    private val speed = ctx.label("", 17f, Pal.muted)
    private val playing = ctx.label("", 13f).apply {
        isSingleLine = true
        background = rounded(Pal.card, ctx.dp(16f), ctx.dpi(1), Pal.cardEdge)
        setPadding(ctx.dpi(14), ctx.dpi(6), ctx.dpi(14), ctx.dpi(6))
        visibility = View.INVISIBLE
        setOnClickListener { host.go(PAGE_MEDIA) }
    }
    private val range = ctx.label("--", 15f)
    private val shield = IconView(ctx, Icon.SHIELD, Pal.muted).apply { setOnClickListener { host.go(PAGE_SECURITY) } }
    private val linkDot = View(ctx).apply { background = rounded(Pal.warning, ctx.dp(5f)) }
    private val linkText = ctx.label("connecting…", 13f)
    private val clock = ctx.label("--:--", 19f, bold = true)

    val root: LinearLayout = ctx.row().apply {
        gears.forEach { addView(it) }
        addView(speed, ctx.lp(ctx.dpi(110)).apply { marginStart = ctx.dpi(14) })
        addView(View(ctx), ctx.lp(0, weight = 1f))
        addView(playing)
        addView(View(ctx), ctx.lp(0, weight = 1f))
        addView(IconView(ctx, Icon.BOLT, ModeColor.eco), LinearLayout.LayoutParams(ctx.dpi(18), ctx.dpi(18)).apply { marginEnd = ctx.dpi(6) })
        addView(range, ctx.lp(WRAP_CONTENT, end = 20))
        addView(shield, LinearLayout.LayoutParams(ctx.dpi(24), ctx.dpi(24)).apply { marginEnd = ctx.dpi(18) })
        addView(ctx.row().apply {
            background = rounded(Pal.card, ctx.dp(16f), ctx.dpi(1), Pal.cardEdge)
            setPadding(ctx.dpi(12), ctx.dpi(6), ctx.dpi(12), ctx.dpi(6))
            addView(linkDot, LinearLayout.LayoutParams(ctx.dpi(10), ctx.dpi(10)).apply { marginEnd = ctx.dpi(8) })
            addView(linkText)
            isClickable = true
            setOnClickListener { onLinkTap() }
        }, ctx.lp(WRAP_CONTENT, end = 20))
        addView(clock)
    }

    init {
        host.media.listen(::showTrack)
    }

    private fun showTrack() {
        val m = host.media
        playing.visibility = if (m.playing) View.VISIBLE else View.INVISIBLE
        playing.text = "♪  ${m.track.title}  ·  ${m.track.artist}"
    }

    fun tick() {
        clock.text = SimpleDateFormat("HH:mm", Locale.US).format(Date())
    }

    fun onConnection(connected: Boolean) {
        linkDot.background = rounded(if (connected) Pal.good else Pal.critical, ctx.dp(5f))
        linkText.text = if (connected) "QNX" else "offline"
    }

    fun onState(s: VehicleState) {
        val gear = s.vehicle?.gear
        gears.forEach { it.setTextColor(if (it.text.toString() == gear) Pal.text else Pal.faint) }
        if (s.body?.crash == true) { // the BCM's post-crash response, as on the QNX cluster
            speed.text = "CRASH · hazard on"
            speed.setTextColor(Pal.critical)
        } else {
            speed.text = s.speed?.let { "%.0f km/h".format(it) } ?: ""
            speed.setTextColor(Pal.muted)
        }
        range.text = s.vehicle?.let { "${it.rangeEv} km" } ?: "--"
        shield.color = when (s.idsAlerts) { null -> Pal.muted; 0L -> Pal.good; else -> Pal.warning }
    }
}

/**
 * The dock stays on every page: navigation on the left, the climate controls a
 * driver reaches for most in the middle, volume on the right.  Every control
 * here is a request to the HVAC or audio ECU through zgw-hmi-bridge.
 */
class Dock(private val host: Host) {
    private val ctx = host.ctx
    private val nav = mapOf(
        PAGE_HOME to DockButton(ctx, Icon.HOME) { host.go(PAGE_HOME) },
        PAGE_DRIVE to DockButton(ctx, Icon.DRIVE) { host.go(PAGE_DRIVE) },
        PAGE_MEDIA to DockButton(ctx, Icon.MEDIA) { host.go(PAGE_MEDIA) },
        PAGE_SECURITY to DockButton(ctx, Icon.SHIELD) { host.go(PAGE_SECURITY) },
        PAGE_CLIMATE to DockButton(ctx, Icon.CLIMATE) { host.go(PAGE_CLIMATE) },
    )
    private val tempText = ctx.label("--", 26f, bold = true).apply { gravity = Gravity.CENTER }
    private val fanText = ctx.label("", 14f, Pal.muted)
    private val acText = ctx.label("A/C", 15f, Pal.muted, bold = true).apply {
        gravity = Gravity.CENTER
        isClickable = true
        setOnClickListener { host.send("HVAC ac=${if (host.state?.hvac?.ac == true) 0 else 1}") }
    }
    private val defrost = DockButton(ctx, Icon.DEFROST) {
        host.send("HVAC mode=${if (host.state?.hvac?.mode == 3) 0 else 3}")
    }.apply { accent = Pal.comfort }
    private val mute = DockButton(ctx, Icon.VOLUME) {
        host.send("AUDIO mute=${if (host.state?.audio?.mute == true) 0 else 1}")
    }
    private val volText = ctx.label("--", 20f, bold = true).apply { gravity = Gravity.CENTER }

    private var target = 22.0
    private var volume = 12
    private var holdTemp = 0L   // ignore STATE briefly after a tap, so fast taps add up
    private var holdVol = 0L

    val root: LinearLayout = ctx.row().apply {
        background = rounded(Pal.card, ctx.dp(26f), ctx.dpi(1), Pal.cardEdge)
        setPadding(ctx.dpi(16), 0, ctx.dpi(16), 0)
        listOf(PAGE_HOME, PAGE_DRIVE, PAGE_MEDIA, PAGE_SECURITY).forEach { addView(nav[it]) }
        addView(divider())
        addView(View(ctx), ctx.lp(0, weight = 1f))

        addView(DockButton(ctx, Icon.MINUS) { setTarget(target - 0.5) })
        addView(tempText, ctx.lp(ctx.dpi(104), end = 6))
        addView(DockButton(ctx, Icon.PLUS) { setTarget(target + 0.5) })
        addView(View(ctx), LinearLayout.LayoutParams(ctx.dpi(22), 1))
        addView(nav[PAGE_CLIMATE])
        addView(fanText, ctx.lp(ctx.dpi(44), end = 10))
        addView(acText, LinearLayout.LayoutParams(ctx.dpi(64), ctx.dpi(56)).apply { marginEnd = ctx.dpi(6) })
        addView(defrost)

        addView(View(ctx), ctx.lp(0, weight = 1f))
        addView(divider())
        addView(mute)
        addView(DockButton(ctx, Icon.MINUS) { setVolume(volume - 1) })
        addView(volText, ctx.lp(ctx.dpi(48), end = 6))
        addView(DockButton(ctx, Icon.PLUS) { setVolume(volume + 1) }.apply {
            (layoutParams as LinearLayout.LayoutParams).marginEnd = 0
        })
    }

    private fun divider() = View(ctx).apply {
        setBackgroundColor(Pal.faint)
        layoutParams = LinearLayout.LayoutParams(ctx.dpi(1), ctx.dpi(30)).apply {
            marginStart = ctx.dpi(10); marginEnd = ctx.dpi(16)
        }
    }

    private fun setTarget(t: Double) {
        if (host.state?.hvac == null) return
        target = t.coerceIn(16.0, 30.0)
        holdTemp = SystemClock.uptimeMillis() + 900
        tempText.text = "%.1f°".format(target)
        host.send("HVAC temp=%.1f".format(Locale.US, target))
    }

    private fun setVolume(v: Int) {
        if (host.state?.audio == null) return
        volume = v.coerceIn(0, 40)
        holdVol = SystemClock.uptimeMillis() + 900
        volText.text = "$volume"
        host.send("AUDIO vol=$volume")
    }

    fun select(page: Int) = nav.forEach { (i, b) -> if (i != PAGE_CLIMATE) b.active = i == page }

    fun setClimate(open: Boolean) { nav.getValue(PAGE_CLIMATE).active = open }

    fun onState(s: VehicleState) {
        val now = SystemClock.uptimeMillis()
        val h = s.hvac
        if (h != null) {
            if (now > holdTemp) { target = h.target; tempText.text = "%.1f°".format(h.target) }
            fanText.text = "${h.fan}/7"
            acText.setTextColor(if (h.ac) Pal.safety else Pal.muted)
            defrost.active = h.mode == 3
        } else {
            tempText.text = "--"
            fanText.text = ""
            acText.setTextColor(Pal.faint)
            defrost.active = false
        }
        val a = s.audio
        if (a != null) {
            if (now > holdVol) { volume = a.vol; volText.text = "${a.vol}" }
            mute.accent = Pal.critical
            mute.active = a.mute
        } else {
            volText.text = "--"
            mute.active = false
        }
    }
}
