package com.openstation.launcher

import android.util.Log
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.ByteArrayOutputStream
import java.io.EOFException
import java.io.InputStream
import java.net.HttpURLConnection
import java.net.InetAddress
import java.net.ServerSocket
import java.net.Socket
import java.net.SocketTimeoutException
import java.net.URL
import java.util.Collections
import java.util.UUID
import java.util.concurrent.Callable
import java.util.concurrent.CompletableFuture
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors
import java.util.concurrent.Future
import java.util.concurrent.ThreadFactory
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.concurrent.thread

class SoundCloudStreamProxy {
    companion object {
        private const val TAG = "SoundCloudProxy"
        private const val TSPU_CHUNK_SIZE = 12288L // Stay comfortably under ~16KB ISP flow throttles
        private const val MAX_MEDIA_BYTES = 24 * 1024 * 1024
        private const val MAX_CACHE_BYTES = 8 * 1024 * 1024
        private val CONTENT_RANGE = Regex("""bytes ([0-9]+)-([0-9]+)/([0-9]+|\*)""", RegexOption.IGNORE_CASE)
        private const val USER_AGENT =
            "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 " +
                "(KHTML, like Gecko) Chrome/126.0.0.0 Safari/537.36"

        fun resolveUrl(baseUrl: String, ref: String): String {
            val clean = ref.trim()
            if (clean.isEmpty()) return ""
            if (clean.startsWith("http://") || clean.startsWith("https://")) return clean
            if (clean.startsWith("//")) {
                val scheme = if (baseUrl.startsWith("http://")) "http:" else "https:"
                return scheme + clean
            }
            return try {
                URL(URL(baseUrl), clean).toExternalForm()
            } catch (_: Throwable) {
                clean
            }
        }

        fun extractQuotedAttr(line: String, attrName: String): String? {
            val key = "$attrName="
            var pos = 0
            while (pos < line.length) {
                val idx = line.indexOf(key, pos)
                if (idx < 0) return null
                if (idx == 0 || (!line[idx - 1].isLetterOrDigit() && line[idx - 1] != '-' && line[idx - 1] != '_')) {
                    var i = idx + key.length
                    if (i >= line.length) return null
                    return if (line[i] == '"' || line[i] == '\'') {
                        val quote = line[i++]
                        val end = line.indexOf(quote, i)
                        if (end > i) line.substring(i, end) else null
                    } else {
                        val end = line.indexOf(',', i).let { if (it < 0) line.length else it }
                        line.substring(i, end).trim().ifEmpty { null }
                    }
                }
                pos = idx + key.length
            }
            return null
        }

        // RFC 8216 §4.3.2.2. An omitted offset continues the preceding
        // sub-range of the same resource. Never wrap signed offsets.
        private fun byteSpan(raw: String, impliedOffset: Long? = null): LongRange {
            val parts = raw.split('@', limit = 2)
            val length = parts[0].trim().toLong()
            val offset = if (parts.size == 2) parts[1].trim().toLong() else requireNotNull(impliedOffset)
            require(length in 1..MAX_MEDIA_BYTES.toLong() && offset >= 0L && offset <= Long.MAX_VALUE - length)
            return offset until offset + length
        }

        fun parseM3u8(playlistUrl: String, body: String): HlsPlaylist {
            var targetDuration = 10
            var mediaSequence = 0L
            var isVod = false
            var mapUri: String? = null
            var mapByteRange: String? = null
            var curKeyMethod: String? = null
            var curKeyUri: String? = null
            var curKeyIv: String? = null
            var hasUnsupportedKey = false
            val segments = ArrayList<HlsSegment>()

            var pendingDuration = 0.0
            var pendingByteRange: String? = null
            var lastByteRangeEnd: Long? = null
            var pendingVariantBandwidth = -1
            var pendingVariantCodec = ""
            var bestVariantUrl: String? = null
            var bestVariantScore = -1
            var bestVariantIsOpus = true
            var expectVariantUrl = false
            var isMaster = false

            val lines = body.replace("\r\n", "\n").replace('\r', '\n').split('\n')
            for (rawLine in lines) {
                val line = rawLine.trim()
                if (line.isEmpty()) continue
                if (line.startsWith("#")) {
                    when {
                        line.startsWith("#EXT-X-TARGETDURATION:") -> {
                            targetDuration = line.substringAfter(':').trim().toIntOrNull()?.coerceAtLeast(1) ?: 10
                        }
                        line.startsWith("#EXT-X-MEDIA-SEQUENCE:") -> {
                            mediaSequence = line.substringAfter(':').trim().toLongOrNull()?.coerceAtLeast(0L) ?: 0L
                        }
                        line.startsWith("#EXT-X-PLAYLIST-TYPE:") -> {
                            val kind = line.substringAfter(':').trim().uppercase()
                            if (kind == "VOD") isVod = true
                        }
                        line == "#EXT-X-ENDLIST" -> {
                            isVod = true
                        }
                        line.startsWith("#EXT-X-KEY:") -> {
                            val m = extractQuotedAttr(line, "METHOD")?.uppercase().orEmpty()
                            when (m) {
                                "", "NONE" -> {
                                    curKeyMethod = null
                                    curKeyUri = null
                                    curKeyIv = null
                                }
                                "AES-128" -> {
                                    curKeyMethod = "AES-128"
                                    val rawK = extractQuotedAttr(line, "URI")
                                    curKeyUri = if (!rawK.isNullOrBlank()) resolveUrl(playlistUrl, rawK) else null
                                    curKeyIv = extractQuotedAttr(line, "IV")
                                }
                                else -> {
                                    hasUnsupportedKey = true
                                }
                            }
                        }
                        line.startsWith("#EXT-X-MAP:") -> {
                            val rawUri = requireNotNull(extractQuotedAttr(line, "URI"))
                            val nextMap = resolveUrl(playlistUrl, rawUri)
                            val nextRange = extractQuotedAttr(line, "BYTERANGE")
                            if (nextRange != null) byteSpan(nextRange, 0)
                            // One initialization section per SoundCloud rendition.
                            // Never decode preceding fragments with a different map.
                            require(segments.isEmpty() || (mapUri == nextMap && mapByteRange == nextRange))
                            mapUri = nextMap
                            mapByteRange = nextRange
                        }
                        line.startsWith("#EXT-X-BYTERANGE:") -> {
                            pendingByteRange = line.substringAfter(':').trim()
                        }
                        line.startsWith("#EXTINF:") -> {
                            val durStr = line.substringAfter(':').substringBefore(',').trim()
                            pendingDuration = durStr.toDoubleOrNull()?.takeIf { it.isFinite() && it > 0 }
                                ?: targetDuration.toDouble()
                        }
                        line.startsWith("#EXT-X-STREAM-INF:") -> {
                            isMaster = true
                            expectVariantUrl = true
                            pendingVariantBandwidth = extractQuotedAttr(line, "BANDWIDTH")?.toIntOrNull() ?: 64000
                            pendingVariantCodec = extractQuotedAttr(line, "CODECS").orEmpty().lowercase()
                        }
                    }
                    continue
                }

                val resolved = resolveUrl(playlistUrl, line)
                if (resolved.isEmpty()) continue
                if (expectVariantUrl) {
                    expectVariantUrl = false
                    val isOpus = pendingVariantCodec.contains("opus") || resolved.contains("/opus_", ignoreCase = true)
                    val better = bestVariantUrl == null ||
                        (!isOpus && bestVariantIsOpus) ||
                        (isOpus == bestVariantIsOpus && pendingVariantBandwidth > bestVariantScore)
                    if (better) {
                        bestVariantScore = pendingVariantBandwidth
                        bestVariantIsOpus = isOpus
                        bestVariantUrl = resolved
                    }
                    continue
                }

                val dur = if (pendingDuration > 0.0) pendingDuration else targetDuration.toDouble()
                val span = pendingByteRange?.let { raw ->
                    byteSpan(raw, lastByteRangeEnd?.takeIf { segments.lastOrNull()?.uri == resolved })
                }
                lastByteRangeEnd = span?.last?.plus(1L)
                segments.add(
                    HlsSegment(
                        durationSec = dur,
                        uri = resolved,
                        byteRange = span?.let { "${it.last - it.first + 1}@${it.first}" },
                        keyMethod = curKeyMethod,
                        keyUri = curKeyUri,
                        keyIv = curKeyIv
                    )
                )
                pendingDuration = 0.0
                pendingByteRange = null
            }

            return HlsPlaylist(
                targetDurationSec = targetDuration,
                mediaSequence = mediaSequence,
                isVod = isVod,
                mapUri = mapUri,
                mapByteRange = mapByteRange,
                segments = segments,
                isMaster = isMaster,
                variantUrl = bestVariantUrl,
                hasUnsupportedKey = hasUnsupportedKey
            )
        }

        fun rewriteM3u8(parsed: HlsPlaylist, baseLocalUrl: String, token: String): String {
            val base = baseLocalUrl.trimEnd('/')
            val sb = StringBuilder(256 + parsed.segments.size * 64)
            sb.append("#EXTM3U\n")
            sb.append("#EXT-X-VERSION:7\n")
            sb.append("#EXT-X-TARGETDURATION:").append(parsed.targetDurationSec).append('\n')
            sb.append("#EXT-X-MEDIA-SEQUENCE:").append(parsed.mediaSequence).append('\n')
            sb.append("#EXT-X-PLAYLIST-TYPE:VOD\n")
            if (!parsed.mapUri.isNullOrBlank()) {
                // Do not emit BYTERANGE here: /seg/<token>/map already serves the sliced init bytes.
                sb.append("#EXT-X-MAP:URI=\"").append(base).append("/seg/").append(token).append("/map\"\n")
            }
            for (i in parsed.segments.indices) {
                val seg = parsed.segments[i]
                sb.append("#EXTINF:").append(String.format(java.util.Locale.US, "%.3f", seg.durationSec)).append(",\n")
                sb.append(base).append("/seg/").append(token).append('/').append(i).append('\n')
            }
            sb.append("#EXT-X-ENDLIST\n")
            return sb.toString()
        }

        fun parseTrackJson(jsonObjStr: String): ScTrack? {
            return parseObjectMap(jsonObjStr)?.let { mapToTrack(it) }
        }

        fun parseQueueJson(jsonArrStr: String): List<ScTrack> {
            val items = parseArrayObjects(jsonArrStr)
            if (items.isEmpty()) return emptyList()
            val out = ArrayList<ScTrack>(items.size)
            for (m in items) {
                mapToTrack(m)?.let { out.add(it) }
            }
            return out
        }

        fun parseResolveJson(jsonStr: String): ScResolvedStream? {
            val m = parseObjectMap(jsonStr) ?: return null
            if (m["ok"] != "true") return null
            val url = m["streamUrl"] ?: return null
            if (url.isBlank()) return null
            return ScResolvedStream(
                streamUrl = url,
                protocol = m["protocol"].orEmpty().ifBlank { "progressive" },
                mimeType = m["mimeType"].orEmpty(),
                isSnip = m["snip"] == "true"
            )
        }

        private fun mapToTrack(m: Map<String, String>): ScTrack? {
            val id = m["id"]?.trim().orEmpty()
            if (id.isEmpty()) return null
            val title = m["title"].orEmpty().ifBlank { "SoundCloud" }
            val artist = m["artist"].orEmpty().ifBlank { "SoundCloud" }
            val durMs = m["durationMs"]?.toLongOrNull()?.coerceAtLeast(0L) ?: 0L
            val art = m["artworkUrl"].orEmpty()
            val permalink = m["permalinkUrl"].orEmpty()
            val playable = m["playable"] != "false"
            val drm = m["drmProtected"] == "true"
            val liked = m["liked"] == "true"
            return ScTrack(
                id = id,
                title = title,
                artist = artist,
                durationMs = durMs,
                artworkUrl = art,
                permalinkUrl = permalink,
                playable = playable,
                drmProtected = drm,
                liked = liked
            )
        }

        internal fun parseObjectMap(raw: String, startOffset: Int = 0): Map<String, String>? {
            val n = raw.length
            var i = startOffset
            while (i < n && raw[i].isWhitespace()) i++
            if (i >= n || raw[i] != '{') return null
            i++
            val map = LinkedHashMap<String, String>()
            while (i < n) {
                while (i < n && (raw[i].isWhitespace() || raw[i] == ',')) i++
                if (i >= n || raw[i] == '}') break
                if (raw[i] != '"') return null
                val (key, afterKey) = readJsonString(raw, i) ?: return null
                i = afterKey
                while (i < n && raw[i].isWhitespace()) i++
                if (i >= n || raw[i] != ':') return null
                i++
                while (i < n && raw[i].isWhitespace()) i++
                if (i >= n) return null
                when (raw[i]) {
                    '"' -> {
                        val (v, nextIdx) = readJsonString(raw, i) ?: return null
                        map[key] = v
                        i = nextIdx
                    }
                    '{', '[' -> {
                        i = skipJsonValue(raw, i)
                    }
                    else -> {
                        val start = i
                        while (i < n && raw[i] != ',' && raw[i] != '}' && !raw[i].isWhitespace()) i++
                        map[key] = raw.substring(start, i)
                    }
                }
            }
            return map
        }

        internal fun parseArrayObjects(raw: String): List<Map<String, String>> {
            val n = raw.length
            var i = 0
            while (i < n && raw[i].isWhitespace()) i++
            if (i >= n || raw[i] != '[') return emptyList()
            i++
            val out = ArrayList<Map<String, String>>()
            while (i < n) {
                while (i < n && (raw[i].isWhitespace() || raw[i] == ',')) i++
                if (i >= n || raw[i] == ']') break
                if (raw[i] == '{') {
                    val endObj = skipJsonValue(raw, i)
                    parseObjectMap(raw.substring(i, endObj))?.let { out.add(it) }
                    i = endObj
                } else {
                    i = skipJsonValue(raw, i)
                }
            }
            return out
        }

        private fun readJsonString(s: String, quoteIdx: Int): Pair<String, Int>? {
            var i = quoteIdx + 1
            val n = s.length
            val sb = StringBuilder()
            while (i < n) {
                val c = s[i++]
                if (c == '"') return sb.toString() to i
                if (c == '\\') {
                    if (i >= n) return null
                    when (val esc = s[i++]) {
                        '"', '\\', '/' -> sb.append(esc)
                        'b' -> sb.append('\b')
                        'f' -> sb.append('\u000C')
                        'n' -> sb.append('\n')
                        'r' -> sb.append('\r')
                        't' -> sb.append('\t')
                        'u' -> {
                            if (i + 4 > n) return null
                            val cp = s.substring(i, i + 4).toIntOrNull(16) ?: return null
                            sb.append(cp.toChar())
                            i += 4
                        }
                        else -> sb.append(esc)
                    }
                } else {
                    sb.append(c)
                }
            }
            return null
        }

        private fun skipJsonValue(s: String, start: Int): Int {
            val n = s.length
            var i = start
            when (s[i]) {
                '"' -> return readJsonString(s, i)?.second ?: n
                '{', '[' -> {
                    var depth = 0
                    while (i < n) {
                        val c = s[i]
                        if (c == '"') {
                            i = readJsonString(s, i)?.second ?: n
                            continue
                        }
                        if (c == '{' || c == '[') depth++
                        else if (c == '}' || c == ']') {
                            depth--
                            if (depth == 0) return i + 1
                        }
                        i++
                    }
                    return n
                }
                else -> {
                    while (i < n && s[i] != ',' && s[i] != ']' && s[i] != '}') i++
                    return i
                }
            }
        }
    }

    data class ScTrack(
        val id: String,
        val title: String,
        val artist: String,
        val durationMs: Long,
        val artworkUrl: String,
        val permalinkUrl: String,
        val playable: Boolean,
        val drmProtected: Boolean,
        val liked: Boolean
    )

    data class ScResolvedStream(
        val streamUrl: String,
        val protocol: String,
        val mimeType: String,
        val isSnip: Boolean
    )

    data class HlsSegment(
        val durationSec: Double,
        val uri: String,
        val byteRange: String? = null,
        val keyMethod: String? = null,
        val keyUri: String? = null,
        val keyIv: String? = null
    )

    data class HlsPlaylist(
        val targetDurationSec: Int,
        val mediaSequence: Long,
        val isVod: Boolean,
        val mapUri: String?,
        val mapByteRange: String?,
        val segments: List<HlsSegment>,
        val isMaster: Boolean,
        val variantUrl: String?,
        val hasUnsupportedKey: Boolean = false
    )

    data class PreparedStream(
        val token: String,
        val playableUrl: String,
        val isHls: Boolean,
        val contentType: String
    )

    private class StreamEntry(
        val token: String,
        @Volatile var upstreamUrl: String,
        val protocol: String,
        val mimeType: String,
        val trackId: String = ""
    ) {
        @Volatile var playlist: HlsPlaylist? = null
        @Volatile var mapBytes: ByteArray? = null
        val playlistLock = Any()
        val keyCache = ConcurrentHashMap<String, ByteArray>()
    }

    private val running = AtomicBoolean(true)
    @Volatile private var port: Int = 0
    @Volatile var onRefreshStreamUrl: ((String) -> String?)? = null
    private var serverSocket: ServerSocket? = null
    private val acceptLock = Any()
    private val entries = ConcurrentHashMap<String, StreamEntry>()
    private val segCacheLock = Any()
    private val segCache = object : LinkedHashMap<String, ByteArray>(24, 0.75f, true) {
        override fun removeEldestEntry(eldest: MutableMap.MutableEntry<String, ByteArray>?): Boolean = size > 24
    }
    private fun daemonPool(prefix: String, threads: Int): ExecutorService {
        var idx = 0
        val tf = ThreadFactory { r -> Thread(r, "$prefix-${++idx}").apply { isDaemon = true } }
        return if (threads <= 0) Executors.newCachedThreadPool(tf) else Executors.newFixedThreadPool(threads, tf)
    }

    private val clientPool: ExecutorService = daemonPool("sc-proxy-cli", 0)
    private val prefetchPool: ExecutorService = daemonPool("sc-proxy-pre", 3)
    private val chunkPool: ExecutorService = daemonPool("sc-proxy-chk", 6)
    private val chunkedHosts = Collections.newSetFromMap(ConcurrentHashMap<String, Boolean>())
    private val inFlightSegments = ConcurrentHashMap<String, CompletableFuture<ByteArray?>>()

    fun start(): Int {
        synchronized(acceptLock) {
            if (port > 0 && serverSocket?.isClosed == false) return port
            val ss = ServerSocket(0, 16, InetAddress.getByName("127.0.0.1"))
            ss.soTimeout = 1000
            serverSocket = ss
            port = ss.localPort
            thread(name = "ScStreamProxyAccept", isDaemon = true) {
                while (running.get() && !ss.isClosed) {
                    val client = try {
                        ss.accept()
                    } catch (_: SocketTimeoutException) {
                        continue
                    } catch (_: Throwable) {
                        break
                    }
                    try {
                        clientPool.submit { handleClient(client) }
                    } catch (_: Throwable) {
                        try { client.close() } catch (_: Throwable) {}
                    }
                }
            }
            return port
        }
    }

    fun registerStream(streamUrl: String, protocol: String, mimeType: String, trackId: String = ""): PreparedStream {
        val localPort = start()
        invalidateStreams()
        val token = UUID.randomUUID().toString().replace("-", "").take(16)
        val isHls = protocol.equals("hls", ignoreCase = true) ||
            mimeType.contains("mpegurl", ignoreCase = true) ||
            streamUrl.contains(".m3u8", ignoreCase = true)
        val entry = StreamEntry(token, streamUrl, if (isHls) "hls" else "progressive", mimeType, trackId)
        entries[token] = entry

        return if (isHls) {
            PreparedStream(
                token = token,
                playableUrl = "http://127.0.0.1:$localPort/hls/$token.m3u8",
                isHls = true,
                contentType = "application/vnd.apple.mpegurl"
            )
        } else {
            PreparedStream(
                token = token,
                playableUrl = "http://127.0.0.1:$localPort/prog/$token.mp3",
                isHls = false,
                contentType = mimeType.ifBlank { "audio/mpeg" }
            )
        }
    }

    // Blocking API for the fMP4 decoder. Keep the init section and each media
    // fragment separate: Android's HTTP extractor cannot seek an unbounded
    // concatenation. Call only from the playback worker.
    internal fun playlist(token: String): HlsPlaylist? {
        val entry = entries[token]?.takeIf { it.protocol == "hls" } ?: return null
        return ensurePlaylist(entry)?.takeIf { entries[token] === entry }
    }

    internal fun segment(token: String, index: Int): ByteArray? {
        val entry = entries[token] ?: return null
        val parsed = playlist(token) ?: return null
        val key = when (index) {
            -1 -> if (parsed.mapUri != null) "map" else return null
            in parsed.segments.indices -> index.toString()
            else -> return null
        }
        val data = fetchOrCachedSegment(entry, parsed, key) ?: return null
        if (entries[token] !== entry) return null
        if (index + 1 in parsed.segments.indices) {
            prefetchSegmentAsync(entry, parsed, (index + 1).toString())
        }
        return data
    }

    fun invalidateStreams() {
        entries.clear()
        for (fut in inFlightSegments.values) {
            fut.complete(null)
        }
        inFlightSegments.clear()
        synchronized(segCacheLock) { segCache.clear() }
    }

    fun stop() {
        running.set(false)
        invalidateStreams()
        synchronized(acceptLock) {
            try { serverSocket?.close() } catch (_: Throwable) {}
            serverSocket = null
            port = 0
        }
        clientPool.shutdownNow()
        prefetchPool.shutdownNow()
        chunkPool.shutdownNow()
    }

    private fun handleClient(sock: Socket) {
        sock.soTimeout = 15_000
        try {
            val ins = BufferedInputStream(sock.getInputStream())
            val out = BufferedOutputStream(sock.getOutputStream())
            val reqLine = readAsciiLine(ins) ?: return
            val parts = reqLine.split(' ')
            if (parts.size < 2) return
            val method = parts[0].uppercase()
            val path = parts[1].substringBefore('?')

            var rangeHeader: String? = null
            while (true) {
                val line = readAsciiLine(ins) ?: break
                if (line.isEmpty()) break
                val colon = line.indexOf(':')
                if (colon > 0 && line.substring(0, colon).trim().equals("range", ignoreCase = true)) {
                    rangeHeader = line.substring(colon + 1).trim()
                }
            }

            if (method != "GET" && method != "HEAD") {
                sendSimple(out, 405, "Method Not Allowed", "text/plain", ByteArray(0), true)
                return
            }

            val segments = path.trimStart('/').split('/')
            val kind = segments.getOrNull(0).orEmpty()
            val rawTok = segments.getOrNull(1).orEmpty().substringBefore('.')
            val entry = entries[rawTok]
            if (entry == null) {
                sendSimple(out, 404, "Not Found", "text/plain", ByteArray(0), true)
                return
            }

            val headOnly = method == "HEAD"
            when (kind) {
                "prog" -> serveProgressive(entry, rangeHeader, headOnly, out)
                "hls" -> serveRewrittenPlaylist(entry, headOnly, out)
                "seg" -> serveHlsSegment(entry, segments.getOrNull(2).orEmpty(), rangeHeader, headOnly, out)
                else -> sendSimple(out, 404, "Not Found", "text/plain", ByteArray(0), true)
            }
        } catch (_: EOFException) {
        } catch (t: Throwable) {
            Log.d(TAG, "Client stream ended: ${t.message}")
        } finally {
            try { sock.close() } catch (_: Throwable) {}
        }
    }

    private fun openFollowingRedirects(
        startUrl: String,
        method: String,
        rangeHeader: String?,
        readTimeoutMs: Int = 15000,
        forceClose: Boolean = false
    ): HttpURLConnection? {
        var current = startUrl
        repeat(5) {
            if (!running.get()) return null
            val conn = (URL(current).openConnection() as HttpURLConnection).apply {
                requestMethod = method
                connectTimeout = 8000
                readTimeout = readTimeoutMs
                instanceFollowRedirects = false
                setRequestProperty("User-Agent", USER_AGENT)
                setRequestProperty("Accept-Encoding", "identity")
                if (forceClose) setRequestProperty("Connection", "close")
                if (!rangeHeader.isNullOrBlank()) setRequestProperty("Range", rangeHeader)
            }
            val code = try {
                conn.responseCode
            } catch (t: Throwable) {
                try { conn.disconnect() } catch (_: Throwable) {}
                throw t
            }
            if (code in listOf(301, 302, 303, 307, 308)) {
                val loc = conn.getHeaderField("Location").orEmpty()
                try { conn.disconnect() } catch (_: Throwable) {}
                if (loc.isBlank()) return null
                current = resolveUrl(current, loc)
                if (current.isBlank()) return null
                return@repeat
            }
            return conn
        }
        return null
    }

    private fun refreshEntryUrl(entry: StreamEntry): Boolean {
        if (entry.trackId.isBlank()) return false
        val refreshed = onRefreshStreamUrl?.invoke(entry.trackId) ?: return false
        if (refreshed.isBlank()) return false
        synchronized(entry.playlistLock) {
            entry.upstreamUrl = refreshed
            entry.playlist = null
            entry.mapBytes = null
        }
        return true
    }

    private fun serveProgressive(entry: StreamEntry, rangeHeader: String?, headOnly: Boolean, out: BufferedOutputStream) {
        var retriedRefresh = false
        while (running.get() && entries.containsKey(entry.token)) {
            var conn: HttpURLConnection? = null
            try {
                val method = if (headOnly) "HEAD" else "GET"
                conn = openFollowingRedirects(entry.upstreamUrl, method, rangeHeader, readTimeoutMs = 5500)
                if (conn == null) {
                    sendSimple(out, 502, "Bad Gateway", "text/plain", ByteArray(0), true)
                    return
                }
                var code = conn.responseCode
                // Many CDN signed progressive URLs reject HEAD (403/405) — fall back to 1-byte Range GET.
                if (headOnly && (code == 403 || code == 405)) {
                    try { conn.disconnect() } catch (_: Throwable) {}
                    conn = openFollowingRedirects(entry.upstreamUrl, "GET", rangeHeader ?: "bytes=0-0", readTimeoutMs = 5500)
                    code = conn?.responseCode ?: 502
                }
                if ((code == 401 || code == 403) && !retriedRefresh && refreshEntryUrl(entry)) {
                    retriedRefresh = true
                    try { conn?.disconnect() } catch (_: Throwable) {}
                    continue
                }
                if (code == 416) {
                    val cr = conn?.getHeaderField("Content-Range") ?: "bytes */*"
                    val hdr416 = "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: $cr\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"
                    out.write(hdr416.toByteArray(Charsets.US_ASCII))
                    out.flush()
                    return
                }
                if (code !in 200..299 || conn == null) {
                    sendSimple(out, 502, "Bad Gateway", "text/plain", ByteArray(0), true)
                    return
                }
                val ct = conn.contentType ?: entry.mimeType.ifBlank { "audio/mpeg" }
                val len = conn.contentLengthLong
                val cr = conn.getHeaderField("Content-Range")
                val ar = conn.getHeaderField("Accept-Ranges") ?: "bytes"
                val hdr = StringBuilder()
                hdr.append("HTTP/1.1 ").append(code).append(if (code == 206) " Partial Content" else " OK").append("\r\n")
                hdr.append("Content-Type: ").append(ct).append("\r\n")
                hdr.append("Accept-Ranges: ").append(ar).append("\r\n")
                if (!cr.isNullOrBlank()) hdr.append("Content-Range: ").append(cr).append("\r\n")
                if (len >= 0 && !headOnly) hdr.append("Content-Length: ").append(len).append("\r\n")
                hdr.append("Connection: close\r\n\r\n")
                out.write(hdr.toString().toByteArray(Charsets.US_ASCII))
                out.flush()
                if (headOnly) return

                val baseStart = parseByteRangeSpan(rangeHeader)?.first ?: 0L
                var written = 0L
                val buf = ByteArray(16384)
                val upHost = urlHostLower(entry.upstreamUrl)
                var forceRangeChunk = upHost != null && chunkedHosts.contains(upHost)
                try {
                    if (!forceRangeChunk) {
                        conn.inputStream.use { up ->
                            while (running.get() && entries.containsKey(entry.token)) {
                                val n = up.read(buf)
                                if (n < 0) break
                                out.write(buf, 0, n)
                                written += n
                            }
                        }
                    }
                } catch (t: Throwable) {
                    if (written <= 0L && len != 0L) throw t
                    if (upHost != null) chunkedHosts.add(upHost)
                    forceRangeChunk = true
                    Log.w(TAG, "Progressive stall at $written/${if (len >= 0) len else -1}, switching to chunked resume: ${t.message}")
                }
                if (forceRangeChunk) {
                    val reqEnd = parseByteRangeSpan(rangeHeader)?.second
                    var curPos = baseStart + written
                    val totalEnd = when {
                        reqEnd != null -> reqEnd
                        len >= 0L -> baseStart + len - 1L
                        else -> Long.MAX_VALUE
                    }
                    var emptyRetries = 0
                    while (running.get() && entries.containsKey(entry.token) && curPos <= totalEnd) {
                        val endByte = minOf(totalEnd, curPos + TSPU_CHUNK_SIZE - 1L)
                        val chunkRes = downloadSingleAttempt(
                            entry.upstreamUrl,
                            "bytes=$curPos-$endByte",
                            entry.token,
                            readTimeoutMs = 6000,
                            forceClose = true
                        )
                        val bytes = chunkRes.bytes
                        if (bytes == null || bytes.isEmpty()) {
                            if (chunkRes.status == 416) break
                            if (++emptyRetries >= 2) break
                            continue
                        }
                        emptyRetries = 0
                        out.write(bytes)
                        curPos += bytes.size
                        if (bytes.size.toLong() < (endByte - (curPos - bytes.size) + 1L) && totalEnd == Long.MAX_VALUE) {
                            break
                        }
                    }
                }
                out.flush()
                return
            } finally {
                try { conn?.disconnect() } catch (_: Throwable) {}
            }
        }
    }

    private fun ensurePlaylist(entry: StreamEntry): HlsPlaylist? {
        entry.playlist?.let { return it }
        synchronized(entry.playlistLock) {
            entry.playlist?.let { return it }
            var currentUrl = entry.upstreamUrl
            var didRefresh = false
            var hops = 0
            while (hops < 5) {
                ++hops
                val res = downloadUrlBytesWithStatus(currentUrl, null, entry.token)
                if ((res.status == 401 || res.status == 403) && !didRefresh && refreshEntryUrl(entry)) {
                    didRefresh = true
                    currentUrl = entry.upstreamUrl
                    continue
                }
                val rawBytes = res.bytes ?: return null
                val body = String(rawBytes, Charsets.UTF_8)
                if (!body.startsWith("#EXTM3U")) return null
                val parsed = try {
                    parseM3u8(res.finalUrl ?: currentUrl, body)
                } catch (_: IllegalArgumentException) {
                    return null
                }
                if (parsed.hasUnsupportedKey || (!parsed.isMaster && parsed.segments.isEmpty())) return null
                if (parsed.isMaster && !parsed.variantUrl.isNullOrBlank()) {
                    currentUrl = parsed.variantUrl
                } else {
                    entry.playlist = parsed
                    return parsed
                }
            }
            return null
        }
    }

    private fun serveRewrittenPlaylist(entry: StreamEntry, headOnly: Boolean, out: BufferedOutputStream) {
        val parsed = ensurePlaylist(entry)
        if (parsed == null || parsed.segments.isEmpty()) {
            sendSimple(out, 502, "Bad Gateway", "text/plain", ByteArray(0), true)
            return
        }
        val localBase = "http://127.0.0.1:$port"
        val body = rewriteM3u8(parsed, localBase, entry.token).toByteArray(Charsets.UTF_8)
        sendSimple(out, 200, "OK", "application/vnd.apple.mpegurl", body, headOnly)

        // Prefetch init map and opening segments so playback starts immediately.
        prefetchSegmentAsync(entry, parsed, "map")
        prefetchSegmentAsync(entry, parsed, "0")
    }

    private fun serveHlsSegment(
        entry: StreamEntry,
        segKey: String,
        rangeHeader: String?,
        headOnly: Boolean,
        out: BufferedOutputStream
    ) {
        val parsed = ensurePlaylist(entry)
        if (parsed == null) {
            sendSimple(out, 404, "Not Found", "text/plain", ByteArray(0), true)
            return
        }
        val data = fetchOrCachedSegment(entry, parsed, segKey)
        if (data == null) {
            sendSimple(out, 502, "Bad Gateway", "text/plain", ByteArray(0), true)
            return
        }

        val idxNum = segKey.toIntOrNull()
        if (idxNum != null) {
            if (idxNum + 1 < parsed.segments.size) {
                prefetchSegmentAsync(entry, parsed, (idxNum + 1).toString())
            }
            if (idxNum + 2 < parsed.segments.size) {
                prefetchSegmentAsync(entry, parsed, (idxNum + 2).toString())
            }
        }

        val ct = detectSegmentContentType(segKey, data, entry.mimeType)

        if (!rangeHeader.isNullOrBlank() && rangeHeader.lowercase().startsWith("bytes=")) {
            val spec = rangeHeader.substringAfter('=').substringBefore(',').trim()
            val dash = spec.indexOf('-')
            val total = data.size.toLong()
            if (total == 0L || dash < 0) {
                val hdr416 = "HTTP/1.1 416 Range Not Satisfiable\r\n" +
                    "Content-Range: bytes */$total\r\n" +
                    "Content-Length: 0\r\n" +
                    "Connection: close\r\n\r\n"
                out.write(hdr416.toByteArray(Charsets.US_ASCII))
                out.flush()
                return
            }
            val start: Long
            val end: Long
            if (dash == 0) {
                val suffix = spec.substring(1).toLongOrNull() ?: 0L
                if (suffix <= 0L) {
                    val hdr416 = "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */$total\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"
                    out.write(hdr416.toByteArray(Charsets.US_ASCII))
                    out.flush()
                    return
                }
                start = (total - suffix).coerceAtLeast(0L)
                end = total - 1L
            } else {
                val s = spec.substring(0, dash).toLongOrNull() ?: 0L
                val e = spec.substring(dash + 1).toLongOrNull()
                if (s < 0L || s >= total) {
                    val hdr416 = "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */$total\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"
                    out.write(hdr416.toByteArray(Charsets.US_ASCII))
                    out.flush()
                    return
                }
                start = s
                end = (e ?: (total - 1L)).coerceIn(start, total - 1L)
            }
            val sliceLen = (end - start + 1L).toInt()
            val hdr = "HTTP/1.1 206 Partial Content\r\n" +
                "Content-Type: $ct\r\n" +
                "Accept-Ranges: bytes\r\n" +
                "Content-Range: bytes $start-$end/$total\r\n" +
                "Content-Length: $sliceLen\r\n" +
                "Connection: close\r\n\r\n"
            out.write(hdr.toByteArray(Charsets.US_ASCII))
            if (!headOnly && sliceLen > 0) out.write(data, start.toInt(), sliceLen)
            out.flush()
            return
        }

        sendSimple(out, 200, "OK", ct, data, headOnly)
    }

    private fun detectSegmentContentType(segKey: String, data: ByteArray, hintMime: String): String {
        if (segKey == "map" || hintMime.contains("mp4", ignoreCase = true) || hintMime.contains("mp4a", ignoreCase = true)) {
            return "audio/mp4"
        }
        if (data.size >= 8) {
            val box = String(data, 4, 4, Charsets.US_ASCII)
            if (box == "ftyp" || box == "moof" || box == "styp" || box == "sidx") return "audio/mp4"
        }
        if (data.size >= 3 && data[0] == 'I'.code.toByte() && data[1] == 'D'.code.toByte() && data[2] == '3'.code.toByte()) {
            return "audio/mpeg"
        }
        if (data.isNotEmpty() && data[0] == 0x47.toByte()) return "video/mp2t"
        if (data.size >= 2 && (data[0].toInt() and 0xFF) == 0xFF && ((data[1].toInt() and 0xE0) == 0xE0)) {
            return "audio/mpeg"
        }
        return if (hintMime.contains("mpeg", ignoreCase = true) && !hintMime.contains("mpegurl", ignoreCase = true)) {
            "audio/mpeg"
        } else {
            "video/mp2t"
        }
    }

    private fun prefetchSegmentAsync(entry: StreamEntry, parsed: HlsPlaylist, segKey: String) {
        if (segKey == "map" && entry.mapBytes != null) return
        val cacheKey = "${entry.token}:$segKey"
        synchronized(segCacheLock) {
            if (segCache.containsKey(cacheKey)) return
        }
        try {
            prefetchPool.submit {
                if (running.get() && entries.containsKey(entry.token)) {
                    fetchOrCachedSegment(entry, parsed, segKey)
                }
            }
        } catch (_: Throwable) {}
    }

    private fun fetchOrCachedSegment(entry: StreamEntry, parsed: HlsPlaylist, segKey: String): ByteArray? {
        if (segKey == "map") {
            entry.mapBytes?.let { return it }
        }
        val cacheKey = "${entry.token}:$segKey"
        synchronized(segCacheLock) {
            segCache[cacheKey]?.let { return it }
        }
        val created = CompletableFuture<ByteArray?>()
        val existing = inFlightSegments.putIfAbsent(cacheKey, created)
        if (existing != null) {
            return try {
                existing.get(25, TimeUnit.SECONDS)
            } catch (_: Throwable) {
                null
            }
        }
        var result: ByteArray? = null
        try {
            result = loadAndDecryptSegment(entry, parsed, segKey, cacheKey)
            return result
        } finally {
            inFlightSegments.remove(cacheKey, created)
            created.complete(result)
        }
    }

    private fun loadAndDecryptSegment(
        entry: StreamEntry,
        parsed: HlsPlaylist,
        segKey: String,
        cacheKey: String
    ): ByteArray? {
        var curPl = parsed
        var didRefresh = false
        while (running.get() && entries.containsKey(entry.token)) {
            val targetUrl: String
            val byteRange: String?
            val segObj: HlsSegment?
            if (segKey == "map") {
                targetUrl = curPl.mapUri ?: return null
                byteRange = curPl.mapByteRange
                segObj = null
            } else {
                val idx = segKey.toIntOrNull() ?: return null
                segObj = curPl.segments.getOrNull(idx) ?: return null
                targetUrl = segObj.uri
                byteRange = segObj.byteRange
            }
            val span = byteRange?.let { byteSpan(it, 0) }
            val rangeHdr = span?.let { "bytes=${it.first}-${it.last}" }
            val res = downloadUrlBytesWithStatus(targetUrl, rangeHdr, entry.token)
            if ((res.status == 401 || res.status == 403) && !didRefresh && refreshEntryUrl(entry)) {
                didRefresh = true
                curPl = ensurePlaylist(entry) ?: return null
                continue
            }
            var bytes = res.bytes?.takeIf { it.isNotEmpty() } ?: return null
            if (span != null) {
                val expected = span.last - span.first + 1L
                if (res.status == 200) {
                    // A CDN may ignore Range and send the whole object. Do not
                    // pass that object to the decoder as a map or fragment.
                    if (span.last >= bytes.size) return null
                    bytes = bytes.copyOfRange(span.first.toInt(), span.last.toInt() + 1)
                }
                if (bytes.size.toLong() != expected) return null
            }
            if (segObj != null && segObj.keyMethod == "AES-128" && !segObj.keyUri.isNullOrBlank()) {
                val seqNum = curPl.mediaSequence + (segKey.toIntOrNull() ?: 0).toLong()
                bytes = decryptAes128(entry, segObj.keyUri, segObj.keyIv, seqNum, bytes) ?: return null
            }
            if (segKey == "map") {
                entry.mapBytes = bytes
            } else {
                synchronized(segCacheLock) {
                    if (entries.containsKey(entry.token) && bytes.size <= MAX_CACHE_BYTES) {
                        segCache[cacheKey] = bytes
                        var size = segCache.values.sumOf { it.size }
                        val iter = segCache.values.iterator()
                        while (size > MAX_CACHE_BYTES && iter.hasNext()) {
                            size -= iter.next().size
                            iter.remove()
                        }
                    }
                }
            }
            return bytes
        }
        return null
    }

    private fun decryptAes128(
        entry: StreamEntry,
        keyUri: String,
        ivHex: String?,
        seqNum: Long,
        encrypted: ByteArray
    ): ByteArray? {
        val keyBytes = entry.keyCache[keyUri] ?: run {
            val downloaded = downloadUrlBytes(keyUri, null, entry.token) ?: return null
            if (downloaded.size != 16) return null
            entry.keyCache.putIfAbsent(keyUri, downloaded)
            downloaded
        }
        val iv = ByteArray(16)
        if (!ivHex.isNullOrBlank()) {
            val clean = ivHex.removePrefix("0x").removePrefix("0X").padStart(32, '0').takeLast(32)
            for (i in 0 until 16) {
                iv[i] = clean.substring(i * 2, i * 2 + 2).toInt(16).toByte()
            }
        } else {
            var v = seqNum
            for (i in 15 downTo 8) {
                iv[i] = (v and 0xFFL).toByte()
                v = v ushr 8
            }
        }
        return try {
            val cipher = javax.crypto.Cipher.getInstance("AES/CBC/PKCS5Padding")
            cipher.init(
                javax.crypto.Cipher.DECRYPT_MODE,
                javax.crypto.spec.SecretKeySpec(keyBytes, "AES"),
                javax.crypto.spec.IvParameterSpec(iv)
            )
            cipher.doFinal(encrypted)
        } catch (t: Throwable) {
            Log.w(TAG, "AES-128 decrypt failed: ${t.message}")
            null
        }
    }

    private data class DownloadResult(
        val status: Int,
        val bytes: ByteArray?,
        val contentRange: String? = null,
        val stalled: Boolean = false,
        val finalUrl: String? = null
    )

    private fun urlHostLower(urlStr: String): String? = try {
        URL(urlStr).host?.lowercase()?.takeIf { it.isNotBlank() }
    } catch (_: Throwable) {
        null
    }

    private fun parseByteRangeSpan(rangeHeader: String?): Pair<Long, Long?>? {
        if (rangeHeader.isNullOrBlank()) return null
        val lower = rangeHeader.trim().lowercase()
        if (!lower.startsWith("bytes=")) return null
        val spec = lower.substringAfter('=').substringBefore(',').trim()
        val dash = spec.indexOf('-')
        if (dash <= 0) return null
        val start = spec.substring(0, dash).toLongOrNull() ?: return null
        val end = spec.substring(dash + 1).trim().takeIf { it.isNotEmpty() }?.toLongOrNull()
        return start to end
    }

    private fun parseContentRangeTotal(contentRange: String?): Long? {
        if (contentRange.isNullOrBlank()) return null
        val slash = contentRange.lastIndexOf('/')
        if (slash < 0) return null
        return contentRange.substring(slash + 1).trim().toLongOrNull()
    }

    private fun validPartial(request: String?, contentRange: String?, length: Int): Boolean {
        val span = parseByteRangeSpan(request) ?: return false
        val match = contentRange?.let { CONTENT_RANGE.matchEntire(it.trim()) } ?: return false
        val start = match.groupValues[1].toLongOrNull() ?: return false
        val end = match.groupValues[2].toLongOrNull() ?: return false
        val total = match.groupValues[3]
        if (total != "*" && (total.toLongOrNull() ?: return false) <= end) return false
        return start == span.first && end >= start && end <= (span.second ?: Long.MAX_VALUE) &&
            length > 0 && end - start == length - 1L
    }

    private fun downloadUrlBytes(urlStr: String, rangeHeader: String?, token: String? = null): ByteArray? {
        return downloadUrlBytesWithStatus(urlStr, rangeHeader, token).bytes
    }

    private fun downloadUrlBytesWithStatus(urlStr: String, rangeHeader: String?, token: String? = null): DownloadResult {
        val isPlaylist = urlStr.contains(".m3u8", ignoreCase = true)
        val host = urlHostLower(urlStr)
        if (!isPlaylist && host != null && chunkedHosts.contains(host)) {
            return downloadRangeChunked(urlStr, rangeHeader, token)
        }
        val first = downloadSingleAttempt(
            urlStr,
            rangeHeader,
            token,
            readTimeoutMs = if (isPlaylist) 10000 else 2200,
            forceClose = false
        )
        if (first.bytes != null || !first.stalled || isPlaylist) {
            return first
        }
        if (host != null && chunkedHosts.add(host)) {
            Log.i(TAG, "Detected mid-stream stall on $host, enabling 12KB range chunking")
        }
        return downloadRangeChunked(urlStr, rangeHeader, token)
    }

    private fun downloadSingleAttempt(
        urlStr: String,
        rangeHeader: String?,
        token: String?,
        readTimeoutMs: Int,
        forceClose: Boolean
    ): DownloadResult {
        var conn: HttpURLConnection? = null
        var receivedAny = false
        var statusSeen = 0
        var didStall = false
        return try {
            conn = openFollowingRedirects(urlStr, "GET", rangeHeader, readTimeoutMs = readTimeoutMs, forceClose = forceClose)
                ?: return DownloadResult(502, null)
            val code = conn.responseCode
            statusSeen = code
            val cr = conn.getHeaderField("Content-Range")
            if (code !in 200..299) return DownloadResult(code, null, cr, false)
            val expectedLen = conn.contentLengthLong
            conn.inputStream.use { ins ->
                val baos = ByteArrayOutputStream(32768)
                val buf = ByteArray(16384)
                while (running.get() && (token == null || entries.containsKey(token))) {
                    val n = ins.read(buf)
                    if (n < 0) break
                    receivedAny = true
                    if (baos.size() + n > MAX_MEDIA_BYTES) {
                        Log.w(TAG, "Download exceeded 24MB limit")
                        return DownloadResult(502, null)
                    }
                    baos.write(buf, 0, n)
                }
                if (!running.get() || (token != null && !entries.containsKey(token))) {
                    return DownloadResult(499, null)
                }
                val arr = baos.toByteArray()
                if (expectedLen > 0 && arr.size.toLong() < expectedLen) {
                    Log.w(TAG, "Truncated body (${arr.size}/$expectedLen)")
                    didStall = true
                    return DownloadResult(code, null, cr, stalled = true)
                }
                if (code == 206 && !validPartial(rangeHeader, cr, arr.size)) return DownloadResult(502, null)
                DownloadResult(code, arr, cr, finalUrl = conn.url.toExternalForm())
            }
        } catch (t: SocketTimeoutException) {
            Log.w(TAG, "Stream timeout (receivedAny=$receivedAny)")
            didStall = true
            DownloadResult(if (statusSeen > 0) statusSeen else 502, null, stalled = true)
        } catch (t: Throwable) {
            Log.w(TAG, "Stream download failed: ${t.javaClass.simpleName}")
            didStall = receivedAny
            DownloadResult(502, null, stalled = receivedAny)
        } finally {
            val c = conn
            if (c != null) {
                if (didStall) {
                    try { clientPool.submit { try { c.disconnect() } catch (_: Throwable) {} } } catch (_: Throwable) {}
                } else {
                    try { c.disconnect() } catch (_: Throwable) {}
                }
            }
        }
    }

    private fun downloadRangeChunked(urlStr: String, rangeHeader: String?, token: String?): DownloadResult {
        val span = parseByteRangeSpan(rangeHeader)
        val reqStart = span?.first ?: 0L
        val reqEnd = span?.second
        fun endOfChunk(start: Long, end: Long) = start + minOf(TSPU_CHUNK_SIZE - 1, end - start)
        val firstEnd = endOfChunk(reqStart, reqEnd ?: Long.MAX_VALUE)
        var probe = downloadSingleAttempt(urlStr, "bytes=$reqStart-$firstEnd", token, readTimeoutMs = 5500, forceClose = true)
        if (probe.bytes == null && probe.status == 502) {
            probe = downloadSingleAttempt(urlStr, "bytes=$reqStart-$firstEnd", token, readTimeoutMs = 6500, forceClose = true)
        }
        val firstBytes = probe.bytes ?: return DownloadResult(probe.status, null)
        if (probe.status == 200) {
            return probe
        }
        // Keep ranged responses distinct from HTTP 200 on an ignored Range.
        fun assembled(data: ByteArray) = DownloadResult(if (span != null) 206 else 200, data, finalUrl = probe.finalUrl)
        val totalSize = parseContentRangeTotal(probe.contentRange)
        val targetEnd = when {
            reqEnd != null && totalSize != null -> minOf(reqEnd, totalSize - 1L)
            reqEnd != null -> reqEnd
            totalSize != null -> totalSize - 1L
            else -> null
        }
        val firstCoveredEnd = reqStart + firstBytes.size.toLong() - 1L
        if (targetEnd != null && firstCoveredEnd >= targetEnd) {
            return assembled(firstBytes)
        }
        if (firstBytes.size.toLong() < (firstEnd - reqStart + 1L)) {
            return if (targetEnd == null) assembled(firstBytes) else DownloadResult(502, null)
        }
        if (targetEnd == null) {
            // Rare server omitting total length in Content-Range: step sequentially until short/416.
            val baos = ByteArrayOutputStream(firstBytes.size * 4)
            baos.write(firstBytes)
            var nextPos = firstCoveredEnd + 1L
            while (running.get() && (token == null || entries.containsKey(token)) && baos.size() < MAX_MEDIA_BYTES) {
                val part = downloadSingleAttempt(
                    urlStr, "bytes=$nextPos-${nextPos + TSPU_CHUNK_SIZE - 1L}", token, readTimeoutMs = 5500, forceClose = true
                )
                if (part.status == 416) break
                val pb = part.bytes ?: return DownloadResult(502, null)
                if (part.status != 206 || pb.size > MAX_MEDIA_BYTES - baos.size()) return DownloadResult(502, null)
                if (pb.isEmpty()) break
                baos.write(pb)
                nextPos += pb.size
                if (pb.size.toLong() < TSPU_CHUNK_SIZE) break
            }
            if (baos.size() >= MAX_MEDIA_BYTES || !running.get() ||
                (token != null && !entries.containsKey(token))) return DownloadResult(502, null)
            return assembled(baos.toByteArray())
        }

        val spanTotal = targetEnd - reqStart + 1L
        if (spanTotal > MAX_MEDIA_BYTES) {
            Log.w(TAG, "Chunked download exceeded 24MB cap: $spanTotal")
            return DownloadResult(502, null)
        }

        val chunks = ArrayList<Pair<Long, Long>>()
        var cur = firstCoveredEnd + 1L
        while (cur <= targetEnd) {
            val end = endOfChunk(cur, targetEnd)
            chunks.add(cur to end)
            cur = end + 1L
        }
        if (chunks.isEmpty()) return assembled(firstBytes)

        val futures = ArrayList<Future<ByteArray?>>(chunks.size)
        for ((s, e) in chunks) {
            futures.add(chunkPool.submit(Callable<ByteArray?> {
                if (!running.get() || (token != null && !entries.containsKey(token))) return@Callable null
                var res = downloadSingleAttempt(urlStr, "bytes=$s-$e", token, readTimeoutMs = 5500, forceClose = true)
                if (res.bytes == null && running.get() && (token == null || entries.containsKey(token))) {
                    res = downloadSingleAttempt(urlStr, "bytes=$s-$e", token, readTimeoutMs = 6500, forceClose = true)
                }
                res.bytes?.takeIf { res.status == 206 && it.size.toLong() == e - s + 1L }
            }))
        }

        val out = ByteArray(spanTotal.toInt())
        System.arraycopy(firstBytes, 0, out, 0, firstBytes.size)
        var offset = firstBytes.size
        for (i in futures.indices) {
            val part = try {
                futures[i].get()
            } catch (_: Throwable) {
                null
            }
            if (part == null || offset + part.size > out.size) {
                for (j in i + 1 until futures.size) futures[j].cancel(true)
                return DownloadResult(502, null)
            }
            System.arraycopy(part, 0, out, offset, part.size)
            offset += part.size
        }
        return if (offset == out.size) assembled(out) else DownloadResult(502, null)
    }

    private fun sendSimple(
        out: BufferedOutputStream,
        code: Int,
        reason: String,
        contentType: String,
        body: ByteArray,
        headOnly: Boolean
    ) {
        val hdr = "HTTP/1.1 $code $reason\r\n" +
            "Content-Type: $contentType\r\n" +
            "Accept-Ranges: bytes\r\n" +
            "Content-Length: ${body.size}\r\n" +
            "Connection: close\r\n\r\n"
        out.write(hdr.toByteArray(Charsets.US_ASCII))
        if (!headOnly && body.isNotEmpty()) {
            out.write(body)
        }
        out.flush()
    }

    private fun readAsciiLine(ins: InputStream): String? {
        val baos = ByteArrayOutputStream(64)
        var gotAny = false
        while (true) {
            val b = ins.read()
            if (b < 0) return if (gotAny) baos.toString("US-ASCII") else null
            gotAny = true
            if (b == '\n'.code) break
            if (b != '\r'.code) baos.write(b)
        }
        return baos.toString("US-ASCII")
    }
}
