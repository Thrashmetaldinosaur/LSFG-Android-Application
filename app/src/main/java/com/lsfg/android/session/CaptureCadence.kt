package com.lsfg.android.session

import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * Finds out on which display refreshes a game shows something new.
 *
 * It starts by asking for every refresh. Once new pictures come every [divisor]
 * refreshes on average, it asks for those only. A missing picture is looked for
 * again on the next refresh, because games under load are often just late.
 *
 * While the picture stands still the rhythm is kept too: a game goes on drawing in the
 * same rhythm. Watching every refresh then would make the first pictures after the pause
 * late, because each extra look takes GPU time.
 *
 * Hiccups must not end the rhythm: watching every refresh costs the GPU time that
 * the game needs, which causes more hiccups. Only pictures that keep missing, or
 * extra looks in between (every [PROBE_EVERY] pictures) that keep finding
 * something, do.
 */
class CaptureCadence {
    /** Refreshes between two captures: 1 while watching every refresh. */
    var divisor = 1
        private set

    // While watching every refresh: the refreshes that had something new.
    private val recent = ArrayDeque<Long>()

    private var next = 0L
    private var sinceProbe = 0
    private var probing = false
    private var extraFound = 0
    private var foundEarly = false
    private var earlyInRow = 0
    private var retrying = false
    private var lateInRow = 0
    private var hitsInRow = 0
    private var gone = 0
    private var goneInRow = 0
    /** Nothing new for a while: the picture stands still. */
    var resting = false
        private set
    private var settling = false // just went on after that, maybe on another beat

    fun shouldCapture(refresh: Long): Boolean {
        if (divisor == 1) return true
        probing = false
        if (resting) return refresh >= next
        if (sinceProbe >= PROBE_EVERY && refresh == next - 1) {
            probing = true
            return true
        }
        return refresh >= next
    }

    /** [isNew] is false when the picture was the same as the one before it. */
    fun onCaptured(refresh: Long, isNew: Boolean) {
        if (divisor == 1) {
            if (isNew) watch(refresh)
            return
        }
        if (resting) {
            if (isNew) {
                resting = false
                goneInRow = 0
                gone = 0
                retrying = false
                settling = true
                sinceProbe = PROBE_EVERY // check the beat right away
                if (divisor == 2) while (next <= refresh) next += 2 else next = refresh + divisor
            } else {
                // A slow game can go on in between, so look more often there.
                while (next <= refresh) next += if (divisor % 2 == 0) 2 else 1
            }
            return
        }
        if (probing) {
            sinceProbe = 0
            foundEarly = isNew // the next capture tells what it was
            if (!isNew) {
                extraFound = 0
                settling = false
            }
            return
        }
        if (foundEarly) {
            foundEarly = false
            sinceProbe = if (settling) PROBE_EVERY else PROBE_EVERY - 3 // look again soon
            if (isNew) {
                // Something new on both: the game got faster.
                if (++extraFound >= EXTRA_LIMIT) {
                    watchAll()
                    return
                }
            } else {
                // Nothing since: this picture just came early.
                extraFound = 0
                while (next <= refresh) next += divisor
                if (++earlyInRow >= if (settling) 2 else SHIFT_AFTER) {
                    next-- // always early: that is the beat now
                    earlyInRow = 0
                    settling = false
                }
                return
            }
        } else if (isNew && retrying) {
            earlyInRow = 0
        }
        if (!isNew) {
            hitsInRow = 0
            if (!retrying) {
                retrying = true // `next` stays, so the next refresh is captured
                return
            }
            if (++goneInRow >= REST_AFTER) {
                resting = true
                next = refresh - 1 + divisor // on the beat again, this was the look after it
                return
            }
            if (++gone >= GONE_LIMIT) {
                watchAll()
                return
            }
        } else {
            goneInRow = 0
            sinceProbe++
            if (++hitsInRow >= STEADY_AFTER) gone = 0
            lateInRow = if (retrying) lateInRow + 1 else 0
            if (lateInRow >= SHIFT_AFTER) {
                next = refresh // always late: that is the beat now
                lateInRow = 0
            }
        }
        retrying = false
        // Stay on the same beat, also after a late picture or a late callback.
        while (next <= refresh) next += divisor
    }

    private fun watch(refresh: Long) {
        recent.addLast(refresh)
        if (recent.size > WINDOW) recent.removeFirst()
        if (recent.size < WINDOW) return
        val average = (recent.last() - recent.first()).toDouble() / (WINDOW - 1)
        val rounded = average.roundToInt()
        if (rounded !in 2..MAX_DIVISOR || abs(average - rounded) > TOLERANCE) return
        if (recent.zipWithNext().any { (a, b) -> abs(b - a - rounded) > 1 }) return
        // Under load pictures jump around a little: use the most common beat.
        val beat = recent.groupingBy { it % rounded }.eachCount().maxByOrNull { it.value }!!.key
        divisor = rounded
        next = refresh + 1
        while (next % rounded != beat) next++
        sinceProbe = 0
        extraFound = 0
        foundEarly = false
        earlyInRow = 0
        retrying = false
        lateInRow = 0
        hitsInRow = 0
        gone = 0
        goneInRow = 0
        resting = false
        settling = false
    }

    private fun watchAll() {
        divisor = 1
        recent.clear()
    }

    private companion object {
        const val WINDOW = 16
        const val TOLERANCE = 0.15
        const val SHIFT_AFTER = 4
        const val GONE_LIMIT = 8
        const val REST_AFTER = 3
        const val STEADY_AFTER = 12
        const val PROBE_EVERY = 30
        const val EXTRA_LIMIT = 3
        const val MAX_DIVISOR = 4
    }
}
