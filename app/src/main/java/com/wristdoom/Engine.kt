package com.wristdoom

import android.content.Context
import java.io.File

/**
 * The Doom engine (doomgeneric, in libwristdoom.so) and the thread that runs it.
 *
 * The engine keeps global state and can only start once per process, so this is a
 * process-wide singleton: an activity that is recreated just attaches to it again.
 */
object Engine {
    const val WIDTH = 320
    const val HEIGHT = 200

    const val FLAG_FRAME = 1
    const val FLAG_QUIT = 2
    const val FLAG_MENU = 4
    const val FLAG_PLAYING = 8

    const val G_FIRE_DOWN = 1
    const val G_FIRE_UP = 2
    const val G_TAP = 3
    const val G_DOUBLE = 4
    const val G_SWIPE_LEFT = 5
    const val G_SWIPE_RIGHT = 6
    const val G_SWIPE_UP = 7
    const val G_SWIPE_DOWN = 8

    private const val IWAD = "freedoom1.wad"

    /** What the game thread reports back after each tick. */
    interface Listener {
        fun onFrame(pixels: IntArray)
        fun onFlags(flags: Int)
    }

    @Volatile var listener: Listener? = null
    @Volatile var started = false
        private set

    private val lock = Object()
    private var paused = false
    private var thread: Thread? = null

    fun start(context: Context) {
        if (thread != null) return
        val app = context.applicationContext
        thread = Thread({ run(app) }, "doom").apply {
            priority = Thread.MAX_PRIORITY
            start()
        }
    }

    fun setPaused(p: Boolean) {
        synchronized(lock) {
            paused = p
            if (started) nativePause(p)
            lock.notifyAll()
        }
    }

    private fun run(context: Context) {
        val dir = context.filesDir
        copyWad(context, dir)
        System.loadLibrary("wristdoom")
        nativeStart(dir.absolutePath, IWAD)
        synchronized(lock) {
            started = true
            if (paused) nativePause(true)
        }
        val pixels = IntArray(WIDTH * HEIGHT)
        while (true) {
            synchronized(lock) {
                while (paused) lock.wait()
            }
            val flags = nativeTick(pixels)
            val l = listener
            if (flags and FLAG_FRAME != 0) l?.onFrame(pixels)
            l?.onFlags(flags)
            if (flags and FLAG_QUIT != 0) return
        }
    }

    private fun copyWad(context: Context, dir: File) {
        val target = File(dir, IWAD)
        val size = context.assets.openFd(IWAD).use { it.length }
        if (target.length() == size) return
        val tmp = File(dir, "$IWAD.part")
        context.assets.open(IWAD).use { input ->
            tmp.outputStream().use { input.copyTo(it, 1 shl 16) }
        }
        tmp.renameTo(target)
    }

    @JvmStatic private external fun nativeStart(dir: String, iwad: String)
    @JvmStatic private external fun nativeTick(out: IntArray): Int
    @JvmStatic private external fun nativePause(paused: Boolean)
    @JvmStatic external fun nativeSetMove(forward: Int, side: Int)
    @JvmStatic external fun nativeGesture(gesture: Int)
    @JvmStatic external fun nativeKey(key: Int)
    @JvmStatic external fun nativeCrown(degrees: Float, menuSteps: Float)
}
