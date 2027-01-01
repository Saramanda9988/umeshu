package io.umeshu.runtime.ui

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.os.Bundle
import android.util.TypedValue
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup.LayoutParams
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import android.window.OnBackInvokedCallback
import android.window.OnBackInvokedDispatcher
import io.umeshu.runtime.FastForwardMode
import io.umeshu.runtime.GameSettings
import io.umeshu.runtime.GameState
import io.umeshu.runtime.LaunchOverrides
import io.umeshu.runtime.LaunchPlan
import io.umeshu.runtime.LiveControlsPlan
import io.umeshu.runtime.LiveSettingsPatch
import io.umeshu.runtime.ScalingMode
import io.umeshu.runtime.SurfaceSnapshot
import io.umeshu.runtime.TouchMode
import io.umeshu.runtime.UmeshuHooks
import io.umeshu.runtime.sessionDiagnostics
import io.umeshu.runtime.UmeshuSurfaceView
import io.umeshu.runtime.UpscalerMode
import io.umeshu.runtime.ui.UmeshuSessions.Session
import java.io.File
import java.io.FileNotFoundException
import java.util.concurrent.Executors
import java.util.concurrent.Future
import kotlin.math.max
import kotlin.math.roundToInt

class UmeshuGameActivity : Activity() {
    private val executor = Executors.newSingleThreadExecutor()
    private val runtime get() = UmeshuSessions.runtime(this)
    private lateinit var root: FrameLayout
    private lateinit var surfaceView: UmeshuSurfaceView
    private var session: Session? = null
    private var planning: Future<*>? = null
    private var loadingView: View? = null
    private var loadingStatus: TextView? = null
    private var overlay: LinearLayout? = null
    private var exitDialog: AlertDialog? = null
    private var unregisterBack: (() -> Unit)? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.attributes = window.attributes.apply {
                layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
            }
        }
        surfaceView = UmeshuSurfaceView(this)
        root = FrameLayout(this).apply { setBackgroundColor(Color.BLACK) }
        root.addView(surfaceView, FrameLayout.LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT))
        setContentView(root)
        applyImmersiveFullscreen()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            val back = OnBackInvokedCallback { confirmStop() }
            onBackInvokedDispatcher.registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, back)
            unregisterBack = { onBackInvokedDispatcher.unregisterOnBackInvokedCallback(back) }
        }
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
        loadingView?.let(root::removeView)
        loadingView = null
        loadingStatus = null
        overlay?.let(root::removeView)
        overlay = null
        val dir = File(request.gameDir)
        val title = request.title

        planning?.cancel(true)
        val next = Session(request.sessionId, title, dir, ::cancelPlanning)
        session = next
        UmeshuSessions.begin(next)
        showLoading(title, "Preparing launch...")
        surfaceView.requestFocus()
        planning = executor.submit {
            val result = runCatching {
                require(request.gameDir.isNotBlank()) { "Missing game directory" }
                if (!dir.exists()) throw FileNotFoundException(dir.path)
                require(dir.isDirectory) { "Expected a game directory: $dir" }
                val overrides = request.overridesJson?.let(LaunchOverrides::fromJson)
                val effective = if (request.planJson == null) {
                    val settings = request.settingsJson?.let(GameSettings::fromJson) ?: GameSettings()
                    runtime.planLaunch(runtime.detect(dir).getOrThrow(), settings, overrides).getOrThrow()
                } else {
                    val plan = LaunchPlan.fromJson(request.planJson)
                    if (overrides == null) plan else runtime.applyOverrides(plan, overrides).getOrThrow()
                }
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
                    hideLoading()
                    next.handle?.stop()
                    val message = error.message ?: error.javaClass.simpleName
                    UmeshuSessions.lifecycle(next, GameState.Failed(title, message, null, error.sessionDiagnostics("plan")))
                    complete(next, null, true, null, message)
                }
            }
        }
    }

    private fun hooks(owner: Session) = object : UmeshuHooks {
        override fun onLifecycle(state: GameState) {
            UmeshuSessions.lifecycle(owner, state)
            if (session !== owner) return
            when (state) {
                is GameState.Preparing -> updateLoading(state.message)
                is GameState.Running -> updateLoading("Starting ${state.title}...")
                is GameState.Exited, is GameState.Failed -> hideLoading()
                GameState.Idle -> Unit
            }
        }

        override fun onFrame(snapshot: SurfaceSnapshot) {
            if (session === owner && snapshot.width > 0 && snapshot.height > 0) {
                hideLoading()
            }
            UmeshuSessions.frame(owner, snapshot)
        }

        override fun onExit(title: String, exitCode: Int?, abnormal: Boolean, logDir: File?) {
            val summary = when (val state = owner.state) {
                is GameState.Exited -> state.summary
                is GameState.Failed -> state.error
                else -> "$title exited"
            }
            complete(owner, exitCode, abnormal, logDir, summary)
        }
    }

    private fun showLoading(title: String, initialStatus: String) {
        val statusView = TextView(this).apply {
            text = initialStatus
            setTextColor(0xFFC8D0DC.toInt())
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
            gravity = Gravity.CENTER
        }
        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(dp(24), dp(20), dp(24), dp(20))
            background = pillBackground(0xCC141820.toInt(), dp(16).toFloat())
            addView(
                ProgressBar(this@UmeshuGameActivity).apply { isIndeterminate = true },
                LinearLayout.LayoutParams(dp(36), dp(36)),
            )
            addView(
                TextView(this@UmeshuGameActivity).apply {
                    text = title
                    setTextColor(0xFFF4F6FA.toInt())
                    setTextSize(TypedValue.COMPLEX_UNIT_SP, 15f)
                    setTypeface(typeface, Typeface.BOLD)
                    gravity = Gravity.CENTER
                },
                LinearLayout.LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT).apply {
                    topMargin = dp(12)
                },
            )
            addView(
                statusView,
                LinearLayout.LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT).apply {
                    topMargin = dp(6)
                },
            )
        }
        loadingView = card
        loadingStatus = statusView
        root.addView(
            card,
            FrameLayout.LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, Gravity.CENTER),
        )
    }

    private fun updateLoading(status: String) {
        if (status.isBlank()) return
        loadingStatus?.text = status
    }

    private fun hideLoading() {
        loadingView?.visibility = View.GONE
    }

    private fun cancelPlanning(owner: Session) {
        if (session === owner) planning?.cancel(true)
        val summary = "Stopped ${owner.title} before launch"
        UmeshuSessions.lifecycle(owner, GameState.Exited(owner.title, null, false, summary, null))
        complete(owner, null, false, null, summary)
    }

    private fun complete(owner: Session, exitCode: Int?, abnormal: Boolean, logDir: File?, summary: String) {
        if (owner.finished) return
        val result = UmeshuSessionResult(owner.id, owner.title, exitCode, abnormal, logDir?.path, summary, owner.state.diagnostics)
        UmeshuSessions.exit(owner, result)
        if (session !== owner || isDestroyed) return
        session = null
        hideLoading()
        setResult(RESULT_OK, result.toIntent())
        if (abnormal) Toast.makeText(this, summary, Toast.LENGTH_LONG).show()
        finish()
    }

    private fun showOverlay(owner: Session, plan: LaunchPlan) {
        val container = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.END
        }
        overlay = container

        val quickBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        val drawer = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.END
        }
        val drawerScroll = ScrollView(this).apply {
            addView(drawer)
            visibility = View.GONE
        }

        fun chip(
            label: String,
            bgColor: Int = 0xB8141820.toInt(),
            onClick: (TextView) -> Unit = {},
        ): TextView = TextView(this).apply {
            text = label
            setTextColor(0xFFF4F6FA.toInt())
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            setTypeface(typeface, Typeface.BOLD)
            setPadding(dp(12), dp(7), dp(12), dp(7))
            background = pillBackground(bgColor, dp(18).toFloat())
            isClickable = true
            isFocusable = false
            setOnClickListener { onClick(this) }
        }

        fun refreshFfChip(view: TextView) {
            val active = surfaceView.snapshot.fastForwardActive
            view.text = if (active) "FF ●" else "FF"
            view.background = pillBackground(
                if (active) 0xCC2563EB.toInt() else 0xB8141820.toInt(),
                dp(18).toFloat(),
            )
        }

        val ffChip = chip("FF") { view ->
            if (surfaceView.snapshot.fastForwardMode == FastForwardMode.TOGGLE) {
                surfaceView.toggleFastForward()
                refreshFfChip(view)
            }
        }.apply {
            setOnTouchListener { view, event ->
                if (surfaceView.snapshot.fastForwardMode != FastForwardMode.HOLD) return@setOnTouchListener false
                when (event.actionMasked) {
                    MotionEvent.ACTION_DOWN -> {
                        surfaceView.setFastForwardActive(true)
                        refreshFfChip(this)
                        true
                    }
                    MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                        surfaceView.setFastForwardActive(false)
                        refreshFfChip(this)
                        if (event.actionMasked == MotionEvent.ACTION_UP) view.performClick()
                        true
                    }
                    else -> false
                }
            }
        }
        val kbChip = chip("KB") { surfaceView.toggleSoftKeyboard() }
        val menuChip = chip("Menu") { view ->
            val open = drawerScroll.visibility != View.VISIBLE
            drawerScroll.visibility = if (open) View.VISIBLE else View.GONE
            view.text = if (open) "Close" else "Menu"
        }

        quickBar.addView(ffChip, LinearLayout.LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT))
        quickBar.addView(
            kbChip,
            LinearLayout.LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT).apply {
                marginStart = dp(6)
            },
        )
        quickBar.addView(
            menuChip,
            LinearLayout.LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT).apply {
                marginStart = dp(6)
            },
        )

        fun addDrawerItem(view: TextView) {
            drawer.addView(
                view,
                LinearLayout.LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT).apply {
                    topMargin = dp(6)
                },
            )
        }

        addDrawerItem(
            chip("Touch: ${plan.presentation.touchMode.wire}") { view ->
                val modes = TouchMode.entries
                val next = modes[(surfaceView.snapshot.touchMode.ordinal + 1) % modes.size]
                owner.handle?.updateLiveSettings(LiveSettingsPatch(touchMode = next))
                    ?.onSuccess { view.text = "Touch: ${next.wire}" }
                    ?.onFailure { Toast.makeText(this, it.message, Toast.LENGTH_SHORT).show() }
            },
        )
        addDrawerItem(
            chip("FF Mode: ${plan.presentation.fastForwardMode.wire}") { view ->
                val modes = FastForwardMode.entries
                val next = modes[(surfaceView.snapshot.fastForwardMode.ordinal + 1) % modes.size]
                owner.handle?.updateLiveSettings(LiveSettingsPatch(fastForwardMode = next))
                    ?.onSuccess {
                        view.text = "FF Mode: ${next.wire}"
                        refreshFfChip(ffChip)
                    }
                    ?.onFailure { Toast.makeText(this, it.message, Toast.LENGTH_SHORT).show() }
            },
        )
        addDrawerItem(
            chip("Scale: ${plan.presentation.scaling.wire}") { view ->
                val modes = ScalingMode.entries
                val next = modes[(surfaceView.snapshot.scalingMode.ordinal + 1) % modes.size]
                owner.handle?.updateLiveSettings(LiveSettingsPatch(scaling = next))
                    ?.onSuccess { view.text = "Scale: ${next.wire}" }
                    ?.onFailure { Toast.makeText(this, it.message, Toast.LENGTH_SHORT).show() }
            },
        )
        addDrawerItem(
            chip("Upscale: ${plan.presentation.upscalerMode.label}") { view ->
                val modes = UpscalerMode.entries
                val next = modes[(surfaceView.snapshot.upscalerMode.ordinal + 1) % modes.size]
                owner.handle?.updateLiveSettings(LiveSettingsPatch(upscaler = next))
                    ?.onSuccess { view.text = "Upscale: ${next.label}" }
                    ?.onFailure { Toast.makeText(this, it.message, Toast.LENGTH_SHORT).show() }
            },
        )
        fun damageLabel(enabled: Boolean) = "Damage HUD: ${if (enabled) "On" else "Off"}"
        addDrawerItem(
            chip(damageLabel(plan.env["UMESHU_DAMAGE_OVERLAY"] == "1")) { view ->
                val next = !surfaceView.snapshot.damageOverlay
                owner.handle?.updateLiveSettings(LiveSettingsPatch(damageOverlay = next))
                    ?.onSuccess { view.text = damageLabel(next) }
                    ?.onFailure { Toast.makeText(this, it.message, Toast.LENGTH_SHORT).show() }
            },
        )
        if (plan.liveControls.supportsLiveFps) {
            var cap = plan.liveControls.initialTargetFps ?: 0
            fun fpsLabel() = "FPS: ${if (cap == 0) "∞" else cap.toString()}"
            addDrawerItem(
                chip(fpsLabel()) { view ->
                    val next = LiveControlsPlan.nextFpsPreset(cap)
                    owner.handle?.updateLiveSettings(LiveSettingsPatch(frameRateCap = next))
                        ?.onSuccess {
                            cap = next
                            view.text = fpsLabel()
                        }
                        ?.onFailure { Toast.makeText(this, it.message, Toast.LENGTH_SHORT).show() }
                },
            )
        }
        addDrawerItem(chip("Exit", bgColor = 0xCC991B1B.toInt()) { confirmStop() })

        container.addView(quickBar)
        container.addView(drawerScroll)

        val baseMargin = dp(10)
        container.setPadding(baseMargin, baseMargin, baseMargin, baseMargin)
        container.setOnApplyWindowInsetsListener { view, insets ->
            if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) return@setOnApplyWindowInsetsListener insets
            val safe = insets.getInsetsIgnoringVisibility(
                WindowInsets.Type.displayCutout() or WindowInsets.Type.systemBars(),
            )
            view.setPadding(
                max(baseMargin, safe.left + dp(6)),
                max(baseMargin, safe.top + dp(6)),
                max(baseMargin, safe.right + dp(6)),
                baseMargin,
            )
            insets
        }
        root.addView(
            container,
            FrameLayout.LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, Gravity.TOP or Gravity.END),
        )
        container.requestApplyInsets()
    }

    private fun pillBackground(fillColor: Int, radiusPx: Float): GradientDrawable =
        GradientDrawable().apply {
            shape = GradientDrawable.RECTANGLE
            cornerRadius = radiusPx
            setColor(fillColor)
            setStroke(dp(1), 0x33FFFFFF)
        }

    private fun dp(value: Int): Int = (value * resources.displayMetrics.density).roundToInt()

    @Deprecated("For Android versions before API 33")
    override fun onBackPressed() = confirmStop()

    private fun confirmStop() {
        val owner = session ?: return
        if (exitDialog?.isShowing == true) return
        exitDialog = AlertDialog.Builder(this).setMessage("Exit ${owner.title}?")
            .setNegativeButton("Cancel", null).setPositiveButton("Exit") { _, _ -> owner.stop() }.show()
    }

    @Suppress("DEPRECATION")
    private fun applyImmersiveFullscreen() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.setDecorFitsSystemWindows(false)
            window.insetsController?.apply {
                systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
                hide(WindowInsets.Type.systemBars())
            }
        } else {
            window.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
                View.SYSTEM_UI_FLAG_FULLSCREEN or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or
                View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN or View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION or
                View.SYSTEM_UI_FLAG_LAYOUT_STABLE
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) applyImmersiveFullscreen()
    }

    override fun onResume() {
        super.onResume()
        applyImmersiveFullscreen()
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
        unregisterBack?.invoke()
        unregisterBack = null
        executor.shutdownNow()
        surfaceView.close()
        super.onDestroy()
    }
}
