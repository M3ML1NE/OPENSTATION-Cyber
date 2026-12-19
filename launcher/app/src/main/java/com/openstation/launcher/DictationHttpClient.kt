package com.openstation.launcher

import android.net.Uri
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL

/**
 * Shared loopback HTTP client for openstationd dictation endpoints (`/api/dictation/`),
 * used by both `VoiceSearchActivity` and `OpenStationRecognitionService`.
 */
object DictationHttpClient {
    private const val BASE = "http://127.0.0.1:8080"

    data class StartResult(val ok: Boolean, val error: String = "")
    data class StopResult(val ok: Boolean, val text: String = "", val error: String = "")

    fun start(sessionId: String): StartResult {
        val body = JSONObject().put("session", sessionId).toString()
        val (code, resp) = postJson("/api/dictation/start", body, timeoutMs = 1500)
        if (code in 200..299 && resp != null && resp.optBoolean("ok", false)) {
            return StartResult(ok = true)
        }
        val err = resp?.optString("error").orEmpty().ifBlank {
            if (code <= 0) "Служба OpenStation не отвечает" else "Не удалось запустить диктовку (HTTP $code)"
        }
        return StartResult(ok = false, error = err)
    }

    fun stop(sessionId: String): StopResult {
        val body = JSONObject().put("session", sessionId).toString()
        val (code, resp) = postJson("/api/dictation/stop", body, timeoutMs = 3500)
        if (code in 200..299 && resp != null && resp.optBoolean("ok", false)) {
            return StopResult(ok = true, text = resp.optString("text", ""))
        }
        return StopResult(ok = false, error = resp?.optString("error").orEmpty())
    }

    fun cancel(sessionId: String) {
        if (sessionId.isBlank()) return
        val body = JSONObject().put("session", sessionId).toString()
        postJson("/api/dictation/cancel", body, timeoutMs = 800)
    }

    fun status(sessionId: String): DictationStatusSnapshot? {
        var conn: HttpURLConnection? = null
        return try {
            val path = "/api/dictation/status?session=${Uri.encode(sessionId)}"
            conn = (URL(BASE + path).openConnection() as HttpURLConnection).apply {
                connectTimeout = 700
                readTimeout = 700
            }
            if (conn.responseCode != 200) return null
            val txt = conn.inputStream.bufferedReader().use { it.readText() }
            val j = JSONObject(txt)
            DictationStatusSnapshot(
                session = j.optString("session", ""),
                state = j.optString("state", "idle"),
                text = j.optString("text", ""),
                level = j.optDouble("level", 0.0).toFloat(),
                reason = j.optString("reason", ""),
                error = j.optString("error", ""),
                modelLoading = j.optBoolean("modelLoading", false),
                modelReady = j.optBoolean("modelReady", false)
            )
        } catch (_: Throwable) {
            null
        } finally {
            try { conn?.disconnect() } catch (_: Throwable) {}
        }
    }

    private fun postJson(path: String, jsonBody: String, timeoutMs: Int): Pair<Int, JSONObject?> {
        var conn: HttpURLConnection? = null
        return try {
            conn = (URL(BASE + path).openConnection() as HttpURLConnection).apply {
                requestMethod = "POST"
                doOutput = true
                connectTimeout = timeoutMs
                readTimeout = timeoutMs
                setRequestProperty("Content-Type", "application/json")
            }
            conn.outputStream.use { it.write(jsonBody.toByteArray(Charsets.UTF_8)) }
            val code = conn.responseCode
            val stream = if (code in 200..299) conn.inputStream else conn.errorStream
            val txt = stream?.bufferedReader()?.use { it.readText() }.orEmpty()
            val obj = if (txt.isNotBlank()) try { JSONObject(txt) } catch (_: Throwable) { null } else null
            code to obj
        } catch (_: Throwable) {
            -1 to null
        } finally {
            try { conn?.disconnect() } catch (_: Throwable) {}
        }
    }
}
