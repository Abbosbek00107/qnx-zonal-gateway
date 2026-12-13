package dev.zgw.hmi

import android.os.Handler
import android.os.Looper

/**
 * Tracks one drive-mode request through the zonal chain.
 *
 *   OK DRIVE from the bridge      -> stage 1 passed (bridge)
 *   VCU request counter changes   -> the gateway forwarded it (stage 2) and the
 *                                    VCU answered: accepted (3) or refused at 3
 *   OK but no VCU answer in 1.5 s -> dropped by the gateway (refused at 2)
 *   ERR / DENY from the bridge    -> refused at 1
 */
class DriveController(private val send: (String) -> Unit) {
    data class Status(val text: String, val ok: Boolean?, val reached: Int, val refusedAt: Int)

    var pendingMode: Int? = null
        private set
    var status: Status? = null
        private set
    var listener: (() -> Unit)? = null

    private val main = Handler(Looper.getMainLooper())
    private var countBefore = -1 // VCU request counter before our request, -1 = not seen yet
    private var bridgeOk = false
    private var lastDrive: VehicleState.Drive? = null

    fun request(mode: Int) {
        if (pendingMode != null) return // one request at a time
        pendingMode = mode
        countBefore = lastDrive?.count ?: -1
        bridgeOk = false
        status = Status("Asking for ${MODE_NAMES[mode]}…", null, 0, -1)
        listener?.invoke()
        send("DRIVE mode=${MODE_NAMES[mode].lowercase()}")
        main.postDelayed(timeout, 1500)
    }

    private val timeout = Runnable {
        if (pendingMode == null) return@Runnable
        finish(if (bridgeOk) Status("Dropped by the gateway (request route limit)", false, 1, 2)
               else Status("No answer from QNX", false, 0, 1))
    }

    fun onReply(line: String) {
        if (pendingMode == null) return
        when {
            line.startsWith("OK DRIVE") -> bridgeOk = true
            line.startsWith("ERR DRIVE") || line.startsWith("DENY") ->
                finish(Status("Refused by zgw-hmi-bridge: ${line.substringAfter(' ')}", false, 0, 1))
        }
    }

    fun onState(d: VehicleState.Drive?) {
        lastDrive = d
        val want = pendingMode ?: return
        if (d == null) return
        if (countBefore < 0) { // no drive data when we asked: this is the baseline, not the answer
            countBefore = d.count
            return
        }
        if (d.count == countBefore) return
        finish(when (d.result) {
            1 -> Status("${MODE_NAMES[d.mode]} accepted by the VCU", true, 3, -1)
            2 -> Status("Refused by the VCU: vehicle not READY", false, 2, 3)
            3 -> Status("Refused by the VCU: battery too low for ${MODE_NAMES[want]}", false, 2, 3)
            4 -> Status("Refused by the VCU: ABS is braking", false, 2, 3)
            else -> Status("VCU answered (${d.result})", false, 2, 3)
        })
    }

    private fun finish(s: Status) {
        main.removeCallbacks(timeout)
        pendingMode = null
        status = s
        listener?.invoke()
    }
}

/**
 * Media player mirror.  The player itself runs in the audio ECU on QNX: track,
 * play/pause and position come from AUDIO_Status (STATE "audio"), and the
 * buttons only send MEDIA commands through the bridge.  The library (titles,
 * cover colours) is head-unit metadata; the ECU knows the same six tracks by
 * index and length.
 */
class MediaModel(private val send: (String) -> Unit) {
    data class Track(val title: String, val artist: String, val seconds: Int, val colors: IntArray)

    val library = listOf(
        Track("Low Latency", "Northbound Signals", 222, intArrayOf(0xFF1F6FEB.toInt(), 0xFF0A2540.toInt())),
        Track("Priority Sixty", "The Microkernels", 245, intArrayOf(0xFFE76624.toInt(), 0xFF5A1A0A.toInt())),
        Track("Quiet Bus", "Lena Arcos", 198, intArrayOf(0xFF2FBF71.toInt(), 0xFF0B3B2A.toInt())),
        Track("Zonal Lines", "Static Harbor", 271, intArrayOf(0xFF8B5CF6.toInt(), 0xFF24124A.toInt())),
        Track("Heartbeat Pulse", "The Microkernels", 178, intArrayOf(0xFFDC3C3D.toInt(), 0xFF3D0D12.toInt())),
        Track("Night Cycle", "Northbound Signals", 312, intArrayOf(0xFF14B8A6.toInt(), 0xFF07302C.toInt())),
    )
    var index = 0
        private set
    var playing = false
        private set
    var position = 0.0 // seconds, as reported by the ECU
        private set
    /** false while the audio ECU is silent: the player shows nothing it cannot confirm. */
    var online = false
        private set
    val track get() = library[index]
    private val listeners = mutableListOf<() -> Unit>()

    fun listen(l: () -> Unit) { listeners += l }
    private fun changed() = listeners.forEach { it() }

    fun toggle() = send("MEDIA toggle")
    fun select(i: Int) = send("MEDIA track=${i.mod(library.size)}")
    fun next() = send("MEDIA next")
    fun prev() = send("MEDIA prev")

    fun onState(a: VehicleState.Audio?) {
        val on = a != null
        val i = a?.track?.coerceIn(0, library.size - 1) ?: index
        val p = a?.playing ?: false
        val pos = a?.pos ?: position
        if (on == online && i == index && p == playing && pos == position) return
        online = on; index = i; playing = p; position = pos
        changed()
    }

    companion object {
        fun mmss(s: Double) = "%d:%02d".format(s.toInt() / 60, s.toInt() % 60)
    }
}
