package dev.zgw.hmi

import android.app.Activity
import android.app.AlertDialog
import android.content.Context
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.text.InputType
import android.view.Gravity
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * ZGW HMI - an Android head unit (launcher) that controls comfort functions and
 * requests the drive mode through the QNX trust boundary (zgw-hmi-bridge), and
 * shows live what QNX allowed.
 */
class MainActivity : Activity(), BridgeClient.Listener, Host {

    private lateinit var client: BridgeClient
    override val ctx: Context get() = this
    override var state: VehicleState? = null
        private set
    override lateinit var drive: DriveController
    override val media = MediaModel()

    private lateinit var pages: List<Page>
    private lateinit var navItems: List<Pair<IconView, TextView>>
    private lateinit var navBoxes: List<LinearLayout>
    private lateinit var title: TextView
    private lateinit var speedText: TextView
    private lateinit var clockText: TextView
    private lateinit var connDot: View
    private lateinit var connText: TextView
    private var current = 0
    private val main = Handler(Looper.getMainLooper())

    private val titles = listOf("Home", "Drive", "Climate", "Media", "Security")
    private val icons = listOf(Icon.HOME, Icon.DRIVE, Icon.CLIMATE, Icon.MEDIA, Icon.SHIELD)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        client = BridgeClient(this)
        getPreferences(MODE_PRIVATE).let {
            client.host = it.getString("host", client.host)!!
            client.port = it.getInt("port", client.port)
        }
        drive = DriveController { client.send(it) }
        drive.listener = { (pages[0] as HomePage).onDrive(); (pages[1] as DrivePage).onDrive() }
        pages = listOf(HomePage(this), DrivePage(this), ClimatePage(this), MediaPage(this), SecurityPage(this))
        setContentView(buildUi())
        go(0)
    }

    override fun onStart() { super.onStart(); client.start(); tickClock() }
    override fun onStop() { client.stop(); main.removeCallbacksAndMessages(null); super.onStop() }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) immersive()
    }

    /** Full screen: our own status bar and navigation replace the system bars. */
    private fun immersive() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.setDecorFitsSystemWindows(false)
            window.insetsController?.apply {
                hide(WindowInsets.Type.systemBars())
                systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            }
        } else {
            @Suppress("DEPRECATION")
            window.decorView.systemUiVisibility = (View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
                View.SYSTEM_UI_FLAG_FULLSCREEN or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or
                View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN or View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION)
        }
    }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        if (current != 0) go(0) // a launcher never leaves on Back
    }

    // ---------------------------------------------------------------- shell

    private fun buildUi(): View {
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setBackgroundColor(Pal.bg)
        }
        root.addView(navRail(), LinearLayout.LayoutParams(dpi(92), MATCH_PARENT))

        val right = column().apply { setPadding(dpi(8), dpi(12), dpi(20), dpi(16)) }
        right.addView(topBar(), lp())
        val content = FrameLayout(this)
        pages.forEach { content.addView(it.root, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT)) }
        right.addView(content, lp(h = 0, weight = 1f, top = 14))
        root.addView(right, LinearLayout.LayoutParams(0, MATCH_PARENT, 1f))
        return root
    }

    private fun navRail(): View = column().apply {
        gravity = Gravity.CENTER_HORIZONTAL
        setPadding(0, dpi(18), 0, dpi(18))
        addView(IconView(context, Icon.SHIELD, Pal.safety), LinearLayout.LayoutParams(dpi(34), dpi(34)))
        addView(label("ZGW", 11f, Pal.muted, bold = true).apply { letterSpacing = 0.2f }, lp(WRAP_CONTENT, top = 2))
        val items = mutableListOf<Pair<IconView, TextView>>()
        val boxes = mutableListOf<LinearLayout>()
        val list = column().apply { gravity = Gravity.CENTER_HORIZONTAL }
        titles.forEachIndexed { i, t ->
            val icon = IconView(context, icons[i])
            val text = label(t, 11.5f, Pal.muted)
            val box = column().apply {
                gravity = Gravity.CENTER
                setPadding(0, dpi(10), 0, dpi(8))
                isClickable = true
                setOnClickListener { go(i) }
                addView(icon, LinearLayout.LayoutParams(dpi(30), dpi(30)))
                addView(text, lp(WRAP_CONTENT, top = 4))
            }
            items += icon to text
            boxes += box
            list.addView(box, LinearLayout.LayoutParams(dpi(74), WRAP_CONTENT).apply { topMargin = dpi(10) })
        }
        navItems = items
        navBoxes = boxes
        addView(View(context), lp(h = 0, weight = 1f))
        addView(list, lp(WRAP_CONTENT))
        addView(View(context), lp(h = 0, weight = 1f))
    }

    private fun topBar(): View = row().apply {
        title = label("Home", 24f, bold = true)
        addView(title, lp(0, weight = 1f))
        speedText = label("", 20f, bold = true)
        addView(speedText, lp(WRAP_CONTENT, end = 22))
        clockText = label("--:--", 20f)
        addView(clockText, lp(WRAP_CONTENT, end = 22))
        val conn = row().apply {
            background = rounded(Pal.card, dp(20f), dpi(1), Pal.cardEdge)
            setPadding(dpi(14), dpi(8), dpi(14), dpi(8))
            connDot = View(context).apply { background = rounded(Pal.warning, dp(5f)) }
            addView(connDot, LinearLayout.LayoutParams(dpi(10), dpi(10)).apply { marginEnd = dpi(8) })
            connText = label("connecting…", 13f)
            addView(connText)
            isClickable = true
            setOnClickListener { askTarget() }
        }
        addView(conn)
    }

    override fun go(page: Int) {
        current = page
        pages.forEachIndexed { i, p -> p.root.visibility = if (i == page) View.VISIBLE else View.GONE }
        navItems.forEachIndexed { i, (icon, text) ->
            val on = i == page
            icon.color = if (on) Pal.safety else Pal.muted
            text.setTextColor(if (on) Pal.text else Pal.muted)
            navBoxes[i].background = if (on) rounded(Pal.card, dp(16f), dpi(1), Pal.cardEdge) else null
        }
        title.text = titles[page]
    }

    private fun tickClock() {
        clockText.text = SimpleDateFormat("HH:mm", Locale.US).format(Date())
        main.postDelayed(::tickClock, 15_000)
    }

    override fun send(line: String) = client.send(line)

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
        connText.text = if (connected) "QNX" else "offline"
        pages.forEach { it.onConnection(connected, info) }
    }

    override fun onReply(line: String) {
        drive.onReply(line)
        pages.forEach { it.onReply(line) }
    }

    override fun onState(state: VehicleState) {
        this.state = state
        speedText.text = state.speed?.let { "%.0f km/h".format(it) } ?: "-- km/h"
        drive.onState(state.drive)
        pages.forEach { it.onState(state) }
    }
}
