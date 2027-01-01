package io.umeshu.runtime

import android.os.IBinder
import android.view.Surface

object UmeshuHostBridge {
    init { System.loadLibrary("umeshu_android_jni") }

    external fun nativeDiagnosticsOpen(directory: String): String?
    external fun nativeDiagnosticsRead(handle: Long, context: String, finish: Boolean): String?
    external fun nativeProbeVulkan(turnipPath: String?): String
    external fun nativeCreateHostSession(socketPath: String, contentWidth: Int, contentHeight: Int): Long
    external fun nativeDestroyHostSession(handle: Long)
    external fun nativeAcceptRenderer(handle: Long, displayW: Int, displayH: Int, maxRefreshMhz: Int, timeoutMs: Int): Int
    external fun nativeStartHostLoop(handle: Long, displayW: Int, displayH: Int, maxRefreshMhz: Int): Int
    external fun nativeSetContentSize(handle: Long, contentW: Int, contentH: Int): Boolean
    external fun nativeSetViewSize(handle: Long, viewW: Int, viewH: Int, outRect: IntArray): Boolean
    external fun nativeSetScalingMode(handle: Long, mode: Int, outRect: IntArray): Boolean
    external fun nativeSetUpscalerMode(handle: Long, mode: Int): Boolean
    external fun nativeSetDamageOverlay(handle: Long, enabled: Boolean): Boolean
    external fun nativeSetFrameDedupEnabled(handle: Long, enabled: Boolean): Boolean
    external fun nativeMapTouch(handle: Long, viewX: Float, viewY: Float, outMapped: IntArray): Boolean
    external fun nativeAttachHostSurface(handle: Long, surface: Surface, generation: Int, viewW: Int, viewH: Int, producer: Int, flags: Int): Int
    external fun nativeDetachHostSurface(handle: Long, generation: Int, reason: Int): Int
    external fun nativeEnableContentCapture(handle: Long)
    external fun nativeContentBuffer(handle: Long, meta: LongArray): android.hardware.HardwareBuffer?
    external fun nativeGetHostSnapshot(handle: Long, outStats: LongArray): Boolean
    external fun nativeSetVideoHint(handle: Long, active: Boolean): Boolean
    external fun nativeGetPresenterDiagnostic(handle: Long): String?
    external fun nativeGetRenderTiming(handle: Long, generation: Int, outTiming: LongArray): Boolean
    external fun nativeGetPresenterStats(handle: Long, outStats: LongArray): Boolean
    external fun nativeSendSurfaceDelivered(handle: Long, generation: Int, width: Int, height: Int, producer: Int, deliveryMode: Int, flags: Int): Int
    external fun nativeSendSurfaceRelease(handle: Long, generation: Int, reason: Int): Int
    external fun nativeSendProducerSwitch(handle: Long, generation: Int, targetProducer: Int, flags: Int): Int
    external fun nativeSendInputEvent(handle: Long, kind: Int, contentX: Int, contentY: Int, code: Int, value: Int): Int
    external fun nativeSendLifecycleCmd(handle: Long, command: Int, epoch: Int): Int
    external fun nativePollSurfaceAck(handle: Long, timeoutMs: Int, outAck: LongArray): Int
    external fun nativeDeliverWindowViaAParcel(binder: IBinder, surface: Surface, generation: Int, width: Int, height: Int, producer: Int, flags: Int): Int
    external fun nativeDetectGameDir(gameDir: String): String?
    external fun nativeMigrateLegacyProfile(legacyJson: String): String?
    external fun nativeLinkPrefixModules(prefix: String, wineDllDir: String, wineserver: String): String
    external fun nativePlanLaunch(factsJson: String, settingsJson: String, capsJson: String): String
    external fun nativePlanLaunchWithOverrides(
        factsJson: String,
        settingsJson: String,
        overridesJson: String?,
        capsJson: String,
    ): String
    external fun nativeValidateLaunchPlan(planJson: String): String?
    external fun nativeApplyLaunchOverrides(planJson: String, overridesJson: String): String
    external fun nativePatchRegistry(prefix: String, entriesJson: String): String?
    external fun nativePruneDesktopServices(prefix: String): String?
    external fun nativePrefixResolveDir(prefixRoot: String, prefixId: String): String
    external fun nativePrefixList(prefixRoot: String): String
    external fun nativePrefixGet(prefixRoot: String, prefixId: String): String
    external fun nativePrefixDelete(prefixRoot: String, prefixId: String): String?
    external fun nativePrefixReset(prefixRoot: String, prefixId: String): String?
    external fun nativePrefixDiscoverSaves(prefixRoot: String, prefixId: String): String
    external fun nativePrefixDiscoverSavesWithGame(
        prefixRoot: String,
        prefixId: String,
        gameDir: String,
    ): String
    external fun nativeMountDiscImage(prefix: String, source: String): String
    external fun nativeUnmountPrefixDiscs(prefix: String): String?
    external fun nativePrefixValidTemplate(directory: String, bundled: Boolean): Boolean
    external fun nativePrefixInstallRuntime(templateDir: String?, prefix: String, wineDir: String, wineserver: String): String?
    external fun nativePrefixDisableAutoUpdate(prefix: String): String?
    external fun nativePrefixStripTemplateBinaries(dir: String): String?
    external fun nativePrefixPreparePlannedFiles(prefix: String, planJson: String): String?
    external fun nativePrefixStageFile(prefix: String, sourcePath: String, targetInPrefix: String, mode: Int, forceCopy: Boolean): String?
    external fun nativePrefixUpdateLiveFps(prefix: String, planJson: String, fps: Int): String?
    external fun nativeFontFamiliesJson(fontPath: String): String?
    external fun nativeSettingsSchema(): String?
    external fun nativeIsArm64ecDll(path: String): Boolean
    external fun nativeParsePeArch(header: ByteArray): Int
    external fun nativeGetPageSize(): Long
}
