package dev.zgw.hmi

import android.app.Activity
import android.app.AlertDialog
import android.content.Context
import android.graphics.drawable.GradientDrawable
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
    override val media = MediaModel { client.send(it) }

    private lateinit var pages: List<Page>
    private lateinit var status: StatusBar
    private lateinit var dock: Dock
    private var current = PAGE_HOME
    private var climateOpen = false
    private lateinit var scrim: View
    private lateinit var dim: View
    private val main = Handler(Looper.getMainLooper())

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        client = BridgeClient(this)
        getPreferences(MODE_PRIVATE).let {
            client.host = it.getString("host", client.host)!!
            client.port = it.getInt("port", client.port)
        }
        drive = DriveController { client.send(it) }
        drive.listener = { (pages[0] as HomePage).onDrive(); (pages[PAGE_DRIVE] as SettingsPage).onDrive() }
        pages = listOf(HomePage(this), SettingsPage(this), ClimatePage(this), MediaPage(this), SecurityPage(this))
        setContentView(buildUi())
        go(0)
    }

    override fun onStart() { super.onStart(); client.start(); tickClock() }
    override fun onStop() { client.stop(); main.removeCallbacksAndMessages(null); super.onStop() }
    override fun onDestroy() { client.release(); super.onDestroy() }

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
        if (climateOpen) showClimate(false) else if (current != PAGE_HOME) go(PAGE_HOME) // a launcher never leaves on Back
    }

    // ---------------------------------------------------------------- shell

    /** One window: status bar, the page, and a dock that never goes away. */
    private fun buildUi(): View {
        status = StatusBar(this) { askTarget() }
        dock = Dock(this)
        val root = column().apply {
            background = GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM,
                intArrayOf(0xFF0C1424.toInt(), Pal.bg, 0xFF07090E.toInt()))
            setPadding(dpi(22), dpi(10), dpi(22), dpi(14))
        }
        root.addView(status.root, lp(h = dpi(44)))
        val content = FrameLayout(this)
        pages.forEachIndexed { i, p ->
            if (i != PAGE_CLIMATE) content.addView(p.root, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
        }
        // the climate panel floats over the page; a tap outside closes it
        scrim = View(this).apply {
            setBackgroundColor(0x99000000.toInt())
            visibility = View.GONE
            setOnClickListener { showClimate(false) }
        }
        content.addView(scrim, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
        val panel = pages[PAGE_CLIMATE].root
        panel.visibility = View.GONE
        content.addView(panel, FrameLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT, Gravity.BOTTOM))
        root.addView(content, lp(h = 0, weight = 1f, top = 8))
        root.addView(dock.root, lp(h = dpi(72), top = 12))

        // display dimmer: the BCM on QNX decides how bright this screen is
        dim = View(this).apply { setBackgroundColor(0xFF000000.toInt()); alpha = 0f }
        return FrameLayout(this).apply {
            addView(root, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
            addView(dim, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
        }
    }

    private fun showClimate(open: Boolean) {
        if (open == climateOpen) return
        climateOpen = open
        dock.setClimate(open)
        val panel = pages[PAGE_CLIMATE].root
        scrim.visibility = if (open) View.VISIBLE else View.GONE
        if (open) {
            panel.visibility = View.VISIBLE
            panel.alpha = 0f
            panel.translationY = dp(40f)
            panel.animate().alpha(1f).translationY(0f).setDuration(180).withEndAction(null).start()
        } else {
            panel.animate().alpha(0f).translationY(dp(40f)).setDuration(140)
                .withEndAction { panel.visibility = View.GONE }.start()
        }
    }

    override fun go(page: Int) {
        if (page == PAGE_CLIMATE) { showClimate(!climateOpen); return }
        showClimate(false)
        current = page
        pages.forEachIndexed { i, p ->
            if (i != PAGE_CLIMATE) p.root.visibility = if (i == page) View.VISIBLE else View.GONE
        }
        dock.select(page)
    }

    private fun tickClock() {
        status.tick()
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
        status.onConnection(connected)
        pages.forEach { it.onConnection(connected, info) }
        val last = state
        if (!connected && last != null) { // link lost: show "no data", never the last values
            onState(last.copy(speed = null, hvac = null, audio = null, drive = null, vehicle = null,
                              tpms = null, body = null, gw = null, idsAlerts = null, idsHmi = null))
        }
    }

    override fun onReply(line: String) {
        drive.onReply(line)
        pages.forEach { it.onReply(line) }
    }

    override fun onState(state: VehicleState) {
        this.state = state
        status.onState(state)
        dock.onState(state)
        dim.alpha = state.body?.let { (10 - it.dimmer.coerceIn(1, 10)) * 0.05f } ?: 0f
        drive.onState(state.drive)
        media.onState(state.audio)
        pages.forEach { it.onState(state) }
    }
}
