package com.lsfg.android.session

import android.content.Context
import android.hardware.display.DisplayManager
import android.view.Display
import kotlin.math.roundToInt

/** The frame limits offered in the settings, in frames per second. */
object FpsLimit {
    /**
     * For game and generated frames together: the usual rates, and the ones this screen can
     * show evenly. Empty for a 60 Hz screen, where there is nothing to choose.
     */
    fun total(ctx: Context): List<Int> {
        val full = full(ctx)
        if (full <= 60) return emptyList()
        return (listOf(60, 90, 120, 144, full) + fractions(full, 40)).distinct().sorted()
    }

    /**
     * For what the game itself draws, 0 = no limit. Android can only hold an app to a whole
     * fraction of the refresh rate.
     */
    fun game(ctx: Context): List<Int> = fractions(full(ctx), 30).sorted() + 0

    /** [limit] for this screen: 0 when the screen does not show more anyway. */
    fun onScreen(ctx: Context, limit: Int): Int = if (limit >= full(ctx)) 0 else limit

    /** The screen's highest refresh rate, which the overlay asks for. */
    fun full(ctx: Context): Int {
        val display = (ctx.getSystemService(Context.DISPLAY_SERVICE) as DisplayManager)
            .getDisplay(Display.DEFAULT_DISPLAY) ?: return 60
        return (display.supportedModes.maxOfOrNull { it.refreshRate } ?: display.refreshRate).roundToInt()
    }

    private fun fractions(full: Int, lowest: Int): List<Int> =
        generateSequence(2) { it + 1 }.map { full / it }.takeWhile { it >= lowest }.toList()
}
