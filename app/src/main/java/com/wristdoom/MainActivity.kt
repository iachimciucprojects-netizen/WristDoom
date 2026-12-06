package com.wristdoom

import android.app.Activity
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.graphics.Bitmap
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Rect
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.os.VibrationEffect
import android.os.Vibrator
import android.os.VibratorManager
import android.view.InputDevice
import android.view.MotionEvent
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.ViewConfiguration
import android.view.WindowManager
import kotlin.math.abs
import kotlin.math.min
import kotlin.math.roundToInt
import kotlin.math.sqrt

/**
 * The game screen: draws Doom's 320×200 frame inside the round display and turns the
 * watch into a controller.
 *
 * - Tilt (gravity sensor, relative to how the watch was held when play started):
 *   top edge down walks forward, right edge down strafes right.
 * - Crown: turn. In the menu it moves between items.
 * - Tap or hold: fire. Double tap: use / open. Swipe left/right: weapon.
 *   Swipe up: automap. Swipe down: menu.
 * - The watch buzzes when the player is hit.
 */
class MainActivity : Activity(), SurfaceHolder.Callback, SensorEventListener, Engine.Listener {

    private lateinit var surface: SurfaceView
    private val bitmap = Bitmap.createBitmap(Engine.WIDTH, Engine.HEIGHT, Bitmap.Config.ARGB_8888)
    private val paint = Paint(Paint.FILTER_BITMAP_FLAG)
    private val dst = Rect()
    @Volatile private var holder: SurfaceHolder? = null

    private lateinit var sensors: SensorManager
    private var gravity: Sensor? = null
    private var baseX = 0f
    private var baseY = 0f
    private var calibrate = true

    private lateinit var vibrator: Vibrator
    private var lastBuzz = 0L
    private var wasMenu = false

    private val ui = Handler(Looper.getMainLooper())

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        surface = SurfaceView(this)
        surface.holder.addCallback(this)
        surface.isFocusable = true
        surface.isFocusableInTouchMode = true
        setContentView(surface)

        sensors = getSystemService(SensorManager::class.java)
        gravity = sensors.getDefaultSensor(Sensor.TYPE_GRAVITY)
            ?: sensors.getDefaultSensor(Sensor.TYPE_ACCELEROMETER)
        vibrator = getSystemService(VibratorManager::class.java).defaultVibrator
        slop = ViewConfiguration.get(this).scaledTouchSlop * 2f

        Engine.listener = this
        Engine.start(this)
        // Remote control over adb for testing and recording: only the shell (which holds
        // DUMP) can send it, e.g.
        //   adb shell am broadcast -a com.wristdoom.REMOTE --es move 50,0 --ef turn 30 --ei g 3
        registerReceiver(remote, IntentFilter(REMOTE), "android.permission.DUMP", null, RECEIVER_EXPORTED)
    }

    @Volatile private var remoteMove = false

    private val remote = object : BroadcastReceiver() {
        override fun onReceive(c: Context, i: Intent) {
            if (!Engine.started) return
            i.getStringExtra("move")?.let { m ->
                val parts = m.split(",").map { it.trim().toInt() }
                remoteMove = parts.any { it != 0 }
                Engine.nativeSetMove(parts[0].coerceIn(-50, 50), parts.getOrElse(1) { 0 }.coerceIn(-40, 40))
            }
            if (i.hasExtra("turn")) Engine.nativeCrown(i.getFloatExtra("turn", 0f), 0f)
            if (i.hasExtra("menu")) Engine.nativeCrown(0f, i.getIntExtra("menu", 0).toFloat())
            if (i.hasExtra("g")) Engine.nativeGesture(i.getIntExtra("g", 0))
            if (i.hasExtra("key")) Engine.nativeKey(i.getIntExtra("key", 0))
        }
    }

    override fun onResume() {
        super.onResume()
        surface.requestFocus()
        calibrate = true
        gravity?.let { sensors.registerListener(this, it, SensorManager.SENSOR_DELAY_GAME) }
        Engine.setPaused(false)
    }

    override fun onPause() {
        super.onPause()
        sensors.unregisterListener(this)
        if (Engine.started) Engine.nativeSetMove(0, 0)
        Engine.setPaused(true)
    }

    override fun onDestroy() {
        super.onDestroy()
        unregisterReceiver(remote)
        if (Engine.listener === this) Engine.listener = null
    }

    // ------------------------------------------------------------------ drawing

    override fun surfaceCreated(h: SurfaceHolder) {}

    override fun surfaceChanged(h: SurfaceHolder, format: Int, width: Int, height: Int) {
        // Doom's 320×200 was shown at 4:3 on a CRT. Fit a 4:3 picture fully inside the
        // circle: its corners sit on the edge, so nothing is cut off by the round glass.
        val d = min(width, height).toFloat()
        val w = (d * 0.79f).roundToInt()
        val hgt = (d * 0.59f).roundToInt()
        val cx = width / 2
        val cy = height / 2
        dst.set(cx - w / 2, cy - hgt / 2, cx - w / 2 + w, cy - hgt / 2 + hgt)
        holder = h
    }

    override fun surfaceDestroyed(h: SurfaceHolder) {
        synchronized(this) { holder = null }
    }

    /** Called on the game thread with a finished frame. */
    override fun onFrame(pixels: IntArray) {
        synchronized(this) {
            val h = holder ?: return
            bitmap.setPixels(pixels, 0, Engine.WIDTH, 0, 0, Engine.WIDTH, Engine.HEIGHT)
            val canvas = try { h.lockHardwareCanvas() } catch (e: Exception) { null } ?: return
            try {
                canvas.drawColor(Color.BLACK)
                canvas.drawBitmap(bitmap, null, dst, paint)
            } finally {
                h.unlockCanvasAndPost(canvas)
            }
        }
    }

    /** Called on the game thread after every tick. */
    override fun onFlags(flags: Int) {
        if (flags and Engine.FLAG_QUIT != 0) {
            ui.post {
                finishAndRemoveTask()
                // The engine can't be restarted in this process; start clean next time.
                ui.postDelayed({ android.os.Process.killProcess(android.os.Process.myPid()) }, 300)
            }
            return
        }
        val menu = flags and Engine.FLAG_MENU != 0
        if (wasMenu && !menu) calibrate = true  // take the current hold as level again
        wasMenu = menu

        val damage = flags shr 8
        if (damage > 0) buzz(damage)
    }

    private fun buzz(damage: Int) {
        val now = SystemClock.uptimeMillis()
        if (now - lastBuzz < 120) return
        lastBuzz = now
        val ms = (40 + damage * 4).coerceAtMost(220).toLong()
        val amp = (90 + damage * 8).coerceAtMost(255)
        vibrator.vibrate(VibrationEffect.createOneShot(ms, amp))
    }

    // ------------------------------------------------------------------ tilt

    override fun onSensorChanged(e: SensorEvent) {
        if (!Engine.started || remoteMove) return
        val x = e.values[0]
        val y = e.values[1]
        if (calibrate) {
            baseX = x
            baseY = y
            calibrate = false
        }
        // Gravity points up out of the screen. Tipping the top edge away drops the y
        // component; tipping the right edge down drops x. Normalised to sin(angle).
        val g = SensorManager.GRAVITY_EARTH
        val fwd = axis(-(y - baseY) / g, 50)
        val side = axis(-(x - baseX) / g, 40)
        Engine.nativeSetMove(fwd, side)
    }

    /** Dead zone of ~6°, full speed at ~25°, linear in between. */
    private fun axis(v: Float, max: Int): Int {
        val dead = 0.10f
        val full = 0.42f
        val a = abs(v)
        if (a < dead) return 0
        val t = ((a - dead) / (full - dead)).coerceAtMost(1f)
        val out = (t * max).roundToInt()
        return if (v > 0) out else -out
    }

    override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) {}

    // ------------------------------------------------------------------ crown

    override fun onGenericMotionEvent(event: MotionEvent): Boolean {
        if (event.action == MotionEvent.ACTION_SCROLL &&
            event.isFromSource(InputDevice.SOURCE_ROTARY_ENCODER)
        ) {
            // Clockwise reports negative scroll on Wear OS.
            val delta = -event.getAxisValue(MotionEvent.AXIS_SCROLL)
            if (Engine.started) Engine.nativeCrown(delta * TURN_DEGREES_PER_UNIT, delta * MENU_STEPS_PER_UNIT)
            return true
        }
        return super.onGenericMotionEvent(event)
    }

    // ------------------------------------------------------------------ touch

    private var slop = 30f
    private var downX = 0f
    private var downY = 0f
    private var lastTapUp = 0L
    private var lastTapX = 0f
    private var lastTapY = 0f
    private var swiping = false
    private var doubleTap = false
    private var firing = false

    private val startFiring = Runnable {
        firing = true
        Engine.nativeGesture(Engine.G_FIRE_DOWN)
    }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        if (!Engine.started) return true
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                downX = e.x
                downY = e.y
                swiping = false
                firing = false
                val now = SystemClock.uptimeMillis()
                doubleTap = now - lastTapUp < DOUBLE_TAP_MS &&
                    dist(e.x - lastTapX, e.y - lastTapY) < slop * 3
                // Wait a moment before firing so a swipe doesn't waste a shot.
                if (!doubleTap) ui.postDelayed(startFiring, FIRE_DELAY_MS)
            }
            MotionEvent.ACTION_MOVE -> {
                if (!swiping && dist(e.x - downX, e.y - downY) > slop) {
                    swiping = true
                    ui.removeCallbacks(startFiring)
                    if (firing) {
                        Engine.nativeGesture(Engine.G_FIRE_UP)
                        firing = false
                    }
                }
            }
            MotionEvent.ACTION_UP -> {
                ui.removeCallbacks(startFiring)
                val dx = e.x - downX
                val dy = e.y - downY
                when {
                    swiping -> {
                        val g = if (abs(dx) > abs(dy)) {
                            if (dx > 0) Engine.G_SWIPE_RIGHT else Engine.G_SWIPE_LEFT
                        } else {
                            if (dy > 0) Engine.G_SWIPE_DOWN else Engine.G_SWIPE_UP
                        }
                        Engine.nativeGesture(g)
                        lastTapUp = 0
                    }
                    doubleTap -> {
                        Engine.nativeGesture(Engine.G_DOUBLE)
                        lastTapUp = 0
                    }
                    else -> {
                        Engine.nativeGesture(if (firing) Engine.G_FIRE_UP else Engine.G_TAP)
                        lastTapUp = SystemClock.uptimeMillis()
                        lastTapX = e.x
                        lastTapY = e.y
                    }
                }
                firing = false
            }
            MotionEvent.ACTION_CANCEL -> {
                ui.removeCallbacks(startFiring)
                if (firing) Engine.nativeGesture(Engine.G_FIRE_UP)
                firing = false
            }
        }
        return true
    }

    private fun dist(dx: Float, dy: Float) = sqrt(dx * dx + dy * dy)

    companion object {
        private const val REMOTE = "com.wristdoom.REMOTE"
        private const val FIRE_DELAY_MS = 70L
        private const val DOUBLE_TAP_MS = 280L
        private const val TURN_DEGREES_PER_UNIT = 150f
        private const val MENU_STEPS_PER_UNIT = 5f
    }
}
