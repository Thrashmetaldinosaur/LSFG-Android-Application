package com.lsfg.android.session

import android.animation.ValueAnimator
import android.content.Context
import android.graphics.PixelFormat
import android.graphics.Rect
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.util.Log
import android.view.Gravity
import android.view.View
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.TextView
import com.lsfg.android.R
import com.lsfg.android.prefs.DrawerEdge
import com.lsfg.android.prefs.LsfgPreferences

/**
 * What the two pull-out panels ([SettingsDrawerOverlay], [LauncherDotOverlay]) share: an
 * invisible strip in the middle of a screen edge that takes the swipe. A small bar shows where it
 * is for a few seconds, the first times with a line of text beside it, then nothing covers the
 * game.
 *
 * The strip has a small window of its own that never changes. Android decides only after a swipe
 * has gone some way whether it was "back" or a wish to see its bars, and looks up then which areas
 * it must leave alone. A window that is just growing to hold the panel still has the old ones.
 */
internal class EdgePull(
    private val ctx: Context,
    private val wm: WindowManager,
    private val layoutType: Int,
    private val edge: DrawerEdge,
    private val handle: View,
    handleParams: FrameLayout.LayoutParams,
    onTouch: View.OnTouchListener,
) {
    private val strip = FrameLayout(ctx).apply {
        addView(handle, handleParams)
        setOnTouchListener(onTouch)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            addOnLayoutChangeListener { v, left, top, right, bottom, _, _, _, _ ->
                v.systemGestureExclusionRects = listOf(Rect(0, 0, right - left, bottom - top))
            }
        }
    }
    private var fade: ValueAnimator? = null
    private var hint: View? = null

    /** Call after the panel's window was added, so that the strip lies above it. */
    fun attach() {
        val vertical = isVertical(edge)
        val lp = WindowManager.LayoutParams(
            dp(if (vertical) STRIP_WIDTH_DP else STRIP_LENGTH_DP),
            dp(if (vertical) STRIP_LENGTH_DP else STRIP_WIDTH_DP),
            layoutType,
            WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE or
                WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN or
                WindowManager.LayoutParams.FLAG_LAYOUT_NO_LIMITS or
                WindowManager.LayoutParams.FLAG_HARDWARE_ACCELERATED,
            PixelFormat.TRANSLUCENT,
        ).apply {
            gravity = stripGravity(edge)
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
                layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
            }
        }
        runCatching { wm.addView(strip, lp) }
            .onFailure { Log.w(TAG, "strip not added", it) }
    }

    fun detach() {
        hideBar()
        runCatching { wm.removeView(strip) }
    }

    /** Takes the strip away while there is nothing to open the panel for. */
    fun setActive(active: Boolean) {
        if (!active) hideBar()
        strip.visibility = if (active) View.VISIBLE else View.GONE
    }

    /** Shows the bar, and the first times also [text] when it is given. */
    fun showBriefly(text: String? = null) {
        hideBar()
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

    fun hideBar() {
        fade?.cancel()
        fade = null
        handle.visibility = View.GONE
        removeHint()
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
