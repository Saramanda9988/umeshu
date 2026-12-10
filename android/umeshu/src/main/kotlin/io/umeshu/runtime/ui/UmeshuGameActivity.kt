package io.umeshu.runtime.ui

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.graphics.Color
import android.os.Bundle
import android.view.Gravity
import android.view.MotionEvent
import android.view.ViewGroup.LayoutParams
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.Toast
import android.window.OnBackInvokedCallback
import android.window.OnBackInvokedDispatcher
import io.umeshu.runtime.ui.UmeshuSessions.Session
import io.umeshu.runtime.FastForwardMode
import io.umeshu.runtime.GameSettings
import io.umeshu.runtime.GameState
import io.umeshu.runtime.LaunchOverrides
import io.umeshu.runtime.LaunchPlan
import io.umeshu.runtime.LiveSettingsPatch
import io.umeshu.runtime.ScalingMode
import io.umeshu.runtime.SurfaceSnapshot
import io.umeshu.runtime.TouchMode
import io.umeshu.runtime.UmeshuHooks
import io.umeshu.runtime.UmeshuSurfaceView
import java.io.File
import java.io.FileNotFoundException
import java.util.concurrent.Executors
import java.util.concurrent.Future

class UmeshuGameActivity : Activity() {
    private val executor = Executors.newSingleThreadExecutor()
    private val runtime get() = UmeshuSessions.runtime(this)
    private lateinit var root: FrameLayout
    private lateinit var surfaceView: UmeshuSurfaceView
    private var session: Session? = null
    private var planning: Future<*>? = null
    private var overlay: LinearLayout? = null
    private var exitDialog: AlertDialog? = null
    private val back = OnBackInvokedCallback { confirmStop() }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        window.attributes = window.attributes.apply {
            layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
        }
        surfaceView = UmeshuSurfaceView(this)
        root = FrameLayout(this).apply { setBackgroundColor(Color.BLACK) }
        root.addView(surfaceView, FrameLayout.LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT))
        setContentView(root)
        window.setDecorFitsSystemWindows(false)
        window.insetsController?.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        onBackInvokedDispatcher.registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, back)
        startGame(intent)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        startGame(intent)
    }

    private fun startGame(intent: Intent) {
        val request = UmeshuLaunchRequest.fromIntent(intent)
        if (session?.id == request.sessionId) return

        exitDialog?.dismiss()
        overlay?.let(root::removeView)
        overlay = null
        val dir = File(request.gameDir)
        val title = request.title

        planning?.cancel(true)
        val next = Session(request.sessionId, title, dir, ::cancelPlanning)
        session = next
        UmeshuSessions.begin(next)
        surfaceView.requestFocus()
        planning = executor.submit {
            val result = runCatching {
                require(request.gameDir.isNotBlank()) { "Missing game directory" }
                if (!dir.exists()) throw FileNotFoundException(dir.path)
                require(dir.isDirectory) { "Expected a game directory: $dir" }
                val plan = if (request.planJson == null) {
                    val settings = request.settingsJson?.let(GameSettings::fromJson) ?: GameSettings()
                    runtime.plan(runtime.detect(dir).getOrThrow(), settings).getOrThrow()
                } else {
                    LaunchPlan.fromJson(request.planJson)
                }
                val effective = if (request.overridesJson == null) plan
                    else runtime.applyOverrides(plan, LaunchOverrides.fromJson(request.overridesJson)).getOrThrow()
                runtime.validatePlan(effective).getOrThrow()
                effective
            }
            runOnUiThread {
                if (session !== next || next.finished || isFinishing || isDestroyed) return@runOnUiThread
                planning = null
                result.mapCatching { plan ->
                    next.handle = runtime.launch(title, dir, plan, surfaceView, hooks(next))
                    if (request.showOverlay) showOverlay(next, plan)
                }.onFailure { error ->
                    next.handle?.stop()
                    val message = error.message ?: error.javaClass.simpleName
                    UmeshuSessions.lifecycle(next, GameState.Failed(title, message, null))
                    complete(next, null, true, null, message)
                }
            }
        }
    }

    private fun hooks(owner: Session) = object : UmeshuHooks {
        override fun onLifecycle(state: GameState) {
            UmeshuSessions.lifecycle(owner, state)
        }

        override fun onFrame(snapshot: SurfaceSnapshot) = UmeshuSessions.frame(owner, snapshot)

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
        UmeshuSessions.lifecycle(owner, GameState.Exited(owner.title, null, false, summary, null))
        complete(owner, null, false, null, summary)
    }

    private fun complete(owner: Session, exitCode: Int?, abnormal: Boolean, logDir: File?, summary: String) {
        if (owner.finished) return
        val result = UmeshuSessionResult(owner.id, owner.title, exitCode, abnormal, logDir?.path, summary)
        UmeshuSessions.exit(owner, result)
        if (session !== owner || isDestroyed) return
        session = null
        setResult(RESULT_OK, result.toIntent())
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
        button("Touch: ${plan.presentation.touchMode.wire}") { button ->
            val modes = TouchMode.entries
            val next = modes[(surfaceView.snapshot.touchMode.ordinal + 1) % modes.size]
            owner.handle?.updateLiveSettings(LiveSettingsPatch(touchMode = next))
                ?.onSuccess { button.text = "Touch: ${next.wire}" }
                ?.onFailure { Toast.makeText(this, it.message, Toast.LENGTH_SHORT).show() }
        }
        val ffButton = Button(this).apply {
            text = "FF"
            setOnTouchListener { view, event ->
                if (surfaceView.snapshot.fastForwardMode != FastForwardMode.HOLD) return@setOnTouchListener false
                when (event.actionMasked) {
                    MotionEvent.ACTION_DOWN -> {
                        surfaceView.setFastForwardActive(true)
                        text = if (surfaceView.snapshot.fastForwardActive) "FF ●" else "FF"
                        true
                    }
                    MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                        surfaceView.setFastForwardActive(false)
                        text = "FF"
                        if (event.actionMasked == MotionEvent.ACTION_UP) view.performClick()
                        true
                    }
                    else -> false
                }
            }
            setOnClickListener {
                if (surfaceView.snapshot.fastForwardMode == FastForwardMode.TOGGLE) {
                    surfaceView.toggleFastForward()
                    text = if (surfaceView.snapshot.fastForwardActive) "FF ●" else "FF"
                }
            }
        }
        bar.addView(ffButton)
        button("KB") { surfaceView.toggleSoftKeyboard() }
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
