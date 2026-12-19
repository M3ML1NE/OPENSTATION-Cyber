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
import java.net.URI
import java.net.URL
import java.nio.ByteBuffer
import java.nio.charset.Charset
import java.nio.charset.CodingErrorAction
import java.util.Locale
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicLong

class RadioStreamProxy(
    private val onMetadata: (token: String, artist: String, title: String) -> Unit
) {
    companion object {
        private const val TAG = "RadioStreamProxy"
        private const val USER_AGENT = "OpenStationMax/1.6"
        private const val MAX_REDIRECTS = 6

        fun decodeIcyText(bytes: ByteArray, length: Int = bytes.size): String {
            if (length <= 0) return ""
            var actualLen = 0
            while (actualLen < length && bytes[actualLen].toInt() != 0) {
                actualLen++
            }
            if (actualLen == 0) return ""
            val slice = if (actualLen == bytes.size) bytes else bytes.copyOf(actualLen)
            return try {
                val dec = Charsets.UTF_8.newDecoder()
                    .onMalformedInput(CodingErrorAction.REPORT)
                    .onUnmappableCharacter(CodingErrorAction.REPORT)
                dec.decode(ByteBuffer.wrap(slice)).toString()
            } catch (_: Throwable) {
                try {
                    String(slice, Charset.forName("windows-1251"))
                } catch (_: Throwable) {
                    String(slice, Charsets.ISO_8859_1)
                }
            }
        }

        fun parseIcyStreamTitle(metaString: String): String {
            if (metaString.isBlank()) return ""
            val idx = metaString.indexOf("StreamTitle=", ignoreCase = true)
            if (idx < 0) return ""
            val rest = metaString.substring(idx + "StreamTitle=".length).trimStart()
            if (rest.isEmpty()) return ""
            val quote = rest[0]
            if (quote == '\'' || quote == '"') {
                val endMarker = "$quote;"
                val endIdx = rest.indexOf(endMarker, startIndex = 1)
                val raw = if (endIdx >= 1) {
                    rest.substring(1, endIdx)
                } else {
                    rest.substring(1).substringBeforeLast(quote)
                }
                return raw.trim()
            }
            return rest.substringBefore(';').trim()
        }

        fun splitArtistAndTitle(rawTitle: String, stationName: String): Pair<String, String> {
            val clean = rawTitle.replace(Regex("\\s+"), " ").trim()
            if (clean.isEmpty()) return stationName to ""
            val separators = listOf(" — ", " - ", " – ")
            for (sep in separators) {
                val pos = clean.indexOf(sep)
                if (pos > 0 && pos + sep.length < clean.length) {
                    val artist = clean.substring(0, pos).trim()
                    val title = clean.substring(pos + sep.length).trim()
                    if (artist.isNotEmpty() && title.isNotEmpty()) {
                        return artist to title
                    }
                }
            }
            return stationName to clean
        }

        fun isHlsUrl(url: String, contentType: String? = null): Boolean {
            val noQuery = url.substringBefore('?').substringBefore('#').lowercase(Locale.US)
            if (noQuery.endsWith(".m3u8")) return true
            val ct = (contentType ?: "").lowercase(Locale.US)
            return ct.contains("application/vnd.apple.mpegurl") || ct.contains("application/x-mpegurl")
        }

        fun isAacStream(url: String, contentType: String? = null): Boolean {
            if (isHlsUrl(url, contentType)) return false
            val ct = (contentType ?: "").lowercase(Locale.US)
            if (ct.contains("audio/aac") || ct.contains("audio/aacp") || ct.contains("audio/x-aac")) return true
            val noQuery = url.substringBefore('?').substringBefore('#').lowercase(Locale.US)
            return noQuery.endsWith(".aac") || noQuery.endsWith(".aacp")
        }

        fun isHlsContent(body: String): Boolean =
            body.contains("#EXT-X-STREAM-INF") ||
                body.contains("#EXT-X-TARGETDURATION") ||
                body.contains("#EXT-X-MEDIA-SEQUENCE")

        fun extractStreamUrlFromPlaylist(body: String, baseUrl: String): String? {
            if (body.isBlank() || isHlsContent(body)) return null
            val lines = body.lines()
            for (raw in lines) {
                val line = raw.trim()
                if (line.isEmpty() || line.startsWith("#")) continue
                if (line.startsWith("File", ignoreCase = true) && line.contains('=')) {
                    val target = line.substringAfter('=').trim()
                    resolveCandidate(target, baseUrl)?.let { return it }
                } else if (!line.startsWith("[") && !line.contains('=') || line.startsWith("http", ignoreCase = true)) {
                    resolveCandidate(line, baseUrl)?.let { return it }
                }
            }
            return null
        }

        private fun resolveCandidate(candidate: String, baseUrl: String): String? {
            if (candidate.isEmpty()) return null
            return try {
                val resolved = URI(baseUrl).resolve(candidate).toString()
                val low = resolved.lowercase(Locale.US)
                if (low.startsWith("http://") || low.startsWith("https://")) resolved else null
            } catch (_: Throwable) {
                null
            }
        }
    }

    data class PreparedTarget(
        val playableUrl: String,
        val token: String,
        val isHls: Boolean,
        val isAac: Boolean = false,
        val contentType: String = "",
        val upstreamUrl: String = ""
    )

    private data class StreamTarget(
        val id: String,
        val stationName: String,
        val upstreamUrl: String,
        val generation: Long
    )

    @Volatile
    private var running = false
    private var serverSocket: ServerSocket? = null
    @Volatile
    var port: Int = 0
        private set

    private val genCounter = AtomicLong(0L)
    private val targets = ConcurrentHashMap<String, StreamTarget>()
    private val acceptExec: ExecutorService = Executors.newSingleThreadExecutor()
    private val clientExec: ExecutorService = Executors.newCachedThreadPool()

    @Synchronized
    fun start(): Int {
        if (running && port > 0 && serverSocket?.isClosed == false) return port
        val ss = ServerSocket(0, 16, InetAddress.getByName("127.0.0.1"))
        serverSocket = ss
        port = ss.localPort
        running = true
        acceptExec.submit {
            while (running && !ss.isClosed) {
                try {
                    val sock = ss.accept()
                    clientExec.submit { handleClient(sock) }
                } catch (t: Throwable) {
                    if (running) Log.w(TAG, "Accept error: ${t.message}")
                }
            }
        }
        Log.i(TAG, "Radio loopback proxy listening on 127.0.0.1:$port")
        return port
    }

    @Synchronized
    fun stop() {
        running = false
        genCounter.incrementAndGet()
        targets.clear()
        try { serverSocket?.close() } catch (_: Throwable) {}
        serverSocket = null
        port = 0
        acceptExec.shutdownNow()
        clientExec.shutdownNow()
    }

    fun invalidateStreams() {
        genCounter.incrementAndGet()
        targets.clear()
    }

    /**
     * Resolves redirects and .pls/.m3u playlists so Stagefright/MediaPlayer always receives either
     * a direct HLS .m3u8 URL or a clean loopback URL on 127.0.0.1 with ICY metadata stripped.
     */
    fun prepareStream(rawUrl: String, stationName: String): PreparedTarget {
        val gen = genCounter.incrementAndGet()
        val resolved = resolveFinalStreamUrl(rawUrl)
        val id = UUID.randomUUID().toString().replace("-", "")
        if (resolved.isHls) {
            return PreparedTarget(
                playableUrl = resolved.url,
                token = id,
                isHls = true,
                isAac = false,
                contentType = resolved.contentType,
                upstreamUrl = resolved.url
            )
        }
        if (isAacStream(resolved.url, resolved.contentType)) {
            return PreparedTarget(
                playableUrl = resolved.url,
                token = id,
                isHls = false,
                isAac = true,
                contentType = resolved.contentType,
                upstreamUrl = resolved.url
            )
        }
        val localPort = start()
        if (targets.size > 6) targets.clear()
        targets[id] = StreamTarget(id, stationName, resolved.url, gen)
        return PreparedTarget(
            playableUrl = "http://127.0.0.1:$localPort/radio/$id",
            token = id,
            isHls = false,
            isAac = false,
            contentType = resolved.contentType,
            upstreamUrl = resolved.url
        )
    }

    private data class ResolvedUrl(val url: String, val isHls: Boolean, val contentType: String)

    private fun resolveFinalStreamUrl(initialUrl: String): ResolvedUrl {
        var current = initialUrl.trim()
        for (hop in 0 until MAX_REDIRECTS) {
            var conn: HttpURLConnection? = null
            try {
                conn = openConnection(current, withIcy = false)
                val code = conn.responseCode
                if (code in 300..399) {
                    val loc = conn.getHeaderField("Location")?.trim()
                    if (!loc.isNullOrEmpty()) {
                        current = URI(current).resolve(loc).toString()
                        continue
                    }
                }
                val ct = conn.contentType ?: ""
                val lowerPath = current.substringBefore('?').lowercase(Locale.US)
                if (isHlsUrl(current, ct)) {
                    return ResolvedUrl(current, isHls = true, contentType = ct)
                }
                val looksPlaylist = lowerPath.endsWith(".pls") || lowerPath.endsWith(".m3u") ||
                    ct.lowercase(Locale.US).contains("scpls") || ct.lowercase(Locale.US).contains("mpegurl")
                if (looksPlaylist) {
                    val bodyBytes = conn.inputStream.use { inp ->
                        val buf = ByteArray(16384)
                        val out = ByteArrayOutputStream()
                        while (out.size() < 65536) {
                            val r = inp.read(buf)
                            if (r <= 0) break
                            out.write(buf, 0, r)
                        }
                        out.toString("UTF-8")
                    }
                    if (isHlsContent(bodyBytes)) {
                        return ResolvedUrl(current, isHls = true, contentType = ct)
                    }
                    val next = extractStreamUrlFromPlaylist(bodyBytes, current)
                    if (!next.isNullOrEmpty() && next != current) {
                        current = next
                        continue
                    }
                }
                return ResolvedUrl(current, isHls = false, contentType = ct)
            } catch (_: Throwable) {
                return ResolvedUrl(current, isHls = isHlsUrl(current), contentType = "")
            } finally {
                try { conn?.disconnect() } catch (_: Throwable) {}
            }
        }
        return ResolvedUrl(current, isHls = isHlsUrl(current), contentType = "")
    }

    private fun openConnection(urlStr: String, withIcy: Boolean): HttpURLConnection {
        val conn = (URL(urlStr).openConnection() as HttpURLConnection).apply {
            instanceFollowRedirects = false
            connectTimeout = 7000
            readTimeout = 10000
            setRequestProperty("User-Agent", USER_AGENT)
            if (withIcy) setRequestProperty("Icy-MetaData", "1")
        }
        return conn
    }

    private fun handleClient(sock: Socket) {
        var upstreamConn: HttpURLConnection? = null
        try {
            sock.soTimeout = 15000
            val inp = BufferedInputStream(sock.getInputStream())
            val reqLine = readAsciiLine(inp) ?: return
            while (true) {
                val hdr = readAsciiLine(inp) ?: break
                if (hdr.isEmpty()) break
            }
            val parts = reqLine.split(' ')
            val method = parts.getOrNull(0)?.uppercase(Locale.US) ?: "GET"
            val rawPath = parts.getOrNull(1) ?: ""
            val id = rawPath.substringAfter("/radio/", "").substringBefore('?')
            val target = targets[id]
            val out = BufferedOutputStream(sock.getOutputStream())
            if (target == null || genCounter.get() != target.generation) {
                out.write("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n".toByteArray())
                out.flush()
                return
            }
            if (method == "HEAD") {
                out.write("HTTP/1.1 200 OK\r\nContent-Type: audio/mpeg\r\nConnection: close\r\n\r\n".toByteArray())
                out.flush()
                return
            }

            // Follow redirects right before streaming
            var streamUrl = target.upstreamUrl
            for (hop in 0 until MAX_REDIRECTS) {
                val c = openConnection(streamUrl, withIcy = true)
                val code = c.responseCode
                if (code in 300..399) {
                    val loc = c.getHeaderField("Location")?.trim()
                    c.disconnect()
                    if (!loc.isNullOrEmpty()) {
                        streamUrl = URI(streamUrl).resolve(loc).toString()
                        continue
                    }
                }
                upstreamConn = c
                break
            }
            val conn = upstreamConn ?: return
            val code = conn.responseCode
            if (code !in 200..299) {
                out.write("HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\nConnection: close\r\n\r\n".toByteArray())
                out.flush()
                return
            }
            val ct = (conn.contentType ?: "audio/mpeg").substringBefore(';').trim().ifEmpty { "audio/mpeg" }
            val metaInt = conn.getHeaderFieldInt("icy-metaint", 0)
            val headers = "HTTP/1.1 200 OK\r\nContent-Type: $ct\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n"
            out.write(headers.toByteArray(Charsets.US_ASCII))
            out.flush()

            val stream = BufferedInputStream(conn.inputStream, 16384)
            val buf = ByteArray(8192)
            var bytesLeft = if (metaInt > 0) metaInt else Int.MAX_VALUE
            var lastEmittedMeta = ""
            while (running && genCounter.get() == target.generation) {
                val maxRead = if (metaInt > 0) minOf(buf.size, bytesLeft) else buf.size
                val r = stream.read(buf, 0, maxRead)
                if (r < 0) break
                out.write(buf, 0, r)
                out.flush()
                if (metaInt > 0) {
                    bytesLeft -= r
                    if (bytesLeft == 0) {
                        val lenByte = stream.read()
                        if (lenByte < 0) break
                        val metaLen = (lenByte and 0xFF) * 16
                        if (metaLen > 0) {
                            val metaBuf = ByteArray(metaLen)
                            var got = 0
                            while (got < metaLen) {
                                val mr = stream.read(metaBuf, got, metaLen - got)
                                if (mr < 0) throw EOFException("ICY EOF")
                                got += mr
                            }
                            val decoded = decodeIcyText(metaBuf, metaLen)
                            val stTitle = parseIcyStreamTitle(decoded)
                            if (stTitle.isNotEmpty() && stTitle != lastEmittedMeta && genCounter.get() == target.generation) {
                                lastEmittedMeta = stTitle
                                val (artist, title) = splitArtistAndTitle(stTitle, target.stationName)
                                onMetadata(target.id, artist, title)
                            }
                        }
                        bytesLeft = metaInt
                    }
                }
            }
            out.flush()
        } catch (t: Throwable) {
            if (running) Log.d(TAG, "Stream relay ended: ${t.message}")
        } finally {
            try { upstreamConn?.disconnect() } catch (_: Throwable) {}
            try { sock.close() } catch (_: Throwable) {}
        }
    }

    private fun readAsciiLine(inp: InputStream): String? {
        val baos = ByteArrayOutputStream(128)
        while (true) {
            val b = inp.read()
            if (b == -1) return if (baos.size() == 0) null else baos.toString("ISO_8859_1")
            if (b == '\n'.code) {
                var s = baos.toString("ISO_8859_1")
                if (s.endsWith("\r")) s = s.dropLast(1)
                return s
            }
            if (baos.size() < 16384) baos.write(b)
        }
    }
}
