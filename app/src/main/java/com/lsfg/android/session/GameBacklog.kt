package com.lsfg.android.session

import android.os.IBinder
import android.os.Parcel
import android.os.ParcelFileDescriptor
import android.os.SystemClock
import android.util.Log

/**
 * Keeps the frames of a game with a frame rate limit from piling up.
 *
 * Most games run a tiny bit faster than the limit. Their finished frames then wait in line
 * for the screen, longer and longer, until the line is full: up to 25 ms of extra delay.
 * Lifting the limit for one refresh shows one waiting frame early and makes the line one
 * frame shorter. That is done while the picture stands still, so nobody sees it.
 *
 * Needs root. Call from one thread.
 */
class GameBacklog(
    private val tag: String,
    private val uid: Int,
    private val packages: List<String>,
    private val limit: Int,
) {
    private val display: IBinder? = runCatching {
        Class.forName("android.os.ServiceManager").getMethod("getService", String::class.java)
            .invoke(null, "SurfaceFlinger") as? IBinder
    }.getOrNull()
    private var layer: String? = null
    private var nextLookNs = 0L

    /** Call at each refresh while nothing moves. */
    fun whileStill(nowNs: Long, refreshNs: Long) {
        if (nowNs < nextLookNs || refreshNs <= 0L || limit <= 0) return
        nextLookNs = nowNs + LOOK_EVERY_NS
        val waiting = runCatching { waitingNs(nowNs) }.getOrElse {
            Log.w(tag, "no frame times of the game", it)
            nextLookNs = Long.MAX_VALUE
            return
        } ?: return
        val frameNs = 1_000_000_000L / limit
        // What is left must still be enough for the next frame to be on time.
        if (waiting - frameNs < refreshNs * 4 / 3) return
        Log.i(tag, "game frames wait ${waiting / 1_000_000} ms, showing one early")
        setLimit(0)
        SystemClock.sleep(refreshNs * 5 / 4 / 1_000_000)
        setLimit(limit)
    }

    /** Typical time from a game's frame being handed over to it being on screen. */
    private fun waitingNs(nowNs: Long): Long? {
        val name = layer ?: findLayer()?.also { layer = it } ?: return null
        val last = times(name).takeLast(FRAMES)
        if (last.size < FRAMES || nowNs - last.last().second > LOOK_EVERY_NS) {
            layer = null // the game stopped drawing or has a new window
            return null
        }
        return last.map { (handedOver, shown) -> shown - handedOver }.sorted()[2]
    }

    private fun findLayer(): String? = dump("--list").lines()
        .filter { line -> packages.any { it in line } }
        .maxByOrNull { times(it).lastOrNull()?.second ?: 0L }

    private fun times(name: String): List<Pair<Long, Long>> = dump("--latency", name).lines().drop(1).mapNotNull {
        val n = it.trim().split(Regex("\\s+")).mapNotNull(String::toLongOrNull)
        if (n.size == 3 && n[1] > 0L && n[1] < Long.MAX_VALUE) n[0] to n[1] else null
    }

    private fun dump(vararg args: String): String {
        val (read, write) = ParcelFileDescriptor.createPipe()
        write.use { display!!.dumpAsync(it.fileDescriptor, arrayOf(*args)) }
        return ParcelFileDescriptor.AutoCloseInputStream(read).bufferedReader().use { it.readText() }
    }

    private fun setLimit(fps: Int) {
        val data = Parcel.obtain()
        try {
            data.writeInterfaceToken("android.ui.ISurfaceComposer")
            data.writeInt(uid)
            data.writeFloat(fps.toFloat())
            display?.transact(LIMIT_APP, data, null, 0)
        } finally {
            data.recycle()
        }
    }

    private companion object {
        const val LOOK_EVERY_NS = 500_000_000L
        const val FRAMES = 20
        const val LIMIT_APP = 1039 // see RootAccess.limitFrameRate
    }
}
