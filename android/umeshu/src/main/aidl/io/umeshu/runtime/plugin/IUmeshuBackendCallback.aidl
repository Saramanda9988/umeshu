package io.umeshu.runtime.plugin;

oneway interface IUmeshuBackendCallback {
    void onLifecycleEvent(String sessionId, String stateJson);
    void onFrameStats(String sessionId, String snapshotJson);
    void onExit(String sessionId, String exitJson);
}
