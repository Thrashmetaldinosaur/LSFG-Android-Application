package com.lsfg.android.session

import android.util.Log
import android.view.SurfaceControl

/**
 * Lets touches through to the game, for the root and Shizuku services.
 *
 * Since Android 12 a touch that passes through another app's opaque window is dropped.
 * That protects against apps that trick people into tapping something they can't see,
 * so only the system can mark a window as trusted. What is inside the window, such as
 * the layer with the frames, is then trusted too. Apps can't call this themselves.
 */
internal object TrustedOverlay {
    private const val TAG = "TrustedOverlay"

    fun apply(window: SurfaceControl?) {
        if (window == null) return
        runCatching {
            SurfaceControl.Transaction().use { t ->
                t.javaClass.getMethod(
                    "setTrustedOverlay",
                    SurfaceControl::class.java,
                    Boolean::class.javaPrimitiveType,
                ).invoke(t, window, true)
                t.apply()
            }
            Log.i(TAG, "touches pass through the overlay")
        }.onFailure { Log.w(TAG, "overlay not trusted, touches may be dropped", it) }
        runCatching { window.release() }
    }
}
