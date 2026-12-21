package io.umeshu.runtime.ui

import android.content.Context
import android.content.Intent
import io.umeshu.runtime.plugin.UmeshuPluginContract as Contract
import java.io.File
import java.util.UUID

data class UmeshuLaunchRequest(
    val title: String,
    val gameDir: String,
    val sessionId: String = UUID.randomUUID().toString(),
    val planJson: String? = null,
    val settingsJson: String? = null,
    val overridesJson: String? = null,
    val showOverlay: Boolean = false,
) {
    fun toIntent(context: Context): Intent = Intent(context, UmeshuGameActivity::class.java).apply {
        putExtra(Contract.EXTRA_TITLE, title)
        putExtra(Contract.EXTRA_GAME_DIR, gameDir)
        putExtra(Contract.EXTRA_SESSION_ID, sessionId)
        putExtra(Contract.EXTRA_LAUNCH_PLAN_JSON, planJson)
        putExtra(Contract.EXTRA_SETTINGS_JSON, settingsJson)
        putExtra(Contract.EXTRA_OVERRIDES_JSON, overridesJson)
        putExtra(Contract.EXTRA_SHOW_OVERLAY, showOverlay)
    }

    companion object {
        fun fromIntent(intent: Intent): UmeshuLaunchRequest {
            // The Activity reports an absent directory through the normal failed-session result.
            val dir = intent.getStringExtra(Contract.EXTRA_GAME_DIR).orEmpty()
            return UmeshuLaunchRequest(
                title = intent.getStringExtra(Contract.EXTRA_TITLE)?.takeUnless(String::isBlank) ?: File(dir).name,
                gameDir = dir,
                sessionId = intent.getStringExtra(Contract.EXTRA_SESSION_ID)?.takeUnless(String::isBlank)
                    ?: UUID.randomUUID().toString(),
                planJson = intent.getStringExtra(Contract.EXTRA_LAUNCH_PLAN_JSON)?.takeUnless(String::isBlank),
                settingsJson = intent.getStringExtra(Contract.EXTRA_SETTINGS_JSON)?.takeUnless(String::isBlank),
                overridesJson = intent.getStringExtra(Contract.EXTRA_OVERRIDES_JSON)?.takeUnless(String::isBlank),
                showOverlay = intent.getBooleanExtra(Contract.EXTRA_SHOW_OVERLAY, false),
            )
        }
    }
}
