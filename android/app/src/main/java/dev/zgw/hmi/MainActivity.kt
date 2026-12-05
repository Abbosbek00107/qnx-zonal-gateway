package dev.zgw.hmi

import android.app.Activity
import android.app.AlertDialog
import android.os.Bundle
import android.text.InputType
import android.view.Gravity
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView

/**
 * ZGW HMI - an Android head unit that controls comfort functions through the
 * QNX trust boundary (zgw-hmi-bridge) and shows, live, what QNX allowed.
 */
class MainActivity : Activity(), BridgeClient.Listener {

    private lateinit var client: BridgeClient

    // top bar
    private lateinit var speedText: TextView
    private lateinit var connDot: View
    private lateinit var connText: TextView
    // cabin
    private lateinit var dial: CabinDial
    private lateinit var targetText: TextView
    private lateinit var fanBar: LevelBar
    private lateinit var fanText: TextView
    private lateinit var acChip: Chip
    private lateinit var recircChip: Chip
    private val modeChips = mutableListOf<Chip>()
    private lateinit var compressorText: TextView
    // audio
    private lateinit var volBar: LevelBar
    private lateinit var volText: TextView
    private lateinit var effText: TextView
    private lateinit var muteChip: Chip
    private lateinit var compChip: Chip
    private val srcChips = mutableListOf<Chip>()
    // trust boundary
    private lateinit var boundary: BoundaryView
    private lateinit var counters: TextView
    private lateinit var qnxText: TextView
    private lateinit var log: TextView
    private val logLines = ArrayDeque<String>()

    private var state: VehicleState? = null
    private var target = 22.0

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        client = BridgeClient(this)
        getPreferences(MODE_PRIVATE).let {
            client.host = it.getString("host", client.host)!!
            client.port = it.getInt("port", client.port)
        }
        setContentView(buildUi())
    }

    override fun onStart() { super.onStart(); client.start() }
    override fun onStop() { client.stop(); super.onStop() }

    // ---------------------------------------------------------------- layout

    private fun buildUi(): View {
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Pal.bg)
            setPadding(dpi(20), dpi(14), dpi(20), dpi(14))
        }
        root.addView(topBar(), LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))

        val cols = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        fun col(v: View, weight: Float, last: Boolean = false) =
            cols.addView(ScrollView(this).apply { addView(v); isVerticalScrollBarEnabled = false },
                LinearLayout.LayoutParams(0, MATCH_PARENT, weight).apply {
                    if (!last) marginEnd = dpi(14)
                })
        col(cabinCard(), 1.15f)
        col(audioCard(), 1f)
        col(boundaryCard(), 1.1f, last = true)
        root.addView(cols, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f).apply { topMargin = dpi(14) })
        return root
    }

    private fun topBar(): View = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        val titles = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            addView(label("ZGW HMI", 22f, bold = true))
            addView(label("Android head unit  ·  vehicle access only through QNX", 12.5f, Pal.muted))
        }
        addView(titles, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))

        speedText = label("-- km/h", 26f, bold = true)
        addView(speedText, LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT).apply { marginEnd = dpi(24) })

        val conn = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            background = rounded(Pal.card, dp(20f), dpi(1), Pal.cardEdge)
            setPadding(dpi(14), dpi(8), dpi(14), dpi(8))
            connDot = View(context).apply { background = rounded(Pal.warning, dp(5f)) }
            addView(connDot, LinearLayout.LayoutParams(dpi(10), dpi(10)).apply { marginEnd = dpi(8) })
            connText = label("connecting…", 13f, Pal.text)
            addView(connText)
            isClickable = true
            setOnClickListener { askTarget() }
        }
        addView(conn)
    }

    private fun cabinCard(): View = card("Cabin climate").apply {
        dial = CabinDial(context)
        addView(dial, LinearLayout.LayoutParams(MATCH_PARENT, dpi(190)).apply { topMargin = dpi(6) })

        val row = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
        }
        val minus = Chip(context, "  −  ").apply { setOnClickListener { setTarget(target - 0.5) } }
        val plus = Chip(context, "  +  ").apply { setOnClickListener { setTarget(target + 0.5) } }
        targetText = label("set --", 18f, bold = true).apply {
            gravity = Gravity.CENTER
            minWidth = dpi(110)
        }
        row.addView(minus); row.addView(targetText); row.addView(plus)
        addView(row, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))

        fanText = label("Fan", 13f, Pal.muted)
        addView(fanText, LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT).apply { topMargin = dpi(14) })
        fanBar = LevelBar(context, 7, Pal.safety, segments = true).apply {
            onPick = { client.send("HVAC fan=$it") }
        }
        addView(fanBar)

        val toggles = LinearLayout(context).apply { orientation = LinearLayout.HORIZONTAL }
        acChip = Chip(context, "A/C").apply { setOnClickListener { client.send("HVAC ac=${if (on) 0 else 1}") } }
        recircChip = Chip(context, "Recirculate").apply {
            setOnClickListener { client.send("HVAC recirc=${if (on) 0 else 1}") }
        }
        toggles.addView(acChip, wrapGap())
        toggles.addView(recircChip, wrapGap())
        addView(toggles, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dpi(10) })

        val modes = LinearLayout(context).apply { orientation = LinearLayout.HORIZONTAL }
        listOf("Face", "Feet", "Both", "Defrost").forEachIndexed { i, name ->
            val c = Chip(context, name).apply { setOnClickListener { client.send("HVAC mode=$i") } }
            modeChips += c
            modes.addView(c, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f).apply { marginEnd = dpi(6) })
        }
        addView(modes, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dpi(8) })

        compressorText = label("", 12.5f, Pal.muted)
        addView(compressorText, LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT).apply { topMargin = dpi(10) })
    }

    private fun audioCard(): View = card("Audio").apply {
        volText = label("--", 44f, bold = true)
        addView(volText, LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT).apply { topMargin = dpi(8) })
        effText = label("", 13f, Pal.muted)
        addView(effText)
        volBar = LevelBar(context, 40, Pal.comfort, segments = false).apply {
            onPick = { client.send("AUDIO vol=$it") }
        }
        addView(volBar, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dpi(10) })

        val toggles = LinearLayout(context).apply { orientation = LinearLayout.HORIZONTAL }
        muteChip = Chip(context, "Mute", Pal.comfort).apply {
            setOnClickListener { client.send("AUDIO mute=${if (on) 0 else 1}") }
        }
        compChip = Chip(context, "Speed volume", Pal.comfort).apply {
            setOnClickListener { client.send("AUDIO comp=${if (on) 0 else 1}") }
        }
        toggles.addView(muteChip, wrapGap())
        toggles.addView(compChip, wrapGap())
        addView(toggles, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dpi(14) })

        addView(label("Source", 13f, Pal.muted), LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT).apply {
            topMargin = dpi(16)
        })
        val srcRow = LinearLayout(context).apply { orientation = LinearLayout.HORIZONTAL }
        listOf("FM", "Bluetooth", "USB", "AUX").forEachIndexed { i, name ->
            val c = Chip(context, name, Pal.comfort).apply { setOnClickListener { client.send("AUDIO src=$i") } }
            srcChips += c
            srcRow.addView(c, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f).apply { marginEnd = dpi(6) })
        }
        addView(srcRow, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dpi(6) })
    }

    private fun boundaryCard(): View = card("Trust boundary").apply {
        boundary = BoundaryView(context)
        addView(boundary, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dpi(10) })

        counters = label("", 13f, Pal.text)
        addView(counters, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dpi(12) })
        qnxText = label("", 13f, Pal.muted)
        addView(qnxText, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dpi(4) })

        addView(label("Security self-test (acts like a compromised app)", 12.5f, Pal.muted),
            LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT).apply { topMargin = dpi(14) })
        val tests = LinearLayout(context).apply { orientation = LinearLayout.HORIZONTAL }
        tests.addView(Chip(context, "Send brake frame", Pal.critical).apply {
            setOnClickListener { client.send("RAW 100#FF00000000000000") }
        }, wrapGap())
        tests.addView(Chip(context, "Command burst", Pal.critical).apply {
            setOnClickListener { repeat(30) { client.send("AUDIO vol=${(state?.audio?.vol ?: 12)}") } }
        }, wrapGap())
        addView(tests, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dpi(6) })

        log = label("", 12f, Pal.muted).apply { typeface = android.graphics.Typeface.MONOSPACE }
        addView(log, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dpi(12) })
    }

    private fun wrapGap() = LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT).apply { marginEnd = dpi(8) }

    // ---------------------------------------------------------------- actions

    private fun setTarget(t: Double) {
        target = t.coerceIn(16.0, 30.0)
        targetText.text = "set %.1f°".format(target)
        client.send("HVAC temp=%.1f".format(java.util.Locale.US, target))
    }

    private fun askTarget() {
        val input = EditText(this).apply {
            setText("${client.host}:${client.port}")
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI
        }
        AlertDialog.Builder(this)
            .setTitle("QNX bridge address")
            .setMessage("Emulator: 10.0.2.2:29540  ·  device: <PC address>:29540")
            .setView(input)
            .setPositiveButton("Connect") { _, _ ->
                val parts = input.text.toString().trim().split(":")
                client.host = parts[0]
                client.port = parts.getOrNull(1)?.toIntOrNull() ?: 29540
                getPreferences(MODE_PRIVATE).edit()
                    .putString("host", client.host).putInt("port", client.port).apply()
                client.reconnect()
            }
            .setNegativeButton("Cancel", null)
            .show()
    }

    // ---------------------------------------------------------------- bridge callbacks

    override fun onConnection(connected: Boolean, info: String) {
        connDot.background = rounded(if (connected) Pal.good else Pal.critical, dp(5f))
        connText.text = if (connected) "QNX bridge · ${client.host}" else "offline · tap to set address"
        boundary.connected = connected
        addLog(if (connected) "connected: $info" else info)
    }

    override fun onReply(line: String) {
        when {
            line.startsWith("OK ") -> boundary.flash(true, "ACCEPTED")
            line.startsWith("DENY") -> boundary.flash(false, "DENIED BY QNX")
            line.startsWith("ERR") -> boundary.flash(false, "REJECTED")
        }
        addLog(line)
    }

    override fun onState(state: VehicleState) {
        val s = state
        this.state = s
        speedText.text = s.speed?.let { "%.0f km/h".format(it) } ?: "-- km/h"

        val h = s.hvac
        dial.cabin = h?.cabin
        dial.target = h?.target
        dial.invalidate()
        if (h != null) {
            target = h.target
            targetText.text = "set %.1f°".format(h.target)
            fanBar.value = h.fan
            fanText.text = "Fan  ${h.fan}/7"
            acChip.on = h.ac
            recircChip.on = h.recirc
            modeChips.forEachIndexed { i, c -> c.on = i == h.mode }
            compressorText.text = if (h.compressorW > 0) "Compressor ${h.compressorW} W" else "Compressor off"
        } else {
            targetText.text = "set --"
            compressorText.text = "HVAC ECU silent"
        }

        val a = s.audio
        if (a != null) {
            volText.text = if (a.mute) "muted" else a.vol.toString()
            volBar.value = a.vol
            val extra = a.eff - a.vol
            effText.text = when {
                a.mute -> "amplifier output 0"
                a.comp && extra > 0 -> "amplifier ${a.eff}  (+$extra for speed)"
                a.comp && s.speed == null -> "speed unavailable · compensation paused"
                else -> "amplifier ${a.eff}"
            }
            muteChip.on = a.mute
            compChip.on = a.comp
            srcChips.forEachIndexed { i, c -> c.on = i == a.src }
        } else {
            volText.text = "--"
            effText.text = "audio ECU silent"
        }

        val b = s.bridge
        boundary.permissive = b.permissive
        counters.text = "accepted ${b.accepted}   ·   denied ${b.denied}   ·   rate-limited ${b.rateLimited}"
        val gw = s.gw
        qnxText.text = buildString {
            if (gw != null) append("QNX safety path  avg %.0f µs · max %.0f µs · %d missed\n"
                .format(gw.safetyAvgUs, gw.safetyMaxUs, gw.miss))
            // alerts = distinct alerts after de-duplication; hmi = every reported violation
            s.idsAlerts?.let { append("IDS: $it alerts · ${s.idsHmi ?: 0} HMI violations reported") }
            if (b.lastDeny.isNotEmpty()) append("\nlast denial: ${b.lastDeny}")
        }
    }

    private fun addLog(line: String) {
        logLines.addFirst(line)
        while (logLines.size > 6) logLines.removeLast()
        log.text = logLines.joinToString("\n")
    }
}
