package dev.zgw.hmi

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.SurfaceTexture
import android.graphics.Typeface
import android.opengl.EGL14
import android.opengl.EGLConfig
import android.opengl.EGLContext
import android.opengl.EGLDisplay
import android.opengl.EGLSurface
import android.opengl.GLES20
import android.opengl.Matrix
import android.os.SystemClock
import android.view.MotionEvent
import android.view.TextureView
import android.view.View
import android.widget.FrameLayout
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.FloatBuffer
import java.nio.ShortBuffer
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.max
import kotlin.math.min
import kotlin.math.pow
import kotlin.math.sign
import kotlin.math.sin
import kotlin.math.sqrt

/**
 * The home-screen hero in 3D: a generic electric crossover, modelled in code
 * (no OEM artwork, no downloaded model) and drawn with OpenGL ES 2.0.
 *
 * The body is lofted from cross-sections along the car: a side profile (roof,
 * bonnet, wheel arches), a plan view and a rounded section that narrows above
 * the belt line into the glasshouse.  Real proportions: 4.6 m long, 1.88 m
 * wide, 1.62 m high, 2.8 m wheelbase, 19-inch wheels.
 *
 * What QNX reports drives the model: the daytime running lights follow the
 * BCM, and the sill light and the floor glow take the drive-mode colour.
 * Details: closed wheel wells, door and tailgate shut lines and handles,
 * bonnet lines, plates, grille, shoulder crease, and - it is a plug-in hybrid -
 * a charge port flap on the left and a fuel filler cap on the right.  Frames are drawn only when
 * something changes.  Drag to turn the car; it settles back after a
 * few seconds.  If OpenGL ES is not available the flat drawing is used instead.
 */
class Car3DView(ctx: Context) : FrameLayout(ctx) {
    var accent = Pal.safety
        set(v) { if (field != v) { field = v; renderer.accent = v; renderer.wake() } }
    var tpms: DoubleArray? = null
        set(v) { field = v; labels.invalidate(); fallback?.tpms = v }
    var drl = true
        set(v) { if (field != v) { field = v; renderer.head = if (v) 1f else 0f; renderer.wake() } }

    private val renderer = CarRenderer()
    private val texture = TextureView(ctx)
    private var fallback: HeroCarView? = null
    private val density = resources.displayMetrics.density

    /** Tyre pressures under the two wheels on the side facing us. */
    private val labels = object : View(ctx) {
        private val big = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            textAlign = Paint.Align.CENTER; color = Pal.text; textSize = 17 * density
            typeface = Typeface.create(Typeface.DEFAULT, Typeface.BOLD)
        }
        private val small = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            textAlign = Paint.Align.CENTER; color = Pal.muted; textSize = 11 * density; letterSpacing = 0.1f
        }
        private val pt = FloatArray(2)

        override fun onDraw(c: Canvas) {
            if (fallback != null) return
            // positions come from the frame on screen, so text and wheels never drift apart
            val lp = renderer.labelPos
            if (lp[4] == 0f) return
            if (abs(lp[0] - lp[2]) * width < 150 * density) return
            val left = lp[5] > 0f
            val near = if (left) intArrayOf(0, 2) else intArrayOf(1, 3)
            for ((k, w) in near.withIndex()) {
                pt[0] = lp[k * 2] * width; pt[1] = lp[k * 2 + 1] * height
                val bar = tpms?.getOrNull(w)
                c.drawText(bar?.let { "%.1f bar".format(it) } ?: "-- bar", pt[0], pt[1] + 20 * density, big)
                c.drawText(if (k == 0) "FRONT" else "REAR", pt[0], pt[1] + 36 * density, small)
            }
        }
    }

    init {
        texture.isOpaque = false
        texture.surfaceTextureListener = renderer
        renderer.onFrame = { labels.postInvalidateOnAnimation() }
        renderer.onFail = { post(::useFallback) }
        addView(texture, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT))
        addView(labels, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT))
    }

    override fun onVisibilityAggregated(isVisible: Boolean) {
        super.onVisibilityAggregated(isVisible)
        renderer.visible = isVisible
        renderer.wake()
    }

    private fun useFallback() {
        if (fallback != null) return
        removeView(texture)
        fallback = HeroCarView(context).also {
            it.accent = accent; it.tpms = tpms
            addView(it, 0, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT))
        }
    }

    private var lastX = 0f
    private var lastY = 0f

    override fun onTouchEvent(e: MotionEvent): Boolean {
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> { lastX = e.x; lastY = e.y; renderer.grab(true) }
            MotionEvent.ACTION_MOVE -> {
                renderer.turn((e.x - lastX) / width * 260f, (e.y - lastY) / height * 40f)
                lastX = e.x; lastY = e.y
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> renderer.grab(false)
        }
        return true
    }

    companion object {
        const val FRONT_AXLE = 1.35f
        const val REAR_AXLE = -1.45f
        const val WHEEL_R = 0.36f
        const val TRACK_HALF = 0.77f
    }
}

// =================================================================================
//  Geometry
// =================================================================================

/** Interleaved vertices: position 3, normal 3, colour 3, material 2 (reflect, emissive kind). */
private class Mesh {
    val v = ArrayList<Float>()
    val idx = ArrayList<Short>()
    val count get() = v.size / STRIDE

    fun vert(x: Float, y: Float, z: Float, c: FloatArray, refl: Float, em: Float): Int {
        v += x; v += y; v += z; v += 0f; v += 0f; v += 0f
        v += c[0]; v += c[1]; v += c[2]; v += refl; v += em
        return count - 1
    }

    fun quad(a: Int, b: Int, c: Int, d: Int) { tri(a, b, c); tri(a, c, d) }
    fun tri(a: Int, b: Int, c: Int) { idx += a.toShort(); idx += b.toShort(); idx += c.toShort() }

    /** Smooth normals from the faces around each vertex. */
    fun normals() {
        val n = FloatArray(count * 3)
        for (t in idx.indices step 3) {
            val a = idx[t].toInt() and 0xFFFF; val b = idx[t + 1].toInt() and 0xFFFF; val c = idx[t + 2].toInt() and 0xFFFF
            val ux = v[b * STRIDE] - v[a * STRIDE]; val uy = v[b * STRIDE + 1] - v[a * STRIDE + 1]; val uz = v[b * STRIDE + 2] - v[a * STRIDE + 2]
            val wx = v[c * STRIDE] - v[a * STRIDE]; val wy = v[c * STRIDE + 1] - v[a * STRIDE + 1]; val wz = v[c * STRIDE + 2] - v[a * STRIDE + 2]
            val nx = uy * wz - uz * wy; val ny = uz * wx - ux * wz; val nz = ux * wy - uy * wx
            for (i in intArrayOf(a, b, c)) { n[i * 3] += nx; n[i * 3 + 1] += ny; n[i * 3 + 2] += nz }
        }
        for (i in 0 until count) {
            val l = sqrt(n[i * 3] * n[i * 3] + n[i * 3 + 1] * n[i * 3 + 1] + n[i * 3 + 2] * n[i * 3 + 2]).coerceAtLeast(1e-9f)
            v[i * STRIDE + 3] = n[i * 3] / l; v[i * STRIDE + 4] = n[i * 3 + 1] / l; v[i * STRIDE + 5] = n[i * 3 + 2] / l
        }
    }

    companion object { const val STRIDE = 11 }
}

private object Model {
    const val EM_NONE = 0f
    const val EM_HEAD = 1f
    const val EM_TAIL = 2f
    const val EM_ACCENT = 3f
    const val EM_BODY = -1f

    private val PAINT = floatArrayOf(0.06f, 0.14f, 0.34f)
    private val GLASS = floatArrayOf(0.035f, 0.04f, 0.05f)
    private val TRIM = floatArrayOf(0.05f, 0.05f, 0.055f)
    private val SEAM = floatArrayOf(0.30f, 0.31f, 0.33f)
    private val LAMP = floatArrayOf(0.20f, 0.21f, 0.23f)
    private val TAIL = floatArrayOf(0.35f, 0.04f, 0.04f)
    private val RUBBER = floatArrayOf(0.045f, 0.045f, 0.05f)
    private val ALLOY = floatArrayOf(0.72f, 0.74f, 0.77f)
    private val DISC = floatArrayOf(0.10f, 0.10f, 0.11f)

    private const val LEN_HALF = 2.30f
    const val ARCH_R = 0.475f
    const val ARCH_Z = 0.32f

    private fun smooth(a: Float, b: Float, x: Float): Float {
        val t = ((x - a) / (b - a)).coerceIn(0f, 1f)
        return t * t * (3 - 2 * t)
    }

    /** Monotone cubic through the side-profile points (no overshoot). */
    private class Profile(private val xs: FloatArray, private val ys: FloatArray) {
        private val m = FloatArray(xs.size)
        init {
            val n = xs.size
            val d = FloatArray(n - 1) { (ys[it + 1] - ys[it]) / (xs[it + 1] - xs[it]) }
            m[0] = d[0]; m[n - 1] = d[n - 2]
            for (i in 1 until n - 1) m[i] = if (d[i - 1] * d[i] <= 0) 0f else (d[i - 1] + d[i]) / 2
            for (i in 0 until n - 1) {
                if (d[i] == 0f) { m[i] = 0f; m[i + 1] = 0f; continue }
                val a = m[i] / d[i]; val b = m[i + 1] / d[i]; val s = a * a + b * b
                if (s > 9) { val t = 3 / sqrt(s); m[i] = t * a * d[i]; m[i + 1] = t * b * d[i] }
            }
        }
        fun at(x: Float): Float {
            if (x <= xs[0]) return ys[0]
            if (x >= xs.last()) return ys.last()
            var i = 0
            while (x > xs[i + 1]) i++
            val h = xs[i + 1] - xs[i]; val t = (x - xs[i]) / h
            val t2 = t * t; val t3 = t2 * t
            return (2 * t3 - 3 * t2 + 1) * ys[i] + (t3 - 2 * t2 + t) * h * m[i] +
                (-2 * t3 + 3 * t2) * ys[i + 1] + (t3 - t2) * h * m[i + 1]
        }
    }

    // roof line, rear to front
    private val top = Profile(
        floatArrayOf(-2.30f, -2.18f, -1.98f, -1.40f, -0.45f, 0.22f, 1.00f, 1.40f, 2.04f, 2.24f, 2.30f),
        floatArrayOf(0.96f, 1.09f, 1.19f, 1.49f, 1.585f, 1.555f, 1.03f, 0.97f, 0.88f, 0.79f, 0.64f))

    private fun bottom(x: Float): Float {
        var z = ARCH_Z - 0.06f + 0.10f * smooth(2.10f, 2.30f, x) + 0.10f * smooth(-2.10f, -2.30f, x)
        for (a in floatArrayOf(Car3DView.FRONT_AXLE, Car3DView.REAR_AXLE)) {
            val dx = x - a
            if (abs(dx) < ARCH_R) z = max(z, ARCH_Z + sqrt(ARCH_R * ARCH_R - dx * dx))
        }
        return z
    }

    private fun belt(x: Float) = 0.97f + 0.07f * smooth(1.0f, -2.0f, x)

    private fun halfWidth(x: Float): Float {
        val xn = min(abs(x) / LEN_HALF, 1f)
        // bumper corners wrap round to nearly full width, so the tyres hide behind them
        val pe = 8f
        var w = 0.945f * (1 - xn.pow(pe)).coerceAtLeast(0f).pow(1 / pe)
        for (a in floatArrayOf(Car3DView.FRONT_AXLE, Car3DView.REAR_AXLE)) {
            w *= 1 + 0.03f * kotlin.math.exp(-((x - a) / 0.85f).pow(2))   // soft wheel-arch shoulders
        }
        return w
    }

    fun body(): Mesh {
        val m = Mesh()
        val stations = 300
        val k = 64                                   // points on one half of a section
        val ring = 2 * k - 2
        val half = Array(k) { FloatArray(2) }
        val dense = 320
        val ys = FloatArray(dense); val zs = FloatArray(dense); val acc = FloatArray(dense)
        for (i in 0 until stations) {
            val u = i / (stations - 1f)
            val x = -LEN_HALF + 2 * LEN_HALF * (0.5f - 0.5f * cos(PI.toFloat() * u))
            val zb = bottom(x); val zt = top.at(x); val w = halfWidth(x)
            val mid = (zb + zt) / 2; val hh = (zt - zb) / 2
            val belt = belt(x)
            val roofRatio = 0.76f
            // dense half-section from bottom centre round the left side to top centre
            for (j in 0 until dense) {
                val th = -PI.toFloat() / 2 + PI.toFloat() * j / (dense - 1)
                val c = cos(th); val s = sin(th)
                val y0 = abs(c).pow(2f / 5f)
                val z0 = sign(s) * abs(s).pow(2f / 7f)
                val z = mid + z0 * hh
                val taper = 1 - (1 - roofRatio) * smooth(belt - 0.02f, belt + 0.50f, z)
                ys[j] = w * y0 * taper; zs[j] = z
                acc[j] = if (j == 0) 0f else acc[j - 1] + sqrt((ys[j] - ys[j - 1]).pow(2) + (zs[j] - zs[j - 1]).pow(2))
            }
            var q = 0
            for (j in 0 until k) {                   // resample by arc length
                val target = acc.last() * j / (k - 1)
                while (q < dense - 2 && acc[q + 1] < target) q++
                val f = if (acc[q + 1] > acc[q]) ((target - acc[q]) / (acc[q + 1] - acc[q])).coerceIn(0f, 1f) else 0f
                half[j][0] = ys[q] + (ys[q + 1] - ys[q]) * f
                half[j][1] = zs[q] + (zs[q + 1] - zs[q]) * f
            }
            for (j in 0 until ring) {
                val h = if (j < k) half[j] else half[ring - j]
                val y = if (j < k) h[0] else -h[0]
                // body paint, glass, lamps and trim are drawn per pixel (see FS);
                // the vertex carries how tall the glasshouse is at this station
                m.vert(x, y, h[1], PAINT, zt - belt, EM_BODY)
            }
            if (i > 0) {
                val a = (i - 1) * ring; val b = i * ring
                for (j in 0 until ring) {
                    val j2 = (j + 1) % ring
                    m.quad(a + j, a + j2, b + j2, b + j)
                }
            }
        }
        for (side in floatArrayOf(1f, -1f)) mirror(m, 0.70f, side * 0.93f, 1.02f)
        for (a in floatArrayOf(Car3DView.FRONT_AXLE, Car3DView.REAR_AXLE)) liner(m, a)
        m.normals()
        return m
    }

    /** Wheel well on each side: a liner over the wheel and a closed back wall, so
     *  the arch never shows the inside of the body or the wheel on the other side. */
    private fun liner(m: Mesh, ax: Float) {
        val dark = floatArrayOf(0.015f, 0.015f, 0.018f)
        val seg = 40
        val r = ARCH_R - 0.01f
        for (s in floatArrayOf(1f, -1f)) {
            val base = m.count
            for (j in 0..seg) {
                val t = PI.toFloat() * j / seg
                for (y in floatArrayOf(0.50f, 0.95f))
                    m.vert(ax + r * cos(t), s * y, ARCH_Z - 0.06f + (r + 0.06f) * sin(t), dark, 0.05f, EM_NONE)
            }
            for (j in 0 until seg) m.quad(base + 2 * j, base + 2 * j + 1, base + 2 * j + 3, base + 2 * j + 2)
            // back wall: half disc at the inner edge of the well
            val c = m.vert(ax, s * 0.50f, ARCH_Z - 0.06f, dark, 0.05f, EM_NONE)
            for (j in 0 until seg) m.tri(c, base + 2 * j, base + 2 * j + 2)
        }
    }

    /** Door mirror: a flattened ellipsoid on a short arm. */
    private fun mirror(m: Mesh, cx: Float, cy: Float, cz: Float) {
        val base = m.count
        val nu = 18; val nv = 10
        for (i in 0..nv) {
            val p = -PI.toFloat() / 2 + PI.toFloat() * i / nv
            for (j in 0 until nu) {
                val t = 2 * PI.toFloat() * j / nu
                val x = cx + 0.10f * cos(p) * cos(t)
                val y = cy + 0.11f * cos(p) * sin(t) + 0.04f * sign(cy)
                val z = cz + 0.065f * sin(p)
                m.vert(x, y, z, if (z > cz) PAINT else TRIM, if (z > cz) 0.65f else 0.2f, EM_NONE)
            }
        }
        for (i in 0 until nv) for (j in 0 until nu) {
            val a = base + i * nu + j; val b = base + i * nu + (j + 1) % nu
            m.quad(a, b, b + nu, a + nu)
        }
    }

    /** One wheel around the y axis, rim face towards +y. */
    fun wheel(): Mesh {
        val m = Mesh()
        val seg = 120
        // tyre: rounded section revolved round the axle
        val prof = arrayOf(
            floatArrayOf(0.245f, -0.115f), floatArrayOf(0.30f, -0.122f), floatArrayOf(0.343f, -0.113f),
            floatArrayOf(0.358f, -0.085f), floatArrayOf(0.362f, 0f), floatArrayOf(0.358f, 0.085f),
            floatArrayOf(0.343f, 0.113f), floatArrayOf(0.30f, 0.122f), floatArrayOf(0.25f, 0.117f))
        val base = m.count
        for (j in 0 until seg) {
            val t = 2 * PI.toFloat() * j / seg
            for (p in prof) m.vert(p[0] * cos(t), p[1], p[0] * sin(t), RUBBER, 0.06f, EM_NONE)
        }
        for (j in 0 until seg) for (i in 0 until prof.size - 1) {
            val a = base + j * prof.size + i; val b = base + ((j + 1) % seg) * prof.size + i
            m.quad(a, b, b + 1, a + 1)
        }
        // rim face: five twin spokes, the gaps set back to show the brake disc
        val rings = floatArrayOf(0f, 0.035f, 0.06f, 0.08f, 0.11f, 0.14f, 0.17f, 0.20f, 0.222f, 0.236f, 0.25f)
        val rb = m.count
        for (j in 0 until seg) {
            val t = 2 * PI.toFloat() * j / seg
            val ph = (t * 5 / (2 * PI.toFloat())) % 1f
            for (r in rings) {
                val spokeW = 0.16f - 0.05f * (r / 0.25f)
                val inSpoke = abs(ph - 0.25f) < spokeW / 2 || abs(ph - 0.25f - spokeW * 1.15f) < spokeW / 2.4f
                val hub = r <= 0.06f; val lip = r >= 0.222f
                val solid = hub || lip || inSpoke
                val y = when {
                    r == 0f -> 0.100f
                    hub -> 0.110f
                    lip -> 0.112f - (r - 0.222f) * 0.15f
                    solid -> 0.108f - r * 0.06f
                    else -> 0.035f
                }
                val c = if (r == 0f || r == 0.035f) TRIM else if (solid) ALLOY else DISC
                m.vert(r * cos(t), y, r * sin(t), c, if (solid) 0.7f else 0.1f, EM_NONE)
            }
        }
        for (j in 0 until seg) for (i in 0 until rings.size - 1) {
            val a = rb + j * rings.size + i; val b = rb + ((j + 1) % seg) * rings.size + i
            m.quad(a, a + 1, b + 1, b)
        }
        m.normals()
        return m
    }
}

// =================================================================================
//  Renderer (own EGL thread on a TextureView, so the car composites like any view)
// =================================================================================

private class CarRenderer : TextureView.SurfaceTextureListener {
    @Volatile var accent = Pal.safety
    @Volatile var head = 1f
    @Volatile var visible = true
    var onFrame: () -> Unit = {}
    var onFail: () -> Unit = {}

    private val lock = Object()
    private var thread: Thread? = null
    @Volatile private var running = false
    @Volatile private var w = 1
    @Volatile private var h = 1

    // camera: azimuth from +x (nose) towards +y (left side), elevation, both degrees
    private val homeAz = 50f
    private val homeEl = 6f
    @Volatile private var az = homeAz
    @Volatile private var el = homeEl
    @Volatile private var held = false
    @Volatile private var releasedAt = 0L

    fun wake() = synchronized(lock) { lock.notifyAll() }

    fun grab(on: Boolean) { held = on; if (!on) releasedAt = SystemClock.uptimeMillis(); wake() }
    fun turn(dAz: Float, dEl: Float) {
        az = (az - dAz + 360f) % 360f
        el = (el + dEl).coerceIn(2f, 28f)
        wake()
    }

    /** front x, y, rear x, y (fractions of the view), valid flag, left side visible */
    @Volatile var labelPos = FloatArray(6)

    // ---- camera maths, shared by the GL thread and the label overlay
    private fun camera(width: Int, height: Int, proj: FloatArray, view: FloatArray, eye: FloatArray) {
        val aspect = width / height.toFloat().coerceAtLeast(1f)
        val fov = if (aspect > 2.2f) 16f else 21f
        Matrix.perspectiveM(proj, 0, fov, aspect, 0.5f, 40f)
        val dist = 11.0f
        val a = Math.toRadians(az.toDouble()); val e = Math.toRadians(el.toDouble())
        eye[0] = (dist * cos(e) * cos(a)).toFloat()
        eye[1] = (dist * cos(e) * sin(a)).toFloat()
        eye[2] = (0.72 + dist * sin(e)).toFloat()
        Matrix.setLookAtM(view, 0, eye[0], eye[1], eye[2], 0f, 0f, 0.62f, 0f, 0f, 1f)
    }

    private fun projectInto(m: FloatArray, x: Float, y: Float, z: Float, out: FloatArray, i: Int): Boolean {
        val r = FloatArray(4)
        Matrix.multiplyMV(r, 0, m, 0, floatArrayOf(x, y, z, 1f), 0)
        if (r[3] <= 0f) return false
        out[i] = r[0] / r[3] * 0.5f + 0.5f
        out[i + 1] = 0.5f - r[1] / r[3] * 0.5f
        return true
    }

    // ---- TextureView
    override fun onSurfaceTextureAvailable(st: SurfaceTexture, width: Int, height: Int) {
        w = width; h = height
        running = true
        thread = Thread({ run(st) }, "car3d").also { it.start() }
    }

    override fun onSurfaceTextureSizeChanged(st: SurfaceTexture, width: Int, height: Int) { w = width; h = height; wake() }

    override fun onSurfaceTextureDestroyed(st: SurfaceTexture): Boolean {
        running = false
        wake()
        thread?.join(500)
        thread = null
        return true
    }

    override fun onSurfaceTextureUpdated(st: SurfaceTexture) {}

    // ---- GL thread
    private lateinit var dpy: EGLDisplay
    private lateinit var ctxGl: EGLContext
    private lateinit var surf: EGLSurface

    private fun initEgl(st: SurfaceTexture): Boolean {
        dpy = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY)
        val ver = IntArray(2)
        if (!EGL14.eglInitialize(dpy, ver, 0, ver, 1)) return false
        val cfg = arrayOfNulls<EGLConfig>(1)
        val num = IntArray(1)
        fun choose(samples: Int): Boolean {
            val attr = mutableListOf(EGL14.EGL_RED_SIZE, 8, EGL14.EGL_GREEN_SIZE, 8, EGL14.EGL_BLUE_SIZE, 8,
                EGL14.EGL_ALPHA_SIZE, 8, EGL14.EGL_DEPTH_SIZE, 16,
                EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT)
            if (samples > 0) attr += listOf(EGL14.EGL_SAMPLE_BUFFERS, 1, EGL14.EGL_SAMPLES, samples)
            attr += EGL14.EGL_NONE
            return EGL14.eglChooseConfig(dpy, attr.toIntArray(), 0, cfg, 0, 1, num, 0) && num[0] > 0
        }
        if (!choose(4) && !choose(0)) return false
        ctxGl = EGL14.eglCreateContext(dpy, cfg[0], EGL14.EGL_NO_CONTEXT,
            intArrayOf(EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE), 0)
        if (ctxGl == EGL14.EGL_NO_CONTEXT) return false
        surf = EGL14.eglCreateWindowSurface(dpy, cfg[0], st, intArrayOf(EGL14.EGL_NONE), 0)
        if (surf == EGL14.EGL_NO_SURFACE) return false
        return EGL14.eglMakeCurrent(dpy, surf, surf, ctxGl)
    }

    private fun run(st: SurfaceTexture) {
        if (!initEgl(st)) { onFail(); return }
        val ok = try { setup(); true } catch (e: RuntimeException) { false }
        if (!ok) { onFail(); release(); return }
        var last = SystemClock.uptimeMillis()
        var frameDone = false
        while (running) {
            val now = SystemClock.uptimeMillis()
            val dt = ((now - last) / 1000f).coerceAtMost(0.1f)
            last = now
            val settling = !held && SystemClock.uptimeMillis() - releasedAt > 5000 &&
                (abs(angleDiff(az, homeAz)) > 0.1f || abs(el - homeEl) > 0.1f)
            if (settling) {
                az += angleDiff(homeAz, az) * min(1f, dt * 2.5f)
                el += (homeEl - el) * min(1f, dt * 2.5f)
            }
            draw()
            EGL14.eglSwapBuffers(dpy, surf)
            onFrame()
            frameDone = true
            // draw only while the car is being turned or settles back: keeps the
            // GPU pipe of the emulator (and so the host CPU the QNX VM runs on) quiet
            val busy = settling && visible || held
            synchronized(lock) {
                if (!running) return@synchronized
                if (busy) lock.wait(if (held) 33 else 50) else if (frameDone) lock.wait()
            }
        }
        release()
    }

    private fun angleDiff(a: Float, b: Float): Float { var d = (a - b) % 360f; if (d > 180) d -= 360; if (d < -180) d += 360; return d }

    private fun release() {
        EGL14.eglMakeCurrent(dpy, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT)
        EGL14.eglDestroySurface(dpy, surf)
        EGL14.eglDestroyContext(dpy, ctxGl)
    }

    // ---- GL resources
    private class Gpu(val vbo: Int, val ibo: Int, val n: Int)

    private var prog = 0
    private var groundProg = 0
    private lateinit var body: Gpu
    private lateinit var wheel: Gpu
    private lateinit var groundVb: FloatBuffer

    private fun upload(m: Mesh): Gpu {
        val fb = ByteBuffer.allocateDirect(m.v.size * 4).order(ByteOrder.nativeOrder()).asFloatBuffer()
        m.v.forEach { fb.put(it) }; fb.position(0)
        val ib: ShortBuffer = ByteBuffer.allocateDirect(m.idx.size * 2).order(ByteOrder.nativeOrder()).asShortBuffer()
        m.idx.forEach { ib.put(it) }; ib.position(0)
        val ids = IntArray(2)
        GLES20.glGenBuffers(2, ids, 0)
        GLES20.glBindBuffer(GLES20.GL_ARRAY_BUFFER, ids[0])
        GLES20.glBufferData(GLES20.GL_ARRAY_BUFFER, m.v.size * 4, fb, GLES20.GL_STATIC_DRAW)
        GLES20.glBindBuffer(GLES20.GL_ELEMENT_ARRAY_BUFFER, ids[1])
        GLES20.glBufferData(GLES20.GL_ELEMENT_ARRAY_BUFFER, m.idx.size * 2, ib, GLES20.GL_STATIC_DRAW)
        return Gpu(ids[0], ids[1], m.idx.size)
    }

    private fun shader(type: Int, src: String): Int {
        val s = GLES20.glCreateShader(type)
        GLES20.glShaderSource(s, src)
        GLES20.glCompileShader(s)
        val ok = IntArray(1)
        GLES20.glGetShaderiv(s, GLES20.GL_COMPILE_STATUS, ok, 0)
        if (ok[0] == 0) throw RuntimeException(GLES20.glGetShaderInfoLog(s))
        return s
    }

    private fun program(vs: String, fs: String): Int {
        val p = GLES20.glCreateProgram()
        GLES20.glAttachShader(p, shader(GLES20.GL_VERTEX_SHADER, vs))
        GLES20.glAttachShader(p, shader(GLES20.GL_FRAGMENT_SHADER, fs))
        GLES20.glLinkProgram(p)
        val ok = IntArray(1)
        GLES20.glGetProgramiv(p, GLES20.GL_LINK_STATUS, ok, 0)
        if (ok[0] == 0) throw RuntimeException(GLES20.glGetProgramInfoLog(p))
        return p
    }

    private fun setup() {
        prog = program(VS, FS)
        groundProg = program(GROUND_VS, GROUND_FS)
        body = upload(Model.body())
        wheel = upload(Model.wheel())
        val g = floatArrayOf(-4.2f, -2.4f, 4.2f, -2.4f, 4.2f, 2.4f, -4.2f, 2.4f)
        groundVb = ByteBuffer.allocateDirect(g.size * 4).order(ByteOrder.nativeOrder()).asFloatBuffer().put(g)
        groundVb.position(0)
    }

    private val proj = FloatArray(16)
    private val view = FloatArray(16)
    private val eye = FloatArray(3)
    private val pv = FloatArray(16)
    private val model = FloatArray(16)
    private val mvp = FloatArray(16)

    private fun draw() {
        GLES20.glViewport(0, 0, w, h)
        GLES20.glClearColor(0f, 0f, 0f, 0f)
        GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT or GLES20.GL_DEPTH_BUFFER_BIT)
        val camAz = az
        camera(w, h, proj, view, eye)
        Matrix.multiplyMM(pv, 0, proj, 0, view, 0)
        val left = camAz in 0f..180f
        val lp = FloatArray(6)
        val side = if (left) 1.12f else -1.12f
        lp[4] = if (projectInto(pv, Car3DView.FRONT_AXLE, side, 0f, lp, 0) &&
            projectInto(pv, Car3DView.REAR_AXLE, side, 0f, lp, 2)) 1f else 0f
        lp[5] = if (left) 1f else 0f
        labelPos = lp
        val ar = (accent shr 16 and 0xFF) / 255f; val ag = (accent shr 8 and 0xFF) / 255f; val ab = (accent and 0xFF) / 255f

        // floor: soft shadow and the drive-mode glow
        GLES20.glDisable(GLES20.GL_DEPTH_TEST)
        GLES20.glEnable(GLES20.GL_BLEND)
        GLES20.glBlendFunc(GLES20.GL_ONE, GLES20.GL_ONE_MINUS_SRC_ALPHA)
        GLES20.glUseProgram(groundProg)
        GLES20.glBindBuffer(GLES20.GL_ARRAY_BUFFER, 0)
        GLES20.glUniformMatrix4fv(GLES20.glGetUniformLocation(groundProg, "uMVP"), 1, false, pv, 0)
        GLES20.glUniform3f(GLES20.glGetUniformLocation(groundProg, "uAccent"), ar, ag, ab)
        val gp = GLES20.glGetAttribLocation(groundProg, "aPos")
        GLES20.glEnableVertexAttribArray(gp)
        GLES20.glVertexAttribPointer(gp, 2, GLES20.GL_FLOAT, false, 8, groundVb)
        GLES20.glDrawArrays(GLES20.GL_TRIANGLE_FAN, 0, 4)
        GLES20.glDisableVertexAttribArray(gp)
        GLES20.glDisable(GLES20.GL_BLEND)

        // car
        GLES20.glEnable(GLES20.GL_DEPTH_TEST)
        GLES20.glDisable(GLES20.GL_CULL_FACE)
        GLES20.glUseProgram(prog)
        GLES20.glUniform3f(GLES20.glGetUniformLocation(prog, "uEye"), eye[0], eye[1], eye[2])
        GLES20.glUniform3f(GLES20.glGetUniformLocation(prog, "uAccent"), ar, ag, ab)
        GLES20.glUniform1f(GLES20.glGetUniformLocation(prog, "uHead"), head)
        GLES20.glUniform1f(GLES20.glGetUniformLocation(prog, "uTail"), 0.85f)
        Matrix.setIdentityM(model, 0)
        drawMesh(body)
        for (axle in floatArrayOf(Car3DView.FRONT_AXLE, Car3DView.REAR_AXLE)) {
            for (side in floatArrayOf(1f, -1f)) {
                Matrix.setIdentityM(model, 0)
                Matrix.translateM(model, 0, axle, side * Car3DView.TRACK_HALF, Car3DView.WHEEL_R)
                Matrix.scaleM(model, 0, 1f, side, 1f)
                drawMesh(wheel)
            }
        }
    }

    private fun drawMesh(g: Gpu) {
        Matrix.multiplyMM(mvp, 0, pv, 0, model, 0)
        GLES20.glUniformMatrix4fv(GLES20.glGetUniformLocation(prog, "uMVP"), 1, false, mvp, 0)
        GLES20.glUniformMatrix4fv(GLES20.glGetUniformLocation(prog, "uModel"), 1, false, model, 0)
        GLES20.glBindBuffer(GLES20.GL_ARRAY_BUFFER, g.vbo)
        GLES20.glBindBuffer(GLES20.GL_ELEMENT_ARRAY_BUFFER, g.ibo)
        val s = Mesh.STRIDE * 4
        val names = arrayOf("aPos" to 3, "aNrm" to 3, "aCol" to 3, "aMat" to 2)
        var off = 0
        val locs = IntArray(names.size)
        names.forEachIndexed { i, (n, size) ->
            val l = GLES20.glGetAttribLocation(prog, n)
            locs[i] = l
            if (l >= 0) {
                GLES20.glEnableVertexAttribArray(l)
                GLES20.glVertexAttribPointer(l, size, GLES20.GL_FLOAT, false, s, off * 4)
            }
            off += size
        }
        GLES20.glDrawElements(GLES20.GL_TRIANGLES, g.n, GLES20.GL_UNSIGNED_SHORT, 0)
        locs.forEach { if (it >= 0) GLES20.glDisableVertexAttribArray(it) }
        GLES20.glBindBuffer(GLES20.GL_ARRAY_BUFFER, 0)
        GLES20.glBindBuffer(GLES20.GL_ELEMENT_ARRAY_BUFFER, 0)
    }

    companion object {
        const val VS = """
            uniform mat4 uMVP; uniform mat4 uModel;
            attribute vec3 aPos; attribute vec3 aNrm; attribute vec3 aCol; attribute vec2 aMat;
            varying vec3 vN; varying vec3 vW; varying vec3 vCol; varying vec2 vMat;
            void main() {
                vW = (uModel * vec4(aPos, 1.0)).xyz;
                vN = (uModel * vec4(aNrm, 0.0)).xyz;
                vCol = aCol; vMat = aMat;
                gl_Position = uMVP * vec4(aPos, 1.0);
            }"""

        // studio lighting: key + fill, a dark night environment with one long softbox
        const val FS = """
            #ifdef GL_FRAGMENT_PRECISION_HIGH
            precision highp float;
            #else
            precision mediump float;
            #endif
            uniform vec3 uEye; uniform vec3 uAccent; uniform float uHead; uniform float uTail;
            varying vec3 vN; varying vec3 vW; varying vec3 vCol; varying vec2 vMat;
            // materials of the body skin, from the position on the car (crisp edges at any zoom)
            void skin(vec3 p, vec3 n, float cabin, out vec3 col, out float refl, out float em) {
                vec3 paint = vec3(0.06, 0.14, 0.34);                 // deep blue metallic
                float x = p.x; float z = p.z; float ay = abs(p.y);
                float belt = 0.97 + 0.07 * (1.0 - smoothstep(-2.0, 1.0, x));
                float roof = belt + cabin;
                bool side = abs(n.y) > 0.35;
                bool front = n.x > 0.45 && x > 1.9;
                bool rear = n.x < -0.45 && x < -1.9;
                col = paint; refl = 0.65; em = 0.0;
                float arch = min(length(vec2(x - 1.35, z - 0.32)), length(vec2(x + 1.45, z - 0.32)));
                if (cabin > 0.2 && z > belt + 0.008) {
                    // glasshouse: roof and pillars in body colour split the side glass into doors
                    float t = clamp((z - belt) / cabin, 0.0, 1.0);
                    bool roofTop = z > roof - 0.075 && ay < 0.70 && x > -1.45 && x < 0.15;
                    bool pillarA = side && x > mix(0.95, 0.24, t) - 0.07;
                    bool pillarB = side && abs(x + 0.40) < 0.055;
                    bool pillarC = side && x < mix(-1.72, -1.38, t);
                    if (roofTop || pillarA || pillarB || pillarC) { }
                    else if (z < belt + 0.022) { col = vec3(0.55, 0.57, 0.60); refl = 0.95; }   // chrome belt
                    else { col = vec3(0.02, 0.025, 0.035); refl = 0.45; }                        // glass
                    if (side && (abs(x + 0.345) < 0.004 || abs(x + 0.455) < 0.004) && z < roof - 0.08)
                        col = paint * 0.35;                                                       // door cut on B-pillar
                }
                else if (x > 2.0 && z > 0.795 && z < 0.83 && ay < 0.88) { col = vec3(0.2); refl = 0.6; em = 1.0; }
                else if (x < -2.08 && z > 0.935 && z < 0.97) { col = vec3(0.35, 0.04, 0.04); refl = 0.6; em = 2.0; }
                else if (!side && x > 1.0 && x < 2.0 && z > 0.84 && abs(ay - 0.66) < 0.005) col = paint * 0.3; // bonnet lines
                else if (front && z > 0.43 && z < 0.53 && ay < 0.26) {                           // front plate
                    bool edge = z < 0.442 || z > 0.518 || ay > 0.248;
                    col = edge ? vec3(0.05) : vec3(0.86, 0.87, 0.85); refl = 0.15;
                }
                else if (front && z > 0.56 && z < 0.75 && ay < 0.52) {                          // grille with slats
                    bool slat = fract(z / 0.027) < 0.32;
                    col = slat ? vec3(0.45, 0.47, 0.50) : vec3(0.02); refl = slat ? 0.9 : 0.2;
                }
                else if (rear && z > 0.785 && z < 0.80 && ay < 0.16) { col = vec3(0.6, 0.62, 0.65); refl = 0.9; } // tailgate handle
                else if (rear && z > 0.42 && z < 1.12 && abs(ay - 0.70) < 0.005) col = paint * 0.3; // tailgate shut lines
                else if (rear && z > 0.64 && z < 0.76 && ay < 0.26) {                           // rear plate
                    bool edge = z < 0.652 || z > 0.748 || ay > 0.248;
                    col = edge ? vec3(0.05) : vec3(0.86, 0.87, 0.85); refl = 0.15;
                }
                else if (z < 0.40 || arch < 0.545) { col = vec3(0.05, 0.05, 0.055); refl = 0.12; }
                else if (z < 0.418 && abs(x + 0.05) < 0.9 && ay > 0.6) { col = vec3(0.05); refl = 0.3; em = 3.0; }
                else if (side) {
                    float sh = belt - 0.13;                                                       // shoulder crease
                    if (x > -2.0 && x < 1.95 && z > sh && z < sh + 0.010) col = paint * 1.9;
                    else if (x > -2.0 && x < 1.95 && z > sh - 0.016 && z <= sh) col = paint * 0.55;
                    // hybrid: charge port flap on the left, fuel filler cap on the right
                    if (p.y > 0.0 && abs(x + 1.66) < 0.085 && abs(z - 0.93) < 0.06) {
                        bool rim = abs(x + 1.66) > 0.077 || abs(z - 0.93) > 0.052;
                        if (rim) col = paint * 0.3;
                    }
                    if (p.y < 0.0) {
                        float fr = length(vec2(x + 1.66, z - 0.93));
                        if (fr < 0.075 && fr > 0.066) col = paint * 0.3;
                    }
                    if (z > 0.86 && z < 0.885 && (abs(x - 0.10) < 0.09 || abs(x + 0.95) < 0.09)) // door handles
                        { col = vec3(0.6, 0.62, 0.65); refl = 0.9; }
                    if (z < belt && z > 0.42 && (abs(x - 0.66) < 0.005 || abs(x + 0.40) < 0.005 ||
                        (abs(x + 1.30) < 0.005 && z > 0.83)))                                       // door shut lines
                        col = paint * 0.3;
                }
            }
            vec3 env(vec3 r) {
                float h = r.z;
                vec3 ground = vec3(0.025, 0.03, 0.045);
                vec3 sky = mix(vec3(0.16, 0.20, 0.28), vec3(0.42, 0.47, 0.55), smoothstep(0.0, 0.7, h));
                vec3 c = mix(ground, sky, smoothstep(-0.04, 0.04, h));
                float box = smoothstep(0.30, 0.38, h) * (1.0 - smoothstep(0.55, 0.63, h));
                return c + box * vec3(0.95, 0.97, 1.0);
            }
            void main() {
                vec3 n = normalize(vN);
                vec3 v = normalize(uEye - vW);
                if (dot(n, v) < 0.0) n = -n;
                vec3 base = vCol; float refl = vMat.x; float em = vMat.y;
                if (em < -0.5) skin(vW, normalize(vN), vMat.x, base, refl, em);
                vec3 L = normalize(vec3(0.35, 0.55, 0.85));
                vec3 L2 = normalize(vec3(-0.6, -0.4, 0.45));
                float d = 0.30 + 0.80 * max(dot(n, L), 0.0) + 0.25 * max(dot(n, L2), 0.0);
                float s = pow(max(dot(n, normalize(L + v)), 0.0), 70.0);
                float fr = 0.04 + 0.96 * pow(1.0 - max(dot(n, v), 0.0), 5.0);
                vec3 c = base * d * (1.0 - 0.3 * refl);
                c += env(reflect(-v, n)) * refl * (0.22 + 0.78 * fr);
                c += vec3(s) * refl * 0.9;
                if (em > 0.5 && em < 1.5) c = mix(c, vec3(1.0, 0.98, 0.93), uHead);
                else if (em > 1.5 && em < 2.5) c = mix(c, vec3(1.0, 0.10, 0.08), uTail);
                else if (em > 2.5) c = mix(c, uAccent, 0.9);
                gl_FragColor = vec4(c, 1.0);
            }"""

        const val GROUND_VS = """
            uniform mat4 uMVP; attribute vec2 aPos; varying vec2 vP;
            void main() { vP = aPos; gl_Position = uMVP * vec4(aPos, 0.0, 1.0); }"""

        const val GROUND_FS = """
            precision mediump float;
            uniform vec3 uAccent; varying vec2 vP;
            void main() {
                float d = length(vec2(vP.x / 2.55, vP.y / 1.15));
                float shadow = 0.85 * (1.0 - smoothstep(0.35, 1.0, d));
                float glow = 0.42 * exp(-pow((d - 0.98) * 5.5, 2.0));
                gl_FragColor = vec4(uAccent * glow, clamp(shadow + glow * 0.25, 0.0, 1.0));
            }"""
    }
}
