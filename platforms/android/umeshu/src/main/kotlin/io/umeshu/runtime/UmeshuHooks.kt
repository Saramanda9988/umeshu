package io.umeshu.runtime

import java.io.File

/**
 * Lifecycle hooks invoked by [UmeshuRuntime] in the host/manager process.
 *
 * Hooks never execute inside the Wine/game process. Synchronous pre-execution hooks
 * ([onDetected], [beforePrefixInit], [afterPrefixInit], [beforeLaunch]) run on the caller or
 * session worker thread; UI-facing observation hooks ([afterLaunch], [onFrame], [onLifecycle],
 * [onExit]) are delivered on the Android main thread.
 */
interface UmeshuHooks {
    fun onDetected(gameDir: File, facts: GameFacts): GameFacts = facts
    fun beforePrefixInit(prefixDir: File, plan: LaunchPlan) {}
    fun afterPrefixInit(prefixDir: File, plan: LaunchPlan) {}
    fun beforeLaunch(plan: LaunchPlan): LaunchPlan = plan
    fun afterLaunch(handle: GameHandle, plan: LaunchPlan) {}
    fun onFrame(snapshot: SurfaceSnapshot) {}
    fun onLifecycle(state: GameState) {}
    fun onExit(title: String, exitCode: Int?, abnormal: Boolean, logDir: File?) {}

    companion object {
        val NONE: UmeshuHooks = object : UmeshuHooks {}
    }
}
