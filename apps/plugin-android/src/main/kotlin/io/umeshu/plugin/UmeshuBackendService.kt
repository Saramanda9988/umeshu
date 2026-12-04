package io.umeshu.plugin

import android.app.Service
import android.content.Intent
import android.os.IBinder
import io.umeshu.runtime.GameFacts
import io.umeshu.runtime.GameSettings
import io.umeshu.runtime.LaunchOverrides
import io.umeshu.runtime.LaunchPlan
import io.umeshu.runtime.LiveSettingsPatch
import io.umeshu.runtime.RuntimeComponentKind
import io.umeshu.runtime.plugin.IUmeshuBackendCallback
import io.umeshu.runtime.plugin.IUmeshuBackendService
import io.umeshu.runtime.plugin.UmeshuPluginContract
import io.umeshu.runtime.plugin.UmeshuPluginContract.guardJson
import org.json.JSONArray
import java.io.File
import java.io.FileNotFoundException

internal fun String?.required(name: String): String =
    requireNotNull(this?.takeUnless { it.isBlank() }) { "Missing $name" }

internal fun String?.gameDirectory(): File {
    val dir = File(required("game directory"))
    if (!dir.exists()) throw FileNotFoundException(dir.path)
    require(dir.isDirectory) { "Expected a game directory: $dir" }
    return dir
}

class UmeshuBackendService : Service() {
    private val runtime get() = PluginSessionRegistry.runtime(this)

    private fun source(path: String?): File {
        val file = File(path.required("source path"))
        if (!file.exists()) throw FileNotFoundException(file.path)
        require(file.isFile) { "Expected a component file: $file" }
        return file
    }

    private fun component(id: String?): RuntimeComponentKind {
        val kind = RuntimeComponentKind.fromId(id.required("component kind"))
            ?: throw UnsupportedOperationException("Unknown component: $id")
        if (kind == RuntimeComponentKind.WINE_UNIX || kind == RuntimeComponentKind.VK_LOADER) {
            throw UnsupportedOperationException("${kind.id} is packaged with the APK")
        }
        return kind
    }

    private fun prefix(id: String?): String {
        val name = id.required("prefix ID")
        require(runtime.prefixes.prefixDir(name).name == name) { "Invalid prefix ID: $name" }
        return name
    }

    private val binder = object : IUmeshuBackendService.Stub() {
        override fun getProtocolVersion() = UmeshuPluginContract.PROTOCOL_VERSION
        override fun getBackendInfoJson() = guardJson { runtime.backendInfo().toJson() }
        override fun getDeviceCapsJson() = guardJson { runtime.deviceCaps().toJson() }
        override fun getSettingsSchemaJson() = guardJson { runtime.settingsSchema().getOrThrow().toJson() }

        override fun detectGameJson(gameDirPath: String?) = guardJson {
            runtime.detect(gameDirPath.gameDirectory()).getOrThrow().toJson()
        }

        override fun planLaunchJson(factsJson: String?, settingsJson: String?, overridesJson: String?) = guardJson {
            val facts = GameFacts.fromJson(factsJson.required("game facts"))
            val settings = settingsJson?.takeUnless(String::isBlank)?.let(GameSettings::fromJson) ?: GameSettings()
            val plan = runtime.plan(facts, settings).getOrThrow()
            val effective = if (overridesJson.isNullOrBlank()) plan
                else runtime.applyOverrides(plan, LaunchOverrides.fromJson(overridesJson)).getOrThrow()
            effective.toJson()
        }

        override fun validatePlanJson(planJson: String?) = guardJson {
            runtime.validatePlan(LaunchPlan.fromJson(planJson.required("launch plan"))).getOrThrow()
            true
        }

        override fun listPrefixesJson() = guardJson {
            JSONArray(runtime.prefixes.listPrefixes().map { it.toJson() })
        }

        override fun deletePrefixJson(prefixId: String?) = guardJson {
            runtime.prefixes.deletePrefix(prefix(prefixId)).getOrThrow()
            true
        }

        override fun resetPrefixJson(prefixId: String?) = guardJson {
            runtime.prefixes.resetPrefix(prefix(prefixId)).getOrThrow()
            true
        }

        override fun installComponentFromFileJson(componentKind: String?, sourcePath: String?, expectedSha256: String?, version: String?) = guardJson {
            runtime.components.installFile(component(componentKind), source(sourcePath),
                expectedSha256?.takeUnless(String::isBlank), version?.takeUnless(String::isBlank)).getOrThrow().toJson()
        }

        override fun installComponentFromZipJson(componentKind: String?, zipPath: String?, expectedSha256: String?, version: String?) = guardJson {
            runtime.components.installZipArchive(component(componentKind), source(zipPath),
                expectedSha256?.takeUnless(String::isBlank), version?.takeUnless(String::isBlank)).getOrThrow().toJson()
        }

        override fun removeComponentJson(componentKind: String?) = guardJson {
            runtime.components.removeComponent(component(componentKind)).getOrThrow()
            true
        }

        override fun updateLiveSettingsJson(sessionId: String?, patchJson: String?) = guardJson("session_not_active") {
            PluginSessionRegistry.updateLiveSettings(sessionId, LiveSettingsPatch.fromJson(patchJson.required("live settings")))
            true
        }

        override fun stopSessionJson(sessionId: String?) = guardJson("session_not_active") {
            PluginSessionRegistry.stopSession(sessionId)
            true
        }

        override fun getActiveSessionJson() = guardJson { PluginSessionRegistry.activeSessionJson() }

        override fun registerCallback(callback: IUmeshuBackendCallback?) {
            callback?.let(PluginSessionRegistry::register)
        }

        override fun unregisterCallback(callback: IUmeshuBackendCallback?) {
            callback?.let(PluginSessionRegistry::unregister)
        }
    }

    override fun onBind(intent: Intent): IBinder = binder
}
