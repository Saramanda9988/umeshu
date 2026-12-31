package io.umeshu.runtime

import org.json.JSONArray
import org.json.JSONObject
import java.io.File

/** Optional extension for embedded hooks. Events arrive on the Android main thread. */
fun interface UmeshuDiagnosticListener {
    fun onDiagnostic(event: JSONObject)
}

/** Optional extension of GameHandle for managers polling a live session. */
interface DiagnosticSource {
    fun diagnosticSnapshot(): SessionDiagnostics?
}

internal class PlanFailure(message: String, val diagnostics: JSONObject?) : IllegalArgumentException(message)

fun Throwable.sessionDiagnostics(phase: String): SessionDiagnostics {
    val details = (this as? PlanFailure)?.diagnostics
    return SessionDiagnostics.fromJson(details ?: hostOnly(listOf(hostIssue(phase, this))))
}

private fun hostOnly(events: List<JSONObject>): JSONObject {
    val items = events.mapIndexed { index, event -> event.put("id", index + 1).put("evidence", "host") }
    return JSONObject().put("schema_version", 1).put("coverage", "partial")
        .put("primary_id", items.firstOrNull { it.optString("severity") == "error" }?.getInt("id") ?: JSONObject.NULL)
        .put("dropped_count", 0).put("events", JSONArray(items))
}

private fun hostIssue(phase: String, error: Throwable): JSONObject {
    val issue = JSONObject().put("source", "host").put("phase", phase)
        .put("code", "host.$phase.failed").put("severity", "error")
        .put("details", JSONObject().put("exception", error.javaClass.simpleName))
    if (error is CommandFailure) {
        issue.put("code", "host.$phase." + if (error.status == null) "timeout" else "exit")
        error.status?.let { issue.put("native_code", JSONObject().put("domain", "exit_code").put("value", it)) }
    }
    return issue
}

internal class CommandFailure(message: String, val status: Int?) : java.io.IOException(message)

/** The session worker owns the handle. Snapshots may be requested concurrently. */
internal class DiagnosticCollector(cache: File) {
    private val receiver = runCatching {
        UmeshuHostBridge.nativeDiagnosticsOpen(cache.absolutePath)?.let(::JSONObject)
    }.getOrNull()
    private val handle = receiver?.optLong("handle") ?: 0L
    val socket: String? = receiver?.optString("socket")?.takeIf { it.isNotBlank() }
    private val issues = mutableListOf<JSONObject>()
    private var cursor = 0L

    fun failure(phase: String, error: Throwable) {
        val nested = (error as? PlanFailure)?.diagnostics?.optJSONArray("events")
        if (nested == null || nested.length() == 0) issues.add(hostIssue(phase, error))
        else for (index in 0 until nested.length()) issues.add(nested.getJSONObject(index))
    }

    fun surface(stats: LongArray) {
        if (stats[6].toInt() != UmeshuProtocol.ACK_FAILED) return
        issues.add(JSONObject().put("source", "host.surface").put("phase", "present")
            .put("code", "surface.attach_failed").put("severity", "warning")
            .put("generation", stats[5]).put("native_code", JSONObject().put("domain", "surface_ack").put("value", stats[7])))
    }

    private fun read(context: JSONObject, finish: Boolean) = runCatching {
        UmeshuHostBridge.nativeDiagnosticsRead(handle, context.toString(), finish)?.let(::JSONObject)
    }.getOrNull()

    fun snapshot(pid: Int?): SessionDiagnostics? =
        if (handle == 0L) null else read(JSONObject().put("pid", pid), false)?.let { SessionDiagnostics.fromJson(it) }

    fun poll(pid: Int?, listener: (JSONObject) -> Unit) {
        if (handle != 0L) read(JSONObject().put("pid", pid), false)?.let { dispatch(it, listener) }
    }

    fun dispatch(snapshot: JSONObject, listener: (JSONObject) -> Unit) {
        val items = snapshot.optJSONArray("events") ?: return
        for (i in 0 until items.length()) {
            val event = items.getJSONObject(i)
            val id = event.optLong("id")
            if (id > cursor) {
                cursor = id
                listener(event)
            }
        }
    }

    fun finish(pid: Int?, exit: Int?, stopped: Boolean, handoff: Boolean, presenter: JSONObject?): JSONObject {
        if (handle == 0L) issues.add(JSONObject().put("source", "host").put("phase", "prepare")
            .put("severity", "warning").put("code", "host.diagnostics.unavailable"))
        presenter?.let {
            issues.add(JSONObject().put("source", "host.vulkan").put("phase", "present")
                .put("code", "presenter." + it.optString("error_kind")).put("details", it)
                .put("recovered", it.optBoolean("recovered")).put("severity", "warning"))
        }
        val context = JSONObject().put("pid", pid).put("exit_code", exit).put("stopped", stopped)
            .put("handed_off", handoff).put("events", JSONArray(issues))
        return read(context, true) ?: hostOnly(issues)
    }
}
