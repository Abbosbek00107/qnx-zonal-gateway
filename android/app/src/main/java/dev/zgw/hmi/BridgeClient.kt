package dev.zgw.hmi

import android.os.Handler
import android.os.Looper
import org.json.JSONObject
import java.io.BufferedReader
import java.io.InputStreamReader
import java.io.OutputStream
import java.net.InetSocketAddress
import java.net.Socket
import java.util.concurrent.Executors

/**
 * TCP client for zgw-hmi-bridge on QNX (protocol: docs/hmi-bridge.md).
 *
 * One reader thread owns the socket and reconnects with back-off; writes go
 * through a single-thread executor.  All callbacks arrive on the main thread.
 */
class BridgeClient(private val listener: Listener) {

    interface Listener {
        fun onConnection(connected: Boolean, info: String)
        fun onState(state: VehicleState)
        fun onReply(line: String)
    }

    @Volatile var host = "10.0.2.2" // the emulator's alias for the development host
    @Volatile var port = 29540

    private val main = Handler(Looper.getMainLooper())
    private val writer = Executors.newSingleThreadExecutor()
    @Volatile private var socket: Socket? = null
    @Volatile private var out: OutputStream? = null
    /** The live reader thread. A stopped loop sees it is no longer current and exits. */
    @Volatile private var thread: Thread? = null

    fun start() {
        if (thread != null) return
        thread = Thread(::loop, "zgw-bridge").also { it.start() }
    }

    fun stop() {
        val t = thread ?: return
        thread = null // the old loop exits even if it is still inside connect()
        t.interrupt()
        closeSocket(socket)
    }

    /** Stop for good (activity destroyed): also ends the writer thread. */
    fun release() {
        stop()
        writer.shutdownNow()
    }

    /** Drop the current connection; the loop reconnects to the (new) host. */
    fun reconnect() = closeSocket(socket)

    fun send(line: String) {
        if (writer.isShutdown) return
        writer.execute {
            val s = socket
            val o = out
            try {
                o?.apply { write((line + "\n").toByteArray()); flush() }
                    ?: post { listener.onReply("ERR not connected") }
            } catch (e: Exception) {
                post { listener.onReply("ERR send failed: ${e.message}") }
                closeSocket(s) // only the connection that failed, never a newer one
            }
        }
    }

    private fun current() = thread === Thread.currentThread()

    private fun loop() {
        var backoff = 500L
        while (current()) {
            val s = Socket()
            try {
                s.tcpNoDelay = true
                s.connect(InetSocketAddress(host, port), 3000)
                s.soTimeout = 3000 // STATE arrives every 200 ms: silence = dead link
                if (!current()) break
                out = s.getOutputStream()
                socket = s
                send("HELLO android-${android.os.Build.MODEL.replace(' ', '_')}")
                val reader = BufferedReader(InputStreamReader(s.getInputStream()))
                backoff = 500L
                while (current()) {
                    val line = reader.readLine() ?: break
                    if (line.startsWith("STATE ")) {
                        // one malformed line is skipped, it does not drop the link
                        val st = try {
                            VehicleState.parse(JSONObject(line.substring(6)))
                        } catch (_: Exception) {
                            null
                        }
                        if (st != null) post { if (isLive(s)) listener.onState(st) }
                    } else if (line.startsWith("OK HELLO")) {
                        post { listener.onConnection(true, line.removePrefix("OK HELLO ")) }
                    } else {
                        post { listener.onReply(line) }
                    }
                }
            } catch (e: Exception) {
                if (current()) post { listener.onConnection(false, "$host:$port - ${e.message ?: "error"}") }
            } finally {
                closeSocket(s)
            }
            if (current()) {
                post { listener.onConnection(false, "reconnecting to $host:$port") }
                try { Thread.sleep(backoff) } catch (_: InterruptedException) { }
                backoff = (backoff * 2).coerceAtMost(4000L)
            }
        }
    }

    /** A STATE queued before a disconnect must not repaint the pages afterwards. */
    private fun isLive(s: Socket) = socket === s

    private fun closeSocket(s: Socket?) {
        if (s == null) return
        if (socket === s) {
            out = null
            socket = null
        }
        try { s.close() } catch (_: Exception) { }
    }

    private fun post(r: () -> Unit) { main.post(r) }
}

/** Decoded STATE line.  Null groups mean "no fresh data" - never show stale values. */
data class VehicleState(
    val speed: Double?,
    val hvac: Hvac?,
    val audio: Audio?,
    val drive: Drive?,
    val vehicle: Vehicle?,
    val tpms: DoubleArray?, // FL, FR, RL, RR in bar
    val body: Body?,
    val gw: Gateway?,
    val idsAlerts: Long?,
    val idsHmi: Long?,
    val bridge: Bridge,
) {
    data class Hvac(val cabin: Double, val target: Double, val fan: Int, val ac: Boolean,
                    val recirc: Boolean, val mode: Int, val compressorW: Int)
    data class Audio(val vol: Int, val mute: Boolean, val comp: Boolean, val src: Int,
                     val eff: Int, val bass: Int, val treble: Int,
                     /** media player in the audio ECU */
                     val track: Int, val playing: Boolean, val pos: Double)
    /** VCU_DriveMode: active mode 0 Eco / 1 Comfort / 2 Sport, result of the last request. */
    data class Drive(val mode: Int, val result: Int, val count: Int)
    data class Vehicle(val gear: String, val ready: Boolean, val soc: Double, val rangeEv: Int,
                       val rangeFuel: Int)
    /** BCM_Status: convenience settings held by the body controller on QNX. */
    data class Body(val autoLights: Boolean, val drl: Boolean, val welcome: Boolean, val ambient: Int,
                    val autoLock: Boolean, val mirrorFold: Boolean, val childLock: Boolean,
                    val locked: Boolean, val dimmer: Int,
                    /** post-crash response of the BCM: doors unlocked, hazard lights */
                    val crash: Boolean, val hazard: Boolean, val crashUs: Int)
    data class Gateway(val safetyAvgUs: Double, val safetyMaxUs: Double, val miss: Long,
                       val quarantined: Int, val firewallDrops: Long)
    data class Bridge(val accepted: Long, val denied: Long, val rateLimited: Long,
                      val clients: Int, val permissive: Boolean, val lastDeny: String)

    companion object {
        fun parse(j: JSONObject): VehicleState {
            val h = j.optJSONObject("hvac")
            val a = j.optJSONObject("audio")
            val g = j.optJSONObject("gw")
            val dr = j.optJSONObject("drive")
            val v = j.optJSONObject("vehicle")
            val t = j.optJSONArray("tpms")
            val i = j.optJSONObject("ids")
            val bo = j.optJSONObject("body")
            val b = j.getJSONObject("bridge")
            return VehicleState(
                speed = if (j.isNull("speed")) null else j.getDouble("speed"),
                hvac = h?.let {
                    Hvac(it.getDouble("cabin"), it.getDouble("target"), it.getInt("fan"),
                         it.getInt("ac") == 1, it.getInt("recirc") == 1, it.getInt("mode"),
                         it.getInt("comp_w"))
                },
                audio = a?.let {
                    Audio(it.getInt("vol"), it.getInt("mute") == 1, it.getInt("comp") == 1,
                          it.getInt("src"), it.getInt("eff"), it.getInt("bass"), it.getInt("treble"),
                          it.optInt("track"), it.optInt("playing") == 1, it.optDouble("pos", 0.0))
                },
                // only the three modes the VCU knows; anything else is treated as no data
                drive = dr?.let { Drive(it.getInt("mode"), it.getInt("result"), it.getInt("count")) }
                    ?.takeIf { it.mode in MODE_NAMES.indices },
                vehicle = v?.let {
                    Vehicle(it.getString("gear"), it.getInt("ready") == 1, it.getDouble("soc"),
                            it.getInt("range_ev"), it.getInt("range_fuel"))
                },
                tpms = t?.let { a -> DoubleArray(4) { a.getDouble(it) } },
                body = bo?.let {
                    Body(it.getInt("auto_lights") == 1, it.getInt("drl") == 1, it.getInt("welcome") == 1,
                         it.getInt("ambient"), it.getInt("auto_lock") == 1, it.getInt("mirror_fold") == 1,
                         it.getInt("child_lock") == 1, it.getInt("locked") == 1, it.getInt("dimmer"),
                         it.optInt("crash") == 1, it.optInt("hazard") == 1, it.optInt("crash_us"))
                },
                gw = g?.let {
                    Gateway(it.getDouble("safety_avg_us"), it.getDouble("safety_max_us"),
                            it.getLong("miss"), it.getInt("quarantined"), it.getLong("firewall_drops"))
                },
                idsAlerts = i?.getLong("alerts"),
                idsHmi = i?.getLong("hmi"),
                bridge = Bridge(b.getLong("accepted"), b.getLong("denied"), b.getLong("rate_limited"),
                                b.getInt("clients"), b.getInt("permissive") == 1, b.getString("last_deny")),
            )
        }
    }
}
