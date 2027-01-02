package com.lsfg.android.session

import android.animation.ValueAnimator
import android.content.Context
import android.graphics.PixelFormat
import android.graphics.Point
import android.graphics.Rect
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.util.Log
import android.view.Gravity
import android.view.View
import android.view.WindowManager
import android.widget.TextView
import com.lsfg.android.R
import com.lsfg.android.prefs.DrawerEdge
import com.lsfg.android.prefs.LsfgPreferences

/**
 * What the two pull-out panels ([SettingsDrawerOverlay], [LauncherDotOverlay]) share: a strip in
 * the middle of a screen edge that stays invisible. A small bar shows where it is for a few
 * seconds, the first times with a line of text beside it, then nothing covers the game.
 */
internal class EdgePull(
    private val ctx: Context,
    private val wm: WindowManager,
    private val layoutType: Int,
    private val edge: DrawerEdge,
    private val handle: View,
) {
    private var fade: ValueAnimator? = null
    private var hint: View? = null

    /** Shows the bar, and the first times also [text] when it is given. */
    fun showBriefly(text: String? = null) {
        hide()
        val withHint = text != null && LsfgPreferences(ctx).takeEdgeHint()
        if (withHint) addHint(text!!)
        handle.visibility = View.VISIBLE
        handle.alpha = 1f
        fade = ValueAnimator.ofFloat(1f, 0f).apply {
            startDelay = if (withHint) HINT_SHOWN_MS else HANDLE_SHOWN_MS
            duration = 600
            addUpdateListener {
                val v = it.animatedValue as Float
                handle.alpha = v
                hint?.alpha = v
                if (it.animatedFraction >= 1f) {
                    handle.visibility = View.GONE
                    removeHint()
                }
            }
            start()
        }
    }

    fun hide() {
        fade?.cancel()
        fade = null
        handle.visibility = View.GONE
        removeHint()
    }

    /**
     * Android would take a swipe that starts here as "back", or bring up its bars. It decides
     * only after the swipe has gone some way, when the window may already cover the screen while
     * Android still has the rectangles of the strip. So both are always given: where the strip is
     * in its own small window and where it is in one that covers the screen.
     */
    fun keepFromSystem(root: View) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q) return
        root.addOnLayoutChangeListener { v, _, _, _, _, _, _, _, _ ->
            val screen = Point()
            @Suppress("DEPRECATION")
            wm.defaultDisplay.getRealSize(screen)
            val w = dp(if (isVertical(edge)) STRIP_WIDTH_DP else STRIP_LENGTH_DP)
            val h = dp(if (isVertical(edge)) STRIP_LENGTH_DP else STRIP_WIDTH_DP)
            val x = when (edge) {
                DrawerEdge.LEFT -> 0
                DrawerEdge.RIGHT -> screen.x - w
                else -> (screen.x - w) / 2
            }
            val y = when (edge) {
                DrawerEdge.TOP -> 0
                DrawerEdge.BOTTOM -> screen.y - h
                else -> (screen.y - h) / 2
            }
            v.systemGestureExclusionRects = listOf(Rect(0, 0, w, h), Rect(x, y, x + w, y + h))
        }
    }

    private fun addHint(text: String) {
        val view = TextView(ctx).apply {
            this.text = text
            setTextColor(0xFFFFFFFF.toInt())
            textSize = 14f
            setPadding(dp(12), dp(8), dp(12), dp(8))
            background = GradientDrawable().apply {
                setColor(0xE6101820.toInt())
                cornerRadius = dp(10).toFloat()
            }
        }
        val lp = WindowManager.LayoutParams(
            WindowManager.LayoutParams.WRAP_CONTENT,
            WindowManager.LayoutParams.WRAP_CONTENT,
            layoutType,
            WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE or
                WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE or
                WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN,
            PixelFormat.TRANSLUCENT,
        ).apply {
            gravity = stripGravity(edge)
            if (isVertical(edge)) x = dp(STRIP_WIDTH_DP) else y = dp(STRIP_WIDTH_DP)
        }
        runCatching { wm.addView(view, lp) }
            .onSuccess { hint = view }
            .onFailure { Log.w(TAG, "hint not shown", it) }
    }

    private fun removeHint() {
        val view = hint ?: return
        hint = null
        runCatching { wm.removeView(view) }
    }

    private fun dp(v: Int): Int = (v * ctx.resources.displayMetrics.density).toInt()

    companion object {
        private const val TAG = "EdgePull"
        const val STRIP_WIDTH_DP = 20
        /** As much of an edge as Android lets an app keep from the back gesture. */
        const val STRIP_LENGTH_DP = 200
        private const val HANDLE_SHOWN_MS = 4000L
        private const val HINT_SHOWN_MS = 7000L

        fun isVertical(edge: DrawerEdge) = edge == DrawerEdge.LEFT || edge == DrawerEdge.RIGHT

        fun stripGravity(edge: DrawerEdge): Int = when (edge) {
            DrawerEdge.LEFT -> Gravity.CENTER_VERTICAL or Gravity.START
            DrawerEdge.RIGHT -> Gravity.CENTER_VERTICAL or Gravity.END
            DrawerEdge.TOP -> Gravity.TOP or Gravity.CENTER_HORIZONTAL
            DrawerEdge.BOTTOM -> Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL
        }

        fun settingsHint(ctx: Context): String = ctx.getString(R.string.edge_hint_settings)
        fun launcherHint(ctx: Context): String = ctx.getString(R.string.edge_hint_launcher)
    }
}
