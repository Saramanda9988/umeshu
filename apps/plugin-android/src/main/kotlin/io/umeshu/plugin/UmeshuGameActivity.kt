package io.umeshu.plugin

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.os.Bundle
import android.view.Gravity
import android.view.ViewGroup.LayoutParams
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.Toast
import android.window.OnBackInvokedCallback
import android.window.OnBackInvokedDispatcher
import io.umeshu.plugin.PluginSessionRegistry.Session
import io.umeshu.runtime.GameSettings
import io.umeshu.runtime.GameState
import io.umeshu.runtime.LaunchOverrides
import io.umeshu.runtime.LaunchPlan
import io.umeshu.runtime.LiveSettingsPatch
import io.umeshu.runtime.ScalingMode
import io.umeshu.runtime.SurfaceSnapshot
import io.umeshu.runtime.UmeshuHooks
import io.umeshu.runtime.UmeshuSurfaceView
import io.umeshu.runtime.plugin.UmeshuPluginContract as Contract
import java.io.File
import java.util.UUID
import java.util.concurrent.Executors
import java.util.concurrent.Future

class UmeshuGameActivity : Activity() {
    private val executor = Executors.newSingleThreadExecutor()
    private val runtime get() = PluginSessionRegistry.runtime(this)
    private lateinit var root: FrameLayout
    private lateinit var surfaceView: UmeshuSurfaceView
    private var session: Session? = null
    private var planning: Future<*>? = null
    private var overlay: LinearLayout? = null
    private var exitDialog: AlertDialog? = null
    private val back = OnBackInvokedCallback { confirmStop() }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.setDecorFitsSystemWindows(false)
        window.insetsController?.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        surfaceView = UmeshuSurfaceView(this)
        root = FrameLayout(this)
        root.addView(surfaceView)
        setContentView(root)
        onBackInvokedDispatcher.registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, back)
        startGame(intent)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        startGame(intent)
    }

    private fun startGame(intent: Intent) {
        val id = intent.getStringExtra(Contract.EXTRA_SESSION_ID)?.takeUnless(String::isBlank)
            ?: UUID.randomUUID().toString()
        if (session?.id == id) return

        exitDialog?.dismiss()
        overlay?.let(root::removeView)
        overlay = null
        val gamePath = intent.getStringExtra(Contract.EXTRA_GAME_DIR)
        val dir = File(gamePath.orEmpty())
        val title = intent.getStringExtra(Contract.EXTRA_TITLE)?.takeUnless(String::isBlank) ?: dir.name
        val planJson = intent.getStringExtra(Contract.EXTRA_LAUNCH_PLAN_JSON)
        val settingsJson = intent.getStringExtra(Contract.EXTRA_SETTINGS_JSON)
        val overridesJson = intent.getStringExtra(Contract.EXTRA_OVERRIDES_JSON)
        val showOverlay = intent.getBooleanExtra(Contract.EXTRA_SHOW_OVERLAY, false)

        planning?.cancel(true)
        val next = Session(id, title, dir, ::cancelPlanning)
        session = next
        PluginSessionRegistry.begin(next)
        surfaceView.requestFocus()
        planning = executor.submit {
            val result = runCatching {
                val gameDir = gamePath.gameDirectory()
                val plan = if (planJson.isNullOrBlank()) {
                    val settings = settingsJson?.takeUnless(String::isBlank)?.let(GameSettings::fromJson) ?: GameSettings()
                    runtime.plan(runtime.detect(gameDir).getOrThrow(), settings).getOrThrow()
                } else {
                    LaunchPlan.fromJson(planJson)
                }
                val effective = if (overridesJson.isNullOrBlank()) plan
                    else runtime.applyOverrides(plan, LaunchOverrides.fromJson(overridesJson)).getOrThrow()
                runtime.validatePlan(effective).getOrThrow()
                effective
            }
            runOnUiThread {
                if (session !== next || next.finished || isFinishing || isDestroyed) return@runOnUiThread
                planning = null
                result.mapCatching { plan ->
                    next.handle = runtime.launch(title, dir, plan, surfaceView, hooks(next))
                    if (showOverlay) showOverlay(next, plan)
                }.onFailure { error ->
                    next.handle?.stop()
                    val message = error.message ?: error.javaClass.simpleName
                    PluginSessionRegistry.lifecycle(next, GameState.Failed(title, message, null))
                    complete(next, null, true, null, message)
                }
            }
        }
    }

    private fun hooks(owner: Session) = object : UmeshuHooks {
        override fun onLifecycle(state: GameState) {
            if (!owner.finished) PluginSessionRegistry.lifecycle(owner, state)
        }

        override fun onFrame(snapshot: SurfaceSnapshot) = PluginSessionRegistry.frame(owner, snapshot)

        override fun onExit(title: String, exitCode: Int?, abnormal: Boolean, logDir: File?) {
            val summary = when (val state = owner.state) {
                is GameState.Exited -> state.summary
                is GameState.Failed -> state.error
                else -> "$title exited"
            }
            complete(owner, exitCode, abnormal, logDir, summary)
        }
    }

    private fun cancelPlanning(owner: Session) {
        if (session === owner) planning?.cancel(true)
        val summary = "Stopped ${owner.title} before launch"
        PluginSessionRegistry.lifecycle(owner, GameState.Exited(owner.title, null, false, summary, null))
        complete(owner, null, false, null, summary)
    }

    private fun complete(owner: Session, exitCode: Int?, abnormal: Boolean, logDir: File?, summary: String) {
        if (owner.finished) return
        PluginSessionRegistry.exit(owner, exitCode, abnormal, logDir, summary)
        if (session !== owner || isDestroyed) return
        session = null
        setResult(RESULT_OK, Intent().apply {
            putExtra(Contract.EXTRA_SESSION_ID, owner.id)
            putExtra(Contract.EXTRA_RESULT_EXIT_CODE, exitCode ?: -1)
            putExtra(Contract.EXTRA_RESULT_ABNORMAL, abnormal)
            putExtra(Contract.EXTRA_RESULT_LOG_DIR, logDir?.path)
            putExtra(Contract.EXTRA_RESULT_SUMMARY, summary)
        })
        if (abnormal) Toast.makeText(this, summary, Toast.LENGTH_LONG).show()
        finish()
    }

    private fun showOverlay(owner: Session, plan: LaunchPlan) {
        val bar = LinearLayout(this)
        overlay = bar
        fun button(label: String, click: (Button) -> Unit) {
            bar.addView(Button(this).apply {
                text = label
                setOnClickListener { click(this) }
            })
        }

        val caps = listOf(0, 30, 60, 120)
        var cap = plan.liveControls.initialTargetFps ?: 0
        fun fpsLabel() = "FPS: ${if (cap == 0) "∞" else cap.toString()}"
        button(fpsLabel()) { button ->
            val next = caps[(caps.indexOf(cap) + 1) % caps.size]
            owner.handle?.updateLiveSettings(LiveSettingsPatch(frameRateCap = next))
                ?.onSuccess {
                    cap = next
                    button.text = fpsLabel()
                }
                ?.onFailure { Toast.makeText(this, it.message, Toast.LENGTH_SHORT).show() }
        }
        button("Scale: ${plan.presentation.scaling.wire}") { button ->
            val modes = ScalingMode.entries
            val next = modes[(surfaceView.snapshot.scalingMode.ordinal + 1) % modes.size]
            owner.handle?.updateLiveSettings(LiveSettingsPatch(scaling = next))
                ?.onSuccess { button.text = "Scale: ${next.wire}" }
                ?.onFailure { Toast.makeText(this, it.message, Toast.LENGTH_SHORT).show() }
        }
        button("Exit") { confirmStop() }
        root.addView(bar, FrameLayout.LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, Gravity.TOP or Gravity.END))
    }

    private fun confirmStop() {
        val owner = session ?: return
        if (exitDialog?.isShowing == true) return
        exitDialog = AlertDialog.Builder(this).setMessage("Exit ${owner.title}?")
            .setNegativeButton("Cancel", null).setPositiveButton("Exit") { _, _ -> owner.stop() }.show()
    }

    override fun onResume() {
        super.onResume()
        window.insetsController?.hide(WindowInsets.Type.systemBars())
        surfaceView.onForeground()
    }

    override fun onPause() {
        surfaceView.onBackground()
        super.onPause()
    }

    override fun onDestroy() {
        val owner = session
        session = null
        owner?.stop()
        exitDialog?.dismiss()
        onBackInvokedDispatcher.unregisterOnBackInvokedCallback(back)
        executor.shutdownNow()
        surfaceView.close()
        super.onDestroy()
    }
}
