package com.openstation.launcher

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.Uri
import android.util.Base64
import android.util.Log
import android.util.LruCache
import org.json.JSONArray
import org.json.JSONObject
import org.json.JSONTokener
import java.io.File
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.security.MessageDigest
import java.time.Instant
import java.time.ZoneOffset
import java.time.format.DateTimeFormatter
import java.util.Locale
import javax.crypto.Mac
import javax.crypto.spec.SecretKeySpec

class YandexMusicApi(private val context: Context) {

    companion object {
        private const val TAG = "YandexMusicApi"
        private const val API_BASE = "https://api.music.yandex.net"
        private const val CLIENT_HEADER = "YandexMusicDesktopAppWindows/5.86.0"
        private const val USER_AGENT =
            "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 " +
                "(KHTML, like Gecko) YandexMusic/5.86.0 Chrome/126.0.0.0 Electron/31.0.0 Safari/537.36"
        private const val FILE_INFO_SECRET = "kzqU4XhfCaY6B6JTHODeq5"
        private const val DOWNLOAD_INFO_SALT = "XGRlBW9FXlekgbPrRHuSiA"
        private const val VIBE_FROM = "web-home-rup_main-radio-personal"
        const val OAUTH_CLIENT_ID = "97fe03033fa34407ac9bcf91d5afed5b"
        const val OAUTH_DEVICE_CLIENT_ID = "23cabbbdc6cd418abb4b39c32c41195d"
        const val OAUTH_DEVICE_CLIENT_SECRET = "53bc75238f0c4d08a118e51fe9203300"
        const val OAUTH_REDIRECT_PREFIX = "music-application://desktop/oauth"
        const val OAUTH_AUTHORIZE_URL =
            "https://oauth.yandex.ru/authorize?response_type=token&display=popup" +
                "&scope=music%3Acontent&scope=music%3Aread&scope=music%3Awrite" +
                "&client_id=$OAUTH_CLIENT_ID" +
                "&redirect_uri=music-application%3A%2F%2Fdesktop%2Foauth" +
                "&origin=music_desktop&language=ru"

        private val PREFS_NAME = "ym_mod"
        private const val KEY_OAUTH_TOKEN = "oauth_token"
        private const val KEY_UID = "account_uid"
        private const val KEY_LOGIN = "account_login"
        private const val KEY_NAME = "account_name"
        private const val KEY_PLUS = "account_plus"
        private const val KEY_QUALITY = "ym_quality"
        internal const val QUALITY_NORMAL = "normal"
        internal val STANDARD_CODECS = listOf("mp3", "aac", "aac-mp4", "he-aac")

        internal fun normalizeAudioQuality(@Suppress("UNUSED_PARAMETER") raw: String?): String = QUALITY_NORMAL

        internal fun codecsForAudioQuality(@Suppress("UNUSED_PARAMETER") quality: String? = null): List<String> = STANDARD_CODECS

        internal inline fun migrateQualityPreference(stored: String?, writeNormal: (String) -> Unit): String {
            if (stored != null && stored != QUALITY_NORMAL) {
                writeNormal(QUALITY_NORMAL)
            }
            return QUALITY_NORMAL
        }

        private val coverCache = object : LruCache<String, Bitmap>(8 * 1024) {
            override fun sizeOf(key: String, value: Bitmap): Int = (value.allocationByteCount / 1024).coerceAtLeast(1)
        }

        fun clearCoverCache() {
            coverCache.evictAll()
        }

        fun normalizeOAuthToken(raw: String?): String {
            var s = (raw ?: "").trim().trim('"', '\'')
            if (s.isEmpty()) return ""
            if (s.contains("access_token=")) {
                val fragOrQuery = s.substringAfter("access_token=")
                s = fragOrQuery.substringBefore("&").substringBefore("#").trim()
            }
            if (s.lowercase(Locale.US).startsWith("oauth ")) {
                s = s.substring(6).trim()
            } else if (s.lowercase(Locale.US).startsWith("bearer ")) {
                s = s.substring(7).trim()
            }
            return s
        }

        private fun extractFlatJsonString(raw: String, key: String): String {
            val pat = Regex("\"" + Regex.escape(key) + "\"\\s*:\\s*\"((?:[^\"\\\\]|\\\\.)*)\"")
            val m = pat.find(raw) ?: return ""
            return m.groupValues[1]
                .replace("\\/", "/")
                .replace("\\\"", "\"")
                .replace("\\\\", "\\")
                .trim()
        }

        private fun extractFlatJsonInt(raw: String, key: String, def: Int): Int {
            val pat = Regex("\"" + Regex.escape(key) + "\"\\s*:\\s*(-?\\d+)")
            return pat.find(raw)?.groupValues?.getOrNull(1)?.toIntOrNull() ?: def
        }

        internal fun parseDeviceCodeJson(raw: String): DeviceCodeSession? {
            if (raw.isBlank() || !raw.trimStart().startsWith("{")) return null
            val dev = extractFlatJsonString(raw, "device_code")
            val user = extractFlatJsonString(raw, "user_code")
            val url = extractFlatJsonString(raw, "verification_url").ifEmpty { "https://ya.ru/device" }
            if (dev.isEmpty() || user.isEmpty()) return null
            val interval = extractFlatJsonInt(raw, "interval", 5).coerceIn(2, 30)
            val expires = extractFlatJsonInt(raw, "expires_in", 300).coerceIn(30, 1800)
            return DeviceCodeSession(dev, user, url, interval, expires)
        }

        internal fun classifyDeviceTokenResponse(httpCode: Int, rawBody: String): DevicePollResult {
            val tok = normalizeOAuthToken(extractFlatJsonString(rawBody, "access_token"))
            if (httpCode in 200..299 && tok.isNotEmpty()) {
                return DevicePollResult.Authorized(tok)
            }
            val err = extractFlatJsonString(rawBody, "error").lowercase(Locale.US)
            val desc = extractFlatJsonString(rawBody, "error_description")
            return when (err) {
                "authorization_pending" -> DevicePollResult.Pending
                "slow_down" -> DevicePollResult.SlowDown
                "expired_token" -> DevicePollResult.Expired("Срок действия кода истёк")
                "access_denied" -> DevicePollResult.Error("Вход отклонён пользователем")
                "invalid_request", "invalid_client" -> DevicePollResult.Error(desc.ifEmpty { "Ошибка OAuth ($err)" })
                else -> {
                    if (httpCode in 200..299) DevicePollResult.Pending
                    else DevicePollResult.Error(desc.ifEmpty { "HTTP $httpCode${if (err.isNotEmpty()) " ($err)" else ""}" })
                }
            }
        }
    }

    data class DeviceCodeSession(
        val deviceCode: String,
        val userCode: String,
        val verificationUrl: String,
        val intervalSec: Int,
        val expiresInSec: Int
    )

    sealed class DevicePollResult {
        object Pending : DevicePollResult()
        object SlowDown : DevicePollResult()
        data class Expired(val message: String) : DevicePollResult()
        data class Error(val message: String) : DevicePollResult()
        data class Authorized(val accessToken: String) : DevicePollResult()
    }

    fun requestDeviceCode(): Result<DeviceCodeSession> {
        return try {
            val body = "client_id=" + URLEncoder.encode(OAUTH_DEVICE_CLIENT_ID, "UTF-8") +
                "&scope=" + URLEncoder.encode("music:content music:read music:write", "UTF-8")
            val conn = (URL("https://oauth.yandex.ru/device/code").openConnection() as HttpURLConnection).apply {
                requestMethod = "POST"
                connectTimeout = 10_000
                readTimeout = 12_000
                doOutput = true
                setRequestProperty("Content-Type", "application/x-www-form-urlencoded; charset=UTF-8")
                setRequestProperty("Accept", "application/json")
            }
            try {
                conn.outputStream.use { it.write(body.toByteArray(Charsets.UTF_8)) }
                val code = conn.responseCode
                val stream = if (code < 400) conn.inputStream else conn.errorStream
                val raw = stream?.bufferedReader(Charsets.UTF_8)?.use { it.readText() } ?: ""
                val parsed = parseDeviceCodeJson(raw)
                if (code in 200..299 && parsed != null) {
                    Result.success(parsed)
                } else {
                    Result.failure(IOException("HTTP $code: $raw"))
                }
            } finally {
                conn.disconnect()
            }
        } catch (t: Throwable) {
            Result.failure(t)
        }
    }

    fun pollDeviceToken(deviceCode: String): DevicePollResult {
        return try {
            val body = "grant_type=device_code" +
                "&code=" + URLEncoder.encode(deviceCode, "UTF-8") +
                "&client_id=" + URLEncoder.encode(OAUTH_DEVICE_CLIENT_ID, "UTF-8") +
                "&client_secret=" + URLEncoder.encode(OAUTH_DEVICE_CLIENT_SECRET, "UTF-8")
            val conn = (URL("https://oauth.yandex.ru/token").openConnection() as HttpURLConnection).apply {
                requestMethod = "POST"
                connectTimeout = 8_000
                readTimeout = 10_000
                doOutput = true
                setRequestProperty("Content-Type", "application/x-www-form-urlencoded; charset=UTF-8")
                setRequestProperty("Accept", "application/json")
            }
            try {
                conn.outputStream.use { it.write(body.toByteArray(Charsets.UTF_8)) }
                val code = conn.responseCode
                val stream = if (code < 400) conn.inputStream else conn.errorStream
                val raw = stream?.bufferedReader(Charsets.UTF_8)?.use { it.readText() } ?: ""
                classifyDeviceTokenResponse(code, raw)
            } finally {
                conn.disconnect()
            }
        } catch (t: Throwable) {
            DevicePollResult.Error(t.message ?: "Ошибка сети")
        }
    }

    private val prefs = context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)

    init {
        migrateLegacyTokensIfNeeded()
        getPreferredQuality()
    }

    private fun migrateLegacyTokensIfNeeded() {
        val cur = getToken()
        if (cur.isNotEmpty()) return

        val pending = normalizeOAuthToken(prefs.getString("pending_oauth_token", null))
        if (pending.isNotEmpty()) {
            prefs.edit().putString(KEY_OAUTH_TOKEN, pending).remove("pending_oauth_token").apply()
            Log.i(TAG, "Migrated pending OAuth token")
            return
        }

        // Scan Chromium LevelDB off the main thread once if user had previously signed into the old WebView UI
        val ldbDir = File(context.applicationInfo.dataDir, "app_webview/Local Storage/leveldb")
        if (!ldbDir.isDirectory) return
        Thread({
            try {
                if (getToken().isNotEmpty()) return@Thread
                val files = ldbDir.listFiles { _, name -> name.endsWith(".log") || name.endsWith(".ldb") }
                val tokRegex = Regex("""y0_[A-Za-z0-9_-]{18,}""")
                if (files != null) {
                    for (f in files) {
                        if (f.length() > 2 * 1024 * 1024L) continue
                        val raw = f.readBytes()
                        val ascii = String(raw, Charsets.ISO_8859_1)
                        val idx = ascii.indexOf("oauth")
                        if (idx >= 0) {
                            val sub = ascii.substring(idx, minOf(ascii.length, idx + 4096))
                            val m = tokRegex.find(sub)
                            if (m != null) {
                                saveToken(m.value)
                                Log.i(TAG, "Imported OAuth token from Chromium LevelDB")
                                return@Thread
                            }
                        }
                    }
                }
            } catch (t: Throwable) {
                Log.w(TAG, "LevelDB OAuth scan skipped: ${t.message}")
            }
        }, "ym-legacy-token-scan").apply { isDaemon = true }.start()
    }

    fun getToken(): String = normalizeOAuthToken(prefs.getString(KEY_OAUTH_TOKEN, ""))

    fun hasToken(): Boolean = getToken().isNotEmpty()

    fun saveToken(rawToken: String) {
        val tok = normalizeOAuthToken(rawToken)
        if (tok.isNotEmpty()) {
            prefs.edit().putString(KEY_OAUTH_TOKEN, tok).apply()
        }
    }

    fun clearAuth() {
        prefs.edit()
            .remove(KEY_OAUTH_TOKEN)
            .remove("pending_oauth_token")
            .remove(KEY_UID)
            .remove(KEY_LOGIN)
            .remove(KEY_NAME)
            .remove(KEY_PLUS)
            .apply()
    }

    fun getPreferredQuality(): String =
        migrateQualityPreference(prefs.getString(KEY_QUALITY, null)) { normalized ->
            prefs.edit().putString(KEY_QUALITY, normalized).apply()
        }

    fun setPreferredQuality(q: String) {
        prefs.edit().putString(KEY_QUALITY, normalizeAudioQuality(q)).apply()
    }

    fun getCachedAccount(): YmAccount {
        val tok = getToken()
        val uid = prefs.getString(KEY_UID, "") ?: ""
        val login = prefs.getString(KEY_LOGIN, "") ?: ""
        val name = prefs.getString(KEY_NAME, "") ?: ""
        val plus = prefs.getBoolean(KEY_PLUS, false)
        return YmAccount(
            loggedIn = tok.isNotEmpty() && uid.isNotEmpty(),
            uid = uid,
            login = login,
            fullName = name,
            hasPlus = plus
        )
    }

    private fun saveAccount(acct: YmAccount) {
        prefs.edit()
            .putString(KEY_UID, acct.uid)
            .putString(KEY_LOGIN, acct.login)
            .putString(KEY_NAME, acct.fullName)
            .putBoolean(KEY_PLUS, acct.hasPlus)
            .apply()
    }

    data class ApiResult(val code: Int, val body: String)

    fun request(
        pathOrUrl: String,
        method: String = "GET",
        jsonBody: String? = null,
        includeAuth: Boolean = true
    ): ApiResult {
        val fullUrl = if (pathOrUrl.startsWith("http://") || pathOrUrl.startsWith("https://")) {
            pathOrUrl
        } else {
            val clean = if (pathOrUrl.startsWith("/")) pathOrUrl else "/$pathOrUrl"
            "$API_BASE$clean"
        }
        val conn = (URL(fullUrl).openConnection() as HttpURLConnection).apply {
            requestMethod = method
            connectTimeout = 10_000
            readTimeout = 15_000
            instanceFollowRedirects = true
            setRequestProperty("User-Agent", USER_AGENT)
            setRequestProperty("Accept", "application/json")
            setRequestProperty("X-Yandex-Music-Client", CLIENT_HEADER)
            setRequestProperty("X-Yandex-Music-Frontend", "new")
            setRequestProperty("X-Yandex-Music-Without-Invocation-Info", "1")
            if (includeAuth) {
                val tok = getToken()
                if (tok.isNotEmpty()) {
                    setRequestProperty("Authorization", "OAuth $tok")
                }
            }
            if (jsonBody != null) {
                doOutput = true
                setRequestProperty("Content-Type", "application/json; charset=utf-8")
            }
        }
        try {
            if (jsonBody != null) {
                conn.outputStream.use { it.write(jsonBody.toByteArray(Charsets.UTF_8)) }
            }
            val code = conn.responseCode
            val stream = if (code < 400) conn.inputStream else conn.errorStream
            val text = stream?.bufferedReader(Charsets.UTF_8)?.use { it.readText() } ?: ""
            return ApiResult(code, text)
        } finally {
            conn.disconnect()
        }
    }

    private fun unwrapObject(raw: String): JSONObject? {
        if (raw.isBlank()) return null
        val parsed = try { JSONTokener(raw).nextValue() } catch (_: Throwable) { null }
        val obj = parsed as? JSONObject ?: return null
        if (obj.has("result") && obj.has("invocationInfo")) {
            return obj.optJSONObject("result") ?: obj
        }
        return obj
    }

    private fun unwrapArray(raw: String): JSONArray? {
        if (raw.isBlank()) return null
        val parsed = try { JSONTokener(raw).nextValue() } catch (_: Throwable) { null }
        if (parsed is JSONArray) return parsed
        if (parsed is JSONObject && parsed.has("result")) {
            return parsed.optJSONArray("result")
        }
        return null
    }

    class AuthException(val statusCode: Int, message: String) : Exception(message)

    // Probe only the token: do not replace cached account details during a concurrent sign-in.
    fun isTokenRejected(): Boolean {
        if (!hasToken()) return true
        val result = request("/account/about", "GET")
        if (result.code == 401 || result.code == 403) return true
        if (result.code !in 200..299) throw Exception("Account check failed: HTTP ${result.code}")
        return false
    }

    fun refreshAccount(): YmAccount {
        if (!hasToken()) return YmAccount(loggedIn = false)
        val r = request("/account/about", "GET")
        if (r.code == 401 || r.code == 403) {
            throw AuthException(r.code, "OAuth токен отклонён (HTTP ${r.code})")
        }
        if (r.code !in 200..299) {
            throw Exception("Ошибка проверки аккаунта: HTTP ${r.code}")
        }
        val obj = unwrapObject(r.body) ?: throw Exception("Пустой ответ /account/about")
        val uid = obj.optString("uid", "").ifBlank {
            obj.optLong("uid", 0L).let { if (it > 0L) it.toString() else "" }
        }
        val login = obj.optString("login", "").ifBlank {
            obj.optJSONObject("account")?.optString("login", "") ?: ""
        }
        val fullName = obj.optString("fullName", "").ifBlank {
            obj.optString("displayName", "").ifBlank { login }
        }
        val hasPlus = obj.optBoolean("hasPlus", false) ||
            (obj.optJSONObject("plus")?.optBoolean("hasPlus", false) ?: false)
        if (uid.isBlank() || uid == "0") {
            throw AuthException(401, "Аккаунт не авторизован (uid=$uid)")
        }
        val acct = YmAccount(
            loggedIn = true,
            uid = uid,
            login = login,
            fullName = fullName,
            hasPlus = hasPlus
        )
        saveAccount(acct)
        return acct
    }

    fun startMyWave(seeds: List<String>, queue: List<String> = emptyList()): YmRotorBatch {
        if (!hasToken()) throw AuthException(401, "Требуется вход в Яндекс Музыку")
        val finalSeeds = if (seeds.isEmpty()) listOf("user:onyourwave") else seeds
        val body = JSONObject()
            .put("seeds", JSONArray(finalSeeds))
            .put("queue", JSONArray(queue))
            .put("includeTracksInResponse", true)
            .put("includeWaveModel", true)
            .put("allowExplicit", true)
            .put("interactive", true)
            .toString()
        val r = request("/rotor/session/new", "POST", body)
        if (r.code == 401 || r.code == 403) {
            throw AuthException(r.code, "Требуется авторизация Яндекс Музыки (HTTP ${r.code})")
        }
        if (r.code !in 200..299) {
            throw Exception("Ошибка /rotor/session/new: HTTP ${r.code}")
        }
        val obj = unwrapObject(r.body) ?: throw Exception("Некорректный ответ /rotor/session/new")
        val sid = obj.optString("radioSessionId", "")
        if (sid.isBlank()) throw Exception("Отсутствует radioSessionId")
        val batchId = obj.optString("batchId", "")
        val seq = obj.optJSONArray("sequence")
        val tracks = parseSequenceTracks(seq, batchId)
        val promoBan = seq != null && seq.length() > 0 && tracks.isEmpty()
        return YmRotorBatch(sid, batchId, tracks, promoBan)
    }

    fun nextWaveTracks(
        sessionId: String,
        queue: List<String>,
        feedbacks: List<JSONObject> = emptyList()
    ): YmRotorBatch {
        val body = JSONObject()
            .put("queue", JSONArray(queue))
            .apply {
                if (feedbacks.isNotEmpty()) {
                    put("feedbacks", JSONArray(feedbacks))
                }
            }
            .toString()
        val r = request("/rotor/session/$sessionId/tracks", "POST", body)
        if (r.code == 401 || r.code == 403) {
            throw AuthException(r.code, "Сессия истекла (HTTP ${r.code})")
        }
        if (r.code !in 200..299) {
            throw Exception("Ошибка /rotor/session/tracks: HTTP ${r.code}")
        }
        val obj = unwrapObject(r.body) ?: throw Exception("Пустой ответ /rotor/session/tracks")
        val batchId = obj.optString("batchId", "")
        val seq = obj.optJSONArray("sequence")
        val tracks = parseSequenceTracks(seq, batchId)
        val promoBan = seq != null && seq.length() > 0 && tracks.isEmpty()
        return YmRotorBatch(sessionId, batchId, tracks, promoBan)
    }

    private fun parseSequenceTracks(seq: JSONArray?, batchId: String): List<YmTrack> {
        val out = ArrayList<YmTrack>()
        if (seq == null) return out
        for (i in 0 until seq.length()) {
            val item = seq.optJSONObject(i) ?: continue
            val tObj = item.optJSONObject("track") ?: item
            val liked = if (item.has("liked")) item.optBoolean("liked", false) else tObj.optBoolean("liked", false)
            val tr = YmTrack.fromApiJson(tObj, batchId = batchId, likedOverride = liked) ?: continue
            if (tr.title.equals("Промокод Upgrade", ignoreCase = true)) continue
            if (!tr.available) continue
            out.add(tr)
        }
        return out
    }

    fun buildFeedbackPayload(
        type: String,
        batchId: String?,
        trackKey: String?,
        playedSec: Double? = null,
        totalSec: Double? = null
    ): JSONObject {
        val ts = DateTimeFormatter.ISO_INSTANT.format(Instant.now().atOffset(ZoneOffset.UTC))
        val ev = JSONObject()
            .put("type", type)
            .put("timestamp", ts)
        if (type == "radioStarted") {
            ev.put("from", VIBE_FROM)
        } else {
            if (!trackKey.isNullOrBlank()) ev.put("trackId", trackKey)
            if (playedSec != null) ev.put("totalPlayedSeconds", ((playedSec * 1000.0).toLong() / 1000.0))
            if (totalSec != null && totalSec > 0.0) ev.put("trackLengthSeconds", ((totalSec * 1000.0).toLong() / 1000.0))
        }
        return JSONObject().apply {
            if (!batchId.isNullOrBlank() && type != "radioStarted") put("batchId", batchId)
            put("event", ev)
            put("from", VIBE_FROM)
        }
    }

    fun sendFeedback(sessionId: String, payload: JSONObject) {
        try {
            request("/rotor/session/$sessionId/feedback/", "POST", payload.toString())
        } catch (t: Throwable) {
            Log.d(TAG, "Rotor feedback failed (${t.message})")
        }
    }

    private fun fetchAlbumTracks(albumId: String, addTrack: (JSONObject?) -> Unit) {
        if (albumId.isBlank()) return
        try {
            val r = request("/albums/$albumId/with-tracks", "GET")
            if (r.code !in 200..299) return
            val obj = unwrapObject(r.body) ?: return
            val volumes = obj.optJSONArray("volumes") ?: return
            for (v in 0 until volumes.length()) {
                val disc = volumes.optJSONArray(v) ?: continue
                for (t in 0 until disc.length()) {
                    addTrack(disc.optJSONObject(t))
                }
            }
        } catch (t: Throwable) {
            Log.w(TAG, "fetchAlbumTracks($albumId) failed: ${t.message}")
        }
    }

    private fun fetchPlaylistTracks(uid: String, kind: String, addTrack: (JSONObject?) -> Unit) {
        if (uid.isBlank() || kind.isBlank()) return
        try {
            val r = request("/users/$uid/playlists/$kind", "GET")
            if (r.code !in 200..299) return
            val obj = unwrapObject(r.body) ?: return
            val arr = obj.optJSONArray("tracks") ?: return
            for (i in 0 until arr.length()) {
                val item = arr.optJSONObject(i) ?: continue
                addTrack(item.optJSONObject("track") ?: item)
            }
        } catch (t: Throwable) {
            Log.w(TAG, "fetchPlaylistTracks($uid/$kind) failed: ${t.message}")
        }
    }

    private fun fetchArtistTracks(artistId: String, limit: Int, addTrack: (JSONObject?) -> Unit) {
        if (artistId.isBlank()) return
        try {
            val r = request("/artists/$artistId/tracks?page=0&pageSize=$limit", "GET")
            if (r.code !in 200..299) return
            val obj = unwrapObject(r.body) ?: return
            val arr = obj.optJSONArray("tracks") ?: return
            for (i in 0 until arr.length()) {
                addTrack(arr.optJSONObject(i))
            }
        } catch (t: Throwable) {
            Log.w(TAG, "fetchArtistTracks($artistId) failed: ${t.message}")
        }
    }

    /** Select one children's collection; never append unrelated tracks from mixed search. */
    fun kidsPlaylist(): Pair<String, List<YmTrack>> {
        val query = URLEncoder.encode("детская музыка", "UTF-8")
        val response = request("/search?text=$query&type=playlist&page=0&pageSize=20", "GET")
        if (response.code == 401 || response.code == 403)
            throw AuthException(response.code, "Требуется вход в Яндекс Музыку")
        if (response.code !in 200..299) throw Exception("Яндекс Музыка ответила HTTP " + response.code)
        val results = unwrapObject(response.body)?.optJSONObject("playlists")?.optJSONArray("results")
            ?: throw Exception("Яндекс Музыка не вернула детские подборки")
        val candidates = (0 until results.length()).mapNotNull { i ->
            val playlist = results.optJSONObject(i) ?: return@mapNotNull null
            val owner = playlist.optJSONObject("owner")
            val uid = owner?.optLong("uid", 0L)?.takeIf { it > 0 } ?: playlist.optLong("uid", 0L)
            val kind = playlist.optLong("kind", 0L)
            if (uid <= 0 || kind <= 0 || playlist.optBoolean("explicit")) return@mapNotNull null
            val title = playlist.optString("title").trim()
            val score = YandexMusicSearchPolicy.kidsPlaylistScore(title, owner?.optString("login") == "yamusic")
            if (score == 0) null else score to YmPlaylistInfo(uid.toString(), kind.toString(), title, 0)
        }.sortedByDescending { it.first }
        for ((_, playlist) in candidates.take(2)) {
            val tracks = linkedMapOf<String, YmTrack>()
            fetchPlaylistTracks(playlist.uid, playlist.kind) { item ->
                if (item == null || item.optBoolean("explicit") ||
                    item.optString("contentWarning").equals("explicit", ignoreCase = true)) return@fetchPlaylistTracks
                val track = YmTrack.fromApiJson(item) ?: return@fetchPlaylistTracks
                if (track.available) tracks.putIfAbsent(track.id, track)
            }
            if (tracks.isNotEmpty()) return playlist.title to tracks.values.toList()
        }
        throw Exception("Не удалось загрузить детскую подборку Яндекс Музыки")
    }

    fun searchTracks(
        query: String,
        limit: Int = 30,
        trackTitle: String = "",
        artist: String = ""
    ): List<YmTrack> {
        val rawQ = YandexMusicSearchPolicy.buildStructuredQuery(query, trackTitle, artist)
        if (rawQ.isEmpty()) return emptyList()
        val lowRaw = rawQ.lowercase()
        val wantsAlbum = lowRaw.contains("альбом") || lowRaw.contains("album")
        val wantsPlaylist = lowRaw.contains("плейлист") || lowRaw.contains("playlist") || lowRaw.contains("подборк")
        // "включи подкаст Куджи": play the podcast itself (newest episode first), not songs about it.
        // Whole words only: "выпускной" is a song, not an episode.
        val wantsPodcast = lowRaw.split(Regex("""[^\p{L}\p{N}]+""")).any {
            it.startsWith("подкаст") || it.startsWith("podcast") || it == "выпуск" || it == "выпуска" || it == "эпизод"
        }
        val wantsMyPlaylist = Regex("""\b(мой|моего|мою|мои|моих|свой|своего|свои)\s+плейлист""").containsMatchIn(lowRaw)
        val explicitTrackHint = trackTitle.isNotBlank() ||
            Regex("""\b(трек|песню|песня|песни|композицию|композиция|сингл)\b""").containsMatchIn(lowRaw)

        val noiseWords = setOf(
            "включи", "поставь", "запусти", "найди", "сыграй", "играй", "слушать",
            "трек", "песню", "песня", "песни", "композицию", "композиция", "музыку", "музыка",
            "альбом", "album", "плейлист", "playlist", "подборку", "подборка", "группу", "группы", "исполнителя",
            "подкаст", "подкаста", "подкасты", "podcast", "выпуск", "выпуска", "эпизод"
        )
        val myPlaylistNoise = setOf("мой", "моего", "мою", "мои", "моих", "свой", "своего", "свои",
            "плейлиста", "плейлисты", "плейлистов")
        val podcastNoise = setOf("последний", "последнего", "свежий", "свежего", "новый", "нового")
        val cleanedTokens = rawQ
            .replace(Regex("""[«»"'.,!?()\[\]]"""), " ")
            .split(Regex("""\s+"""))
            .filter {
                it.isNotBlank() && it.lowercase() !in noiseWords &&
                    !(wantsPodcast && it.lowercase() in podcastNoise) &&
                    !(wantsMyPlaylist && it.lowercase() in myPlaylistNoise)
            }

        val cleanQ = if (cleanedTokens.isNotEmpty()) cleanedTokens.joinToString(" ") else rawQ
        val encQ = URLEncoder.encode(cleanQ, "UTF-8")

        val out = ArrayList<YmTrack>()
        val candidates = ArrayList<RankedTrackCandidate>()
        val bestTracks = ArrayList<YmTrack>()
        val seenIds = HashSet<String>()

        fun addTrack(tObj: JSONObject?, isBestTrack: Boolean = false, isUgc: Boolean = false) {
            if (tObj == null) return
            val tr = YmTrack.fromApiJson(tObj) ?: return
            if (!tr.available || tr.title.equals("Промокод Upgrade", ignoreCase = true)) return
            val likesCount = tObj.optInt("likesCount", 0)
            if (isBestTrack && bestTracks.none { it.id == tr.id }) bestTracks.add(tr)
            if (seenIds.add(tr.id)) {
                out.add(tr)
                candidates.add(
                    RankedTrackCandidate(
                        track = tr,
                        isBestTrack = isBestTrack,
                        isUgc = isUgc,
                        likesCount = likesCount,
                        originalIndex = candidates.size
                    )
                )
            }
        }

        fun extractId(obj: JSONObject?): String {
            if (obj == null) return ""
            val s = obj.optString("id", "")
            if (s.isNotBlank()) return s
            val l = obj.optLong("id", 0L)
            return if (l > 0L) l.toString() else ""
        }

        var firstAlbumId = ""
        var firstPlaylistUid = ""
        var firstPlaylistKind = ""
        var firstArtistId = ""
        var firstArtistName = ""
        var bestEntityType = ""
        var firstPodcastId = ""

        fun inspectItem(rawItem: JSONObject, isBest: Boolean) {
            val rawTyp = rawItem.optString("type", "")
            val container = if (rawTyp.startsWith("best_result_")) {
                rawItem.optJSONObject(rawTyp) ?: rawItem
            } else {
                rawItem
            }
            val typ = rawTyp.removePrefix("best_result_")
            if (isBest && bestEntityType.isEmpty() && typ.isNotEmpty() && typ != "wave") {
                bestEntityType = typ
            }
            when (typ) {
                "track" -> addTrack(container.optJSONObject("track") ?: container, isBestTrack = isBest, isUgc = false)
                "ugc_track" -> addTrack(container.optJSONObject("track") ?: container, isBestTrack = isBest, isUgc = true)
                "album" -> {
                    val aObj = container.optJSONObject("album") ?: container
                    val id = extractId(aObj)
                    if (id.isNotEmpty() && (isBest || firstAlbumId.isEmpty())) firstAlbumId = id
                }
                "playlist" -> {
                    val pObj = container.optJSONObject("playlist") ?: container
                    val owner = pObj.optJSONObject("owner")
                    val uid = owner?.optString("uid", "")?.ifBlank {
                        owner.optLong("uid", 0L).let { if (it > 0L) it.toString() else "" }
                    } ?: pObj.optString("uid", "")
                    val kind = pObj.optString("kind", "").ifBlank {
                        pObj.optLong("kind", 0L).let { if (it > 0L) it.toString() else "" }
                    }
                    if (uid.isNotEmpty() && kind.isNotEmpty() && (isBest || firstPlaylistUid.isEmpty())) {
                        firstPlaylistUid = uid
                        firstPlaylistKind = kind
                    }
                }
                "podcast" -> {
                    val aObj = container.optJSONObject("album") ?: container.optJSONObject("podcast") ?: container
                    val id = extractId(aObj)
                    if (id.isNotEmpty() && (isBest || firstPodcastId.isEmpty())) firstPodcastId = id
                }
                "podcast_episode" -> addTrack(container.optJSONObject("track") ?: container, isBestTrack = isBest)
                "artist" -> {
                    val arObj = container.optJSONObject("artist") ?: container
                    val id = extractId(arObj)
                    val name = arObj.optString("name", "").trim()
                    if (id.isNotEmpty() && (isBest || firstArtistId.isEmpty())) {
                        firstArtistId = id
                        if (name.isNotEmpty()) firstArtistName = name
                    }
                }
                else -> {
                    if (container.has("track")) addTrack(container.optJSONObject("track"), isBestTrack = isBest)
                }
            }
        }

        // "Мой плейлист X": the account's own playlist whose title best matches the rest of the query.
        if (wantsMyPlaylist && hasToken()) {
            try {
                var acct = getCachedAccount()
                if (!acct.loggedIn) acct = refreshAccount()
                val mine = getUserPlaylists(acct.uid)
                val q = cleanedTokens.joinToString(" ").lowercase().trim()
                val pick = when {
                    mine.isEmpty() -> null
                    q.isEmpty() -> mine.first()
                    else -> mine.maxByOrNull { pl ->
                        val t = pl.title.lowercase()
                        when {
                            t == q -> 1000
                            t.contains(q) || q.contains(t) -> 500 + minOf(t.length, q.length)
                            else -> q.split(" ").count { it.length >= 2 && t.contains(it) } * 10
                        }
                    }?.takeIf { pl ->
                        val t = pl.title.lowercase()
                        t == q || t.contains(q) || q.contains(t) || q.split(" ").any { it.length >= 2 && t.contains(it) }
                    }
                }
                if (pick != null) {
                    val tracks = getPlaylistTracks(pick.uid, pick.kind)
                    if (tracks.isNotEmpty()) return tracks
                }
            } catch (ae: AuthException) {
                throw ae
            } catch (t: Throwable) {
                Log.w(TAG, "my playlist lookup failed: ${t.message}")
            }
        }

        // Primary: instant mixed search across tracks, albums, playlists and artists
        // (podcasts and their episodes when the request asks for a podcast)
        try {
            val types = if (wantsPodcast) "podcast,podcast_episode" else "track,ugc_track,album,playlist,artist"
            val url = "/search/instant/mixed?text=$encQ&type=$types" +
                "&withLikesCount=true&page=0&pageSize=$limit&withBestResults=true"
            val r = request(url, "GET")
            if (r.code in 200..299) {
                val obj = unwrapObject(r.body)
                if (obj != null) {
                    val best = obj.optJSONArray("bestResults")
                    if (best != null) {
                        for (i in 0 until best.length()) {
                            best.optJSONObject(i)?.let { inspectItem(it, isBest = true) }
                        }
                    }
                    val res = obj.optJSONArray("results")
                    if (res != null) {
                        for (i in 0 until res.length()) {
                            res.optJSONObject(i)?.let { inspectItem(it, isBest = false) }
                        }
                    }
                }
            }
        } catch (t: Throwable) {
            Log.w(TAG, "search/instant/mixed failed: ${t.message}")
        }

        if (bestTracks.isNotEmpty()) {
            val merged = ArrayList<YmTrack>(out.size)
            val mergedIds = HashSet<String>()
            for (tr in bestTracks) if (mergedIds.add(tr.id)) merged.add(tr)
            for (tr in out) if (mergedIds.add(tr.id)) merged.add(tr)
            out.clear()
            out.addAll(merged)
            seenIds.clear()
            seenIds.addAll(mergedIds)
        }

        val normCleanQ = cleanQ.lowercase().replace(Regex("""\s+"""), " ").trim()
        val normArtistName = firstArtistName.lowercase().replace(Regex("""\s+"""), " ").trim()
        val isPureArtistQuery = !explicitTrackHint &&
            normArtistName.isNotEmpty() &&
            (normCleanQ == normArtistName || normArtistName.contains(normCleanQ) ||
                (normCleanQ.contains(normArtistName) && normCleanQ.length <= normArtistName.length + 4))

        // A podcast: its episodes, newest first (pubDate is ISO-8601, so it sorts as text).
        if (wantsPodcast) {
            if (firstPodcastId.isNotEmpty()) {
                val episodes = ArrayList<Pair<YmTrack, String>>()
                val epSeen = HashSet<String>()
                fetchAlbumTracks(firstPodcastId) { tObj ->
                    val raw = tObj ?: return@fetchAlbumTracks
                    val tr = YmTrack.fromApiJson(raw) ?: return@fetchAlbumTracks
                    if (tr.available && epSeen.add(tr.id)) episodes.add(tr to raw.optString("pubDate", ""))
                }
                if (episodes.isNotEmpty()) {
                    val sorted = if (episodes.any { it.second.isNotEmpty() }) {
                        episodes.sortedByDescending { it.second }
                    } else {
                        episodes
                    }
                    return sorted.map { it.first }
                }
            }
            // Matching episodes from the search; with none, the classic /search fallback below runs.
            if (out.isNotEmpty()) return out
        }

        // Expand best album / playlist / artist only when explicitly requested (or as fallback when no tracks matched)
        val allowBestCollectionOverride = wantsAlbum || wantsPlaylist || out.isEmpty()
        if ((wantsAlbum || (allowBestCollectionOverride && bestEntityType == "album")) && firstAlbumId.isNotEmpty() && !explicitTrackHint) {
            val albumTracks = ArrayList<YmTrack>()
            val albumSeen = HashSet<String>()
            fetchAlbumTracks(firstAlbumId) { tObj ->
                val tr = YmTrack.fromApiJson(tObj ?: return@fetchAlbumTracks) ?: return@fetchAlbumTracks
                if (tr.available && albumSeen.add(tr.id)) albumTracks.add(tr)
            }
            if (albumTracks.isNotEmpty()) {
                val merged = ArrayList<YmTrack>(albumTracks.size + out.size)
                val mergedIds = HashSet<String>()
                for (tr in albumTracks) if (mergedIds.add(tr.id)) merged.add(tr)
                for (tr in out) if (mergedIds.add(tr.id)) merged.add(tr)
                out.clear()
                out.addAll(merged)
                seenIds.clear()
                seenIds.addAll(mergedIds)
            }
        } else if ((wantsPlaylist || (allowBestCollectionOverride && bestEntityType == "playlist")) && firstPlaylistUid.isNotEmpty() && !explicitTrackHint) {
            val plTracks = ArrayList<YmTrack>()
            val plSeen = HashSet<String>()
            fetchPlaylistTracks(firstPlaylistUid, firstPlaylistKind) { tObj ->
                val tr = YmTrack.fromApiJson(tObj ?: return@fetchPlaylistTracks) ?: return@fetchPlaylistTracks
                if (tr.available && plSeen.add(tr.id)) plTracks.add(tr)
            }
            if (plTracks.isNotEmpty()) {
                val merged = ArrayList<YmTrack>(plTracks.size + out.size)
                val mergedIds = HashSet<String>()
                for (tr in plTracks) if (mergedIds.add(tr.id)) merged.add(tr)
                for (tr in out) if (mergedIds.add(tr.id)) merged.add(tr)
                out.clear()
                out.addAll(merged)
                seenIds.clear()
                seenIds.addAll(mergedIds)
            }
        } else if (firstArtistId.isNotEmpty() && !wantsAlbum && !wantsPlaylist &&
            (isPureArtistQuery || (bestEntityType == "artist" && out.isEmpty()))
        ) {
            val artistTracks = ArrayList<YmTrack>()
            val artistSeen = HashSet<String>()
            fetchArtistTracks(firstArtistId, limit) { tObj ->
                val tr = YmTrack.fromApiJson(tObj ?: return@fetchArtistTracks) ?: return@fetchArtistTracks
                if (tr.available && artistSeen.add(tr.id)) artistTracks.add(tr)
            }
            val sameArtistFromSearch = if (normArtistName.isNotEmpty()) {
                out.filter { it.artists.lowercase().contains(normArtistName) }
            } else {
                emptyList()
            }
            if (artistTracks.isNotEmpty() || sameArtistFromSearch.isNotEmpty()) {
                val merged = ArrayList<YmTrack>(artistTracks.size + sameArtistFromSearch.size)
                val mergedIds = HashSet<String>()
                for (tr in artistTracks) if (mergedIds.add(tr.id)) merged.add(tr)
                for (tr in sameArtistFromSearch) if (mergedIds.add(tr.id)) merged.add(tr)
                out.clear()
                out.addAll(merged)
                seenIds.clear()
                seenIds.addAll(mergedIds)
            }
        }

        // Fallback: classic /search?type=all if still empty
        if (out.isEmpty()) {
            try {
                val url = "/search?text=$encQ&type=all&page=0&pageSize=$limit"
                val r = request(url, "GET")
                if (r.code in 200..299) {
                    val obj = unwrapObject(r.body)
                    val albums = obj?.optJSONObject("albums")?.optJSONArray("results")
                    val playlists = obj?.optJSONObject("playlists")?.optJSONArray("results")
                    val tracks = obj?.optJSONObject("tracks")?.optJSONArray("results")

                    if (wantsAlbum && albums != null && albums.length() > 0) {
                        val aId = extractId(albums.optJSONObject(0))
                        fetchAlbumTracks(aId) { addTrack(it) }
                    } else if (wantsPlaylist && playlists != null && playlists.length() > 0) {
                        val pObj = playlists.optJSONObject(0)
                        val uid = pObj?.optJSONObject("owner")?.optString("uid", "") ?: ""
                        val kind = pObj?.optString("kind", "") ?: ""
                        fetchPlaylistTracks(uid, kind) { addTrack(it) }
                    }
                    if (tracks != null) {
                        for (i in 0 until tracks.length()) {
                            addTrack(tracks.optJSONObject(i))
                        }
                    }
                }
            } catch (t: Throwable) {
                Log.w(TAG, "classic /search failed: ${t.message}")
            }
        }

        if (!wantsAlbum && !wantsPlaylist && !isPureArtistQuery && out.size > 1) {
            val byId = candidates.associateBy { it.track.id }
            val toRank = out.mapIndexed { idx, tr ->
                byId[tr.id]?.copy(originalIndex = idx)
                    ?: RankedTrackCandidate(track = tr, originalIndex = idx)
            }
            val ranked = YandexMusicSearchPolicy.rankCandidates(
                toRank,
                rawQuery = cleanQ,
                hintTitle = trackTitle,
                hintArtist = artist
            )
            out.clear()
            out.addAll(ranked)
        }

        return out
    }

    fun getChartTracks(): Pair<String, List<YmTrack>> {
        val r = request("/landing3/chart", "GET")
        if (r.code !in 200..299) throw Exception("Ошибка загрузки чарта: HTTP ${r.code}")
        val obj = unwrapObject(r.body) ?: throw Exception("Пустой ответ чарта")
        val chart = obj.optJSONObject("chart") ?: obj
        val title = chart.optString("title", "Топ Чарт Яндекс Музыки")
        val arr = chart.optJSONArray("tracks")
        val out = ArrayList<YmTrack>()
        if (arr != null) {
            for (i in 0 until arr.length()) {
                val item = arr.optJSONObject(i) ?: continue
                val tObj = item.optJSONObject("track") ?: item
                YmTrack.fromApiJson(tObj)?.let { if (it.available) out.add(it) }
            }
        }
        return title to out
    }

    data class LikedCollection(val tracks: List<YmTrack>, val total: Int?)

    data class YmPlaylistInfo(val uid: String, val kind: String, val title: String, val trackCount: Int)

    /** The account's own playlists (newest first, as the service returns them). */
    fun getUserPlaylists(uid: String): List<YmPlaylistInfo> {
        if (uid.isBlank() || !hasToken()) return emptyList()
        val r = request("/users/$uid/playlists/list", "GET")
        if (r.code == 401 || r.code == 403) throw AuthException(r.code, "Требуется вход в Яндекс Музыку")
        if (r.code !in 200..299) throw Exception("Яндекс Музыка ответила HTTP ${r.code}")
        val arr = unwrapArray(r.body) ?: return emptyList()
        val out = ArrayList<YmPlaylistInfo>(arr.length())
        for (i in 0 until arr.length()) {
            val p = arr.optJSONObject(i) ?: continue
            val owner = p.optJSONObject("owner")
            val pUid = owner?.optString("uid", "")?.ifBlank {
                owner.optLong("uid", 0L).let { if (it > 0L) it.toString() else "" }
            }?.ifBlank { uid } ?: uid
            val kind = p.optString("kind", "").ifBlank {
                p.optLong("kind", 0L).let { if (it > 0L) it.toString() else "" }
            }
            val title = p.optString("title", "").trim()
            if (kind.isNotEmpty() && title.isNotEmpty()) {
                out.add(YmPlaylistInfo(pUid, kind, title, p.optInt("trackCount", 0)))
            }
        }
        return out
    }

    fun getPlaylistTracks(uid: String, kind: String): List<YmTrack> {
        val out = ArrayList<YmTrack>()
        val seen = HashSet<String>()
        fetchPlaylistTracks(uid, kind) { tObj ->
            val tr = YmTrack.fromApiJson(tObj ?: return@fetchPlaylistTracks) ?: return@fetchPlaylistTracks
            if (tr.available && seen.add(tr.id)) out.add(tr)
        }
        return out
    }

    fun getLikedCollection(uid: String): LikedCollection {
        if (uid.isBlank() || !hasToken()) return LikedCollection(emptyList(), null)
        try {
            val r = request("/users/$uid/likes/tracks", "GET")
            if (r.code == 401 || r.code == 403) throw AuthException(r.code, "Требуется вход в Яндекс Музыку")
            if (r.code in 200..299) {
                val obj = unwrapObject(r.body)
                val library = obj?.optJSONObject("library") ?: obj
                val array = library?.optJSONArray("tracks")
                if (array != null) {
                    val ids = ArrayList<String>(array.length())
                    for (i in 0 until array.length()) {
                        val item = array.optJSONObject(i) ?: continue
                        val id = item.optString("id", "").ifBlank {
                            item.optLong("id", 0L).let { if (it > 0L) it.toString() else "" }
                        }
                        if (id.isNotEmpty()) ids.add(id)
                    }
                    val tracks = TrackBatchLoader.load(ids, 100,
                        { batch -> getTracksMeta(batch, likedOverride = true, strict = true) },
                        { track -> track.id }).filter { it.available }
                    return LikedCollection(tracks, array.length())
                }
            }
        } catch (ae: AuthException) {
            throw ae
        } catch (t: Throwable) {
            Log.w(TAG, "Unable to load full liked library: ${t.message}")
        }
        // If the full library endpoint is unavailable, preserve the existing
        // first-page fallback without claiming that its size is the total.
        return LikedCollection(getLikedTracks(uid, limit = 80), null)
    }

    fun getLikedTracks(uid: String, limit: Int = 80): List<YmTrack> {
        if (uid.isBlank() || !hasToken()) return emptyList()
        val out = ArrayList<YmTrack>()

        // Liked tracks playlist is built-in playlist kind=3
        try {
            val r = request("/users/$uid/playlists/3?richTracks=true&page=0&pageSize=$limit", "GET")
            if (r.code in 200..299) {
                val obj = unwrapObject(r.body)
                val arr = obj?.optJSONArray("tracks")
                if (arr != null) {
                    for (i in 0 until arr.length()) {
                        val item = arr.optJSONObject(i) ?: continue
                        val tObj = item.optJSONObject("track") ?: item
                        YmTrack.fromApiJson(tObj, likedOverride = true)?.let {
                            if (it.available) out.add(it)
                        }
                    }
                }
            }
        } catch (t: Throwable) {
            Log.w(TAG, "playlists/3 failed: ${t.message}")
        }

        if (out.isEmpty()) {
            try {
                val r = request("/users/$uid/likes/tracks", "GET")
                if (r.code in 200..299) {
                    val obj = unwrapObject(r.body)
                    val lib = obj?.optJSONObject("library") ?: obj
                    val arr = lib?.optJSONArray("tracks")
                    if (arr != null && arr.length() > 0) {
                        val ids = ArrayList<String>()
                        for (i in 0 until minOf(arr.length(), limit)) {
                            val item = arr.optJSONObject(i) ?: continue
                            val id = item.optString("id", "").ifBlank {
                                item.optLong("id", 0L).let { if (it > 0L) it.toString() else "" }
                            }
                            if (id.isNotEmpty()) ids.add(id)
                        }
                        if (ids.isNotEmpty()) {
                            return getTracksMeta(ids, likedOverride = true)
                        }
                    }
                }
            } catch (t: Throwable) {
                Log.w(TAG, "likes/tracks fallback failed: ${t.message}")
            }
        }
        return out
    }

    fun getTracksMeta(trackIds: List<String>, likedOverride: Boolean? = null, strict: Boolean = false): List<YmTrack> {
        if (trackIds.isEmpty()) return emptyList()
        val joined = URLEncoder.encode(trackIds.joinToString(","), "UTF-8")
        val r = request("/tracks?trackIds=$joined&removeDuplicates=false&withProgress=true", "GET")
        if (strict && (r.code == 401 || r.code == 403)) throw AuthException(r.code, "Требуется вход в Яндекс Музыку")
        if (r.code !in 200..299) {
            if (strict) throw IOException("Не удалось загрузить треки (HTTP ${r.code})")
            return emptyList()
        }
        val arr = unwrapArray(r.body) ?: if (strict) throw IOException("Некорректный ответ со списком треков") else return emptyList()
        val out = ArrayList<YmTrack>()
        for (i in 0 until arr.length()) {
            val obj = arr.optJSONObject(i) ?: continue
            YmTrack.fromApiJson(obj, likedOverride = likedOverride)?.let { out.add(it) }
        }
        return out
    }

    fun setTrackLiked(uid: String, trackId: String, liked: Boolean): Boolean {
        if (uid.isBlank() || trackId.isBlank() || !hasToken()) return false
        val path = if (liked) {
            "/users/$uid/likes/tracks/add?track-id=${URLEncoder.encode(trackId, "UTF-8")}"
        } else {
            "/users/$uid/likes/tracks/${URLEncoder.encode(trackId, "UTF-8")}/remove"
        }
        val r = request(path, "POST", "")
        return r.code in 200..299
    }

    fun dislikeTrack(uid: String, trackId: String): Boolean {
        if (uid.isBlank() || trackId.isBlank() || !hasToken()) return false
        val r = request("/users/$uid/dislikes/tracks/add?track-id=${URLEncoder.encode(trackId, "UTF-8")}", "POST", "")
        return r.code in 200..299
    }

    fun resolveStream(trackId: String, @Suppress("UNUSED_PARAMETER") forceNormalQuality: Boolean = false): YmStreamInfo {
        val qualityParam = getPreferredQuality()
        val codecs = codecsForAudioQuality(qualityParam)

        // 1) Try get-file-info RAW first (direct HTTPS stream, lowest overhead)
        if (hasToken()) {
            tryFetchFileInfo(trackId, qualityParam, codecs, "raw", maxAttempts = 2)?.let { return it }
            // 2) Fallback to get-file-info ENCRAW with Standard MP3/AAC codecs (AES-128-CTR decrypted via loopback proxy)
            tryFetchFileInfo(
                trackId,
                qualityParam,
                codecs,
                "encraw",
                maxAttempts = 5
            )?.let { return it }
        }

        // 3) Fallback: classic /tracks/{id}/download-info
        return resolveClassicDownloadInfo(trackId)
    }

    private fun hmacSha256TruncB64(data: String): String {
        val mac = Mac.getInstance("HmacSHA256")
        mac.init(SecretKeySpec(FILE_INFO_SECRET.toByteArray(Charsets.UTF_8), "HmacSHA256"))
        val digest = mac.doFinal(data.toByteArray(Charsets.UTF_8))
        val b64 = Base64.encodeToString(digest, Base64.NO_WRAP)
        return if (b64.isNotEmpty()) b64.dropLast(1) else ""
    }

    private fun tryFetchFileInfo(
        trackId: String,
        quality: String,
        codecs: List<String>,
        transport: String,
        maxAttempts: Int
    ): YmStreamInfo? {
        val cleanId = trackId.substringBefore(":")
        val codecsJoined = codecs.joinToString("")
        val codecsCsv = URLEncoder.encode(codecs.joinToString(","), "UTF-8")

        for (attempt in 0 until maxAttempts) {
            try {
                val ts = System.currentTimeMillis() / 1000L
                val signData = "$ts$cleanId$quality$codecsJoined$transport"
                val sign = URLEncoder.encode(hmacSha256TruncB64(signData), "UTF-8")
                val path = "/get-file-info?ts=$ts&trackId=${URLEncoder.encode(cleanId, "UTF-8")}" +
                    "&quality=$quality&codecs=$codecsCsv&transports=$transport&sign=$sign"
                val r = request(path, "GET")
                if (r.code == 401 || r.code == 403) {
                    throw AuthException(r.code, "Ошибка авторизации потока (HTTP ${r.code})")
                }
                if (r.code !in 200..299) {
                    Log.w(TAG, "get-file-info ($transport) HTTP ${r.code}: ${r.body.take(200)}")
                    return null
                }
                val root = unwrapObject(r.body) ?: return null
                val di = root.optJSONObject("downloadInfo") ?: root
                if (di.has("error")) {
                    Log.w(TAG, "downloadInfo error ($transport): ${di.optString("error")}")
                    return null
                }
                val retId = di.optString("trackId", "").ifBlank {
                    di.optLong("trackId", 0L).let { if (it > 0L) it.toString() else "" }
                }
                if (retId.isNotEmpty() && retId != cleanId) {
                    Log.w(TAG, "get-file-info ad-track mismatch ($retId != $cleanId), attempt=${attempt + 1}")
                    Thread.sleep(140)
                    continue
                }
                var url = di.optString("url", "")
                if (url.isBlank()) {
                    val urls = di.optJSONArray("urls")
                    if (urls != null && urls.length() > 0) url = urls.optString(0, "")
                }
                if (url.isBlank()) return null
                val retTransport = di.optString("transport", transport).lowercase()
                val keyHex = di.optString("key", "")
                val codec = di.optString("codec", "mp3")
                val bitrate = di.optInt("bitrate", 0)
                return YmStreamInfo(
                    url = url,
                    transport = retTransport,
                    codec = codec,
                    bitrate = bitrate,
                    keyHex = keyHex,
                    isPreview = false,
                    resolvedTrackId = retId
                )
            } catch (ae: AuthException) {
                throw ae
            } catch (t: Throwable) {
                Log.w(TAG, "get-file-info ($transport) failed: ${t.message}")
                return null
            }
        }
        return null
    }

    private fun resolveClassicDownloadInfo(trackId: String): YmStreamInfo {
        val cleanId = trackId.substringBefore(":")
        val r = request("/tracks/$cleanId/download-info", "GET")
        if (r.code == 401 || r.code == 403) {
            throw AuthException(r.code, "Требуется авторизация для прослушивания (HTTP ${r.code})")
        }
        if (r.code !in 200..299) {
            throw Exception("Не удалось получить поток трека (HTTP ${r.code})")
        }
        val arr = unwrapArray(r.body) ?: throw Exception("Пустой список download-info")
        var bestObj: JSONObject? = null
        var bestScore = -1
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            val codec = o.optString("codec", "").lowercase()
            val bitrate = o.optInt("bitrateInKbps", 0)
            val preview = o.optBoolean("preview", false)
            var score = bitrate
            if (!preview) score += 10000
            if (codec == "mp3") score += 500
            if (score > bestScore) {
                bestScore = score
                bestObj = o
            }
        }
        val sel = bestObj ?: throw Exception("Нет доступных аудиопотоков")
        val diUrl = sel.optString("downloadInfoUrl", "")
        if (diUrl.isBlank()) throw Exception("Отсутствует downloadInfoUrl")
        val codec = sel.optString("codec", "mp3")
        val bitrate = sel.optInt("bitrateInKbps", 0)
        val isPreview = sel.optBoolean("preview", false)

        val xmlConn = (URL(diUrl).openConnection() as HttpURLConnection).apply {
            connectTimeout = 8_000
            readTimeout = 10_000
            setRequestProperty("User-Agent", USER_AGENT)
        }
        val xml = try {
            xmlConn.inputStream.bufferedReader(Charsets.UTF_8).use { it.readText() }
        } finally {
            xmlConn.disconnect()
        }

        fun tag(name: String): String {
            val m = Regex("<$name>([^<]+)</$name>").find(xml)
            return m?.groupValues?.get(1)?.trim() ?: ""
        }
        val host = tag("host")
        val path = tag("path")
        val ts = tag("ts")
        val s = tag("s")
        if (host.isBlank() || path.isBlank() || ts.isBlank() || s.isBlank()) {
            throw Exception("Некорректный XML download-info")
        }
        val cleanPath = if (path.startsWith("/")) path.substring(1) else path
        val md5In = DOWNLOAD_INFO_SALT + cleanPath + s
        val md5Bytes = MessageDigest.getInstance("MD5").digest(md5In.toByteArray(Charsets.UTF_8))
        val sign = md5Bytes.joinToString("") { "%02x".format(it) }
        val finalUrl = "https://$host/get-mp3/$sign/$ts$path"
        return YmStreamInfo(
            url = finalUrl,
            transport = "raw",
            codec = codec,
            bitrate = bitrate,
            keyHex = "",
            isPreview = isPreview,
            resolvedTrackId = cleanId
        )
    }

    fun loadCoverBitmap(coverUri: String, sizePx: Int = 300): Bitmap? {
        val full = if (coverUri.startsWith("http")) coverUri else {
            val norm = if (coverUri.startsWith("//")) "https:$coverUri" else "https://$coverUri"
            norm.replace("%%", "${sizePx}x${sizePx}")
        }
        if (full.isBlank() || !full.contains("/")) return null
        coverCache.get(full)?.takeIf { !it.isRecycled }?.let { return it }
        return try {
            val conn = (URL(full).openConnection() as HttpURLConnection).apply {
                connectTimeout = 6_000
                readTimeout = 8_000
                setRequestProperty("User-Agent", "Mozilla/5.0")
            }
            val maxDim = sizePx.coerceIn(128, 512)
            val bmp = try {
                val rawBytes = conn.inputStream.use { it.readBytes() }
                val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
                BitmapFactory.decodeByteArray(rawBytes, 0, rawBytes.size, bounds)
                var sample = 1
                while (bounds.outWidth / (sample * 2) >= maxDim && bounds.outHeight / (sample * 2) >= maxDim) {
                    sample *= 2
                }
                val opts = BitmapFactory.Options().apply {
                    inSampleSize = sample
                    inPreferredConfig = Bitmap.Config.RGB_565
                }
                BitmapFactory.decodeByteArray(rawBytes, 0, rawBytes.size, opts)
            } finally {
                conn.disconnect()
            }
            if (bmp != null) coverCache.put(full, bmp)
            bmp
        } catch (_: Throwable) {
            null
        }
    }
}
