package com.lsfg.android.session

import android.view.SurfaceControl
import com.lsfg.android.shizuku.IShizukuCaptureService
import com.lsfg.android.shizuku.IShizukuFrameCallback

class ShizukuCaptureUserService : IShizukuCaptureService.Stub() {

    private var loop: VsyncCaptureLoop? = null

    override fun startCapture(
        targetUid: Int,
        width: Int,
        height: Int,
        maxFps: Int,
        gameFpsLimit: Int,
        callback: IShizukuFrameCallback,
    ) {
        stopCapture()
        loop = VsyncCaptureLoop(TAG, maxFps, callback) {
            PrivilegedScreenCapture(width, height, targetUid)::captureHardwareBuffer
        }.also { it.start() }
    }

    override fun stopCapture() {
        loop?.stop()
        loop = null
    }

    override fun trustOverlay(window: SurfaceControl?) = TrustedOverlay.apply(window)

    /** Not watched here: this service has no context to ask with. */
    override fun isAppVisible(uid: Int): Boolean = true

    override fun describeBackend(): String {
        return "uid=${android.os.Process.myUid()} sdk=${android.os.Build.VERSION.SDK_INT}"
    }

    override fun destroy() {
        stopCapture()
        System.exit(0)
    }

    companion object {
        private const val TAG = "ShizukuUserCapture"
    }
}
