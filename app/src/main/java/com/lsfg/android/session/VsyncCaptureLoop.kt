package com.lsfg.android.session

import android.hardware.HardwareBuffer
import android.os.Handler
import android.os.HandlerThread
import android.os.Process
import android.util.Log
import android.view.Choreographer
import com.lsfg.android.shizuku.IShizukuFrameCallback
import kotlin.math.roundToInt

/**
 * Captures the screen in step with the display, for the root and Shizuku services.
 *
 * Taking a picture costs GPU time that the game and frame generation need too. A
 * 60 fps game on a 120 Hz screen only has something new on every second refresh,
 * so once that rhythm is clear ([CaptureCadence]) only those refreshes are captured.
 */
class VsyncCaptureLoop(
    private val tag: String,
    private val maxFps: Int,
    private val callback: IShizukuFrameCallback,
    private val backlog: GameBacklog? = null,
    private val createCapture: () -> () -> HardwareBuffer?,
) {
    private val thread = HandlerThread("lsfg-capture", Process.THREAD_PRIORITY_URGENT_DISPLAY)
    private val cadence = CaptureCadence()
    private lateinit var choreographer: Choreographer
    private lateinit var capture: () -> HardwareBuffer?

    @Volatile private var running = false
    private var refreshNs = 0L
    private var lastRefreshNs = 0L
    private var refreshIndex = 0L
    private var lastCaptureNs = 0L
    private var cadenceLogs = 0

    fun start() {
        running = true
        thread.start()
        Handler(thread.looper).post {
            capture = runCatching(createCapture).getOrElse { e ->
                fail("Screen capture unavailable: ${e.message ?: e.javaClass.simpleName}", e)
                return@post
            }
            choreographer = displayChoreographer()
            choreographer.postFrameCallback(onRefresh)
        }
    }

    /**
     * Ticks when the system puts the next screen picture together, a few ms before it
     * wakes apps. The new game frame is known by then, and an earlier capture leaves
     * more time to finish before the next refresh. Hidden from apps, not from root.
     */
    private fun displayChoreographer(): Choreographer = runCatching {
        Choreographer::class.java.getMethod("getSfInstance").invoke(null) as Choreographer
    }.getOrElse {
        Log.i(tag, "no display choreographer: $it")
        Choreographer.getInstance()
    }

    fun stop() {
        running = false
        thread.quitSafely()
        // The backlog must not set the limit after this.
        if (Thread.currentThread() !== thread) thread.join(100)
    }

    private fun fail(message: String, e: Throwable) {
        Log.w(tag, message, e)
        runCatching { callback.onError(message) }
        stop()
    }

    private val onRefresh = object : Choreographer.FrameCallback {
        override fun doFrame(frameTimeNanos: Long) {
            if (!running) return
            choreographer.postFrameCallback(this)

            val delta = frameTimeNanos - lastRefreshNs
            lastRefreshNs = frameTimeNanos
            // The shortest recent gap is the refresh period; longer ones are missed callbacks.
            if (delta in 3_000_000L..50_000_000L && (refreshNs == 0L || delta < refreshNs)) {
                refreshNs = delta
            } else if (refreshNs > 0L) {
                refreshNs += refreshNs / 2000 // follow a lower refresh rate slowly
            }
            val steps = if (refreshNs > 0L) (delta.toDouble() / refreshNs).roundToInt() else 1
            refreshIndex += steps.coerceIn(1, 1000)

            val minGapNs = 1_000_000_000L / maxFps.coerceIn(15, 240)
            if (frameTimeNanos - lastCaptureNs < minGapNs * 9 / 10) return
            if (cadence.resting) backlog?.whileStill(frameTimeNanos, refreshNs)
            if (!cadence.shouldCapture(refreshIndex)) return
            captureOnce(frameTimeNanos)
        }
    }

    private fun captureOnce(frameTimeNanos: Long) {
        val buffer = runCatching { capture() }
            .onFailure {
                Log.w(tag, "capture failed", it)
                runCatching { callback.onError("Screen capture failed: ${it.message ?: it.javaClass.simpleName}") }
            }
            .getOrNull() ?: return
        val frameTimeNs = if (lastCaptureNs > 0L) frameTimeNanos - lastCaptureNs else 0L
        lastCaptureNs = frameTimeNanos
        try {
            callback.onFrameMetrics(frameTimeNanos, frameTimeNs, 0L)
            val before = cadence.divisor
            val isNew = callback.onFrame(buffer, frameTimeNanos)
            cadence.onCaptured(refreshIndex, isNew)
            if (cadence.divisor != before && cadenceLogs < 40) {
                cadenceLogs++
                Log.i(tag, "capturing every ${cadence.divisor} refreshes of ${refreshNs / 1000} us")
            }
        } catch (t: Throwable) {
            Log.w(tag, "frame callback failed", t)
            stop()
        } finally {
            runCatching { buffer.close() }
        }
    }
}
