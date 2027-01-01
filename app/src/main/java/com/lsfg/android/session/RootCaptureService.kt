package com.lsfg.android.session

import android.content.Intent
import android.os.IBinder
import android.view.SurfaceControl
import com.lsfg.android.shizuku.IShizukuCaptureService
import com.lsfg.android.shizuku.IShizukuFrameCallback
import com.topjohnwu.superuser.ipc.RootService

class RootCaptureService : RootService() {

    override fun onBind(intent: Intent): IBinder = Impl()

    inner class Impl : IShizukuCaptureService.Stub() {

        private var loop: VsyncCaptureLoop? = null

        override fun startCapture(
            targetUid: Int,
            width: Int,
            height: Int,
            maxFps: Int,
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

        override fun describeBackend(): String =
            "root uid=${android.os.Process.myUid()} sdk=${android.os.Build.VERSION.SDK_INT}"

        override fun destroy() {
            stopCapture()
            System.exit(0)
        }
    }

    companion object {
        private const val TAG = "RootCaptureService"
    }
}
