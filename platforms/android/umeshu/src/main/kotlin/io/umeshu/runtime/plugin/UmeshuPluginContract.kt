package io.umeshu.runtime.plugin

import io.umeshu.runtime.sessionDiagnostics
import org.json.JSONException
import org.json.JSONObject
import java.io.FileNotFoundException
import java.nio.file.NoSuchFileException
import java.util.zip.ZipException

object UmeshuPluginContract {
    const val APPLICATION_ID = "io.umeshu.plugin"
    const val BACKEND_ID = "umeshu"
    const val DISPLAY_NAME = "Umeshu"
    const val GUEST_ARCHS = "x86,x64"
    const val PROTOCOL_VERSION = 1
    const val ACTION_BACKEND_PLUGIN = "io.umeshu.action.BACKEND_PLUGIN"
    const val ACTION_LAUNCH_GAME = "io.umeshu.action.LAUNCH_GAME"
    const val META_BACKEND_ID = "io.umeshu.plugin.backend_id"
    const val META_DISPLAY_NAME = "io.umeshu.plugin.display_name"
    const val META_PROTOCOL_VERSION = "io.umeshu.plugin.protocol_version"
    const val META_GUEST_ARCHS = "io.umeshu.plugin.guest_archs"

    const val EXTRA_TITLE = "io.umeshu.extra.TITLE"
    const val EXTRA_GAME_DIR = "io.umeshu.extra.GAME_DIR"
    const val EXTRA_LAUNCH_PLAN_JSON = "io.umeshu.extra.LAUNCH_PLAN_JSON"
    const val EXTRA_SETTINGS_JSON = "io.umeshu.extra.SETTINGS_JSON"
    const val EXTRA_OVERRIDES_JSON = "io.umeshu.extra.OVERRIDES_JSON"
    const val EXTRA_SESSION_ID = "io.umeshu.extra.SESSION_ID"
    const val EXTRA_SHOW_OVERLAY = "io.umeshu.extra.SHOW_OVERLAY"
    const val EXTRA_RESULT_EXIT_CODE = "io.umeshu.extra.RESULT_EXIT_CODE"
    const val EXTRA_RESULT_ABNORMAL = "io.umeshu.extra.RESULT_ABNORMAL"
    const val EXTRA_RESULT_LOG_DIR = "io.umeshu.extra.RESULT_LOG_DIR"
    const val EXTRA_RESULT_DIAGNOSTICS = "io.umeshu.extra.RESULT_DIAGNOSTICS"
    const val EXTRA_RESULT_SUMMARY = "io.umeshu.extra.RESULT_SUMMARY"

    fun okEnvelope(value: Any?): String = JSONObject()
        .put("ok", JSONObject.wrap(value) ?: JSONObject.NULL).toString()

    fun errorEnvelope(code: String, message: String): String = JSONObject()
        .put("error", JSONObject().put("code", code).put("message", message)).toString()

    fun guardJson(code: String = "internal_error", block: () -> Any?): String = try {
        okEnvelope(block())
    } catch (e: Exception) {
        val errorCode = when (e) {
            is JSONException, is IllegalArgumentException, is ZipException -> "invalid_argument"
            is FileNotFoundException, is NoSuchFileException, is NoSuchElementException -> "not_found"
            is UnsupportedOperationException -> "unsupported"
            else -> code
        }
        JSONObject().put("error", JSONObject().put("code", errorCode)
            .put("message", e.message ?: e.javaClass.simpleName)
            .put("diagnostics", e.sessionDiagnostics("request").toJson())).toString()
    } catch (e: LinkageError) {
        errorEnvelope("unsupported", e.message ?: "Runtime library unavailable")
    }
}
