package io.umeshu.runtime;

import android.os.IBinder;
import android.view.Surface;

interface ISurfaceDelivery {
    int getRendererPid();
    boolean startSession(String socketPath, String turnipPath);
    IBinder getNativeWindowBinder();
    int deliverJavaSurface(in Surface surface, int generation, int width, int height, int producer, int flags);
    int releaseSurface(int generation, int reason);
    void shutdown();
}
