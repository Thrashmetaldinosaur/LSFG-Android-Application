package com.lsfg.android.shizuku;

import android.view.SurfaceControl;
import com.lsfg.android.shizuku.IShizukuFrameCallback;

interface IShizukuCaptureService {
    void startCapture(int targetUid, int width, int height, int maxFps, int gameFpsLimit, IShizukuFrameCallback callback) = 1;
    void stopCapture() = 2;
    String describeBackend() = 3;
    oneway void trustOverlay(in SurfaceControl window) = 4;
    boolean isAppVisible(int uid) = 5;
    void destroy() = 16777114;
}
