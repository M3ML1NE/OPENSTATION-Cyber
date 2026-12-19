package com.openstation.launcher

import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.media.MediaCodec
import android.media.MediaFormat
import android.os.PowerManager
import android.util.Log
import java.io.BufferedInputStream
import java.io.EOFException
import java.net.HttpURLConnection
import java.net.URI
import java.net.URL
import java.nio.ByteBuffer
import kotlin.math.max

class AdtsAacStreamPlayer(
    private val context: Context,
    private val stationName: String,
    private val upstreamUrl: String,
    private val onPrepared: () -> Unit,
    private val onMetadata: (artist: String, title: String) -> Unit,
    private val onEndedOrError: (reason: String) -> Unit
) {
    companion object {
        private const val TAG = "AdtsAacPlayer"
        private const val USER_AGENT = "OpenStationMax/1.6"
        private const val MAX_REDIRECTS = 6

        private val SAMPLE_RATES = intArrayOf(
            96000, 88200, 64000, 48000,
            44100, 32000, 24000, 22050,
            16000, 12000, 11025, 8000,
            7350
        )

        data class AdtsHeader(
            val profileMinus1: Int,
            val freqIdx: Int,
            val sampleRate: Int,
            val channelCount: Int,
            val headerSize: Int,
            val frameLength: Int
        )

        fun sampleRateForIndex(freqIdx: Int): Int =
            if (freqIdx in SAMPLE_RATES.indices) SAMPLE_RATES[freqIdx] else 0

        fun parseAdtsHeader(buf: ByteArray, offset: Int, available: Int): AdtsHeader? {
            if (available < 7 || offset < 0 || offset + 7 > buf.size) return null
            val b0 = buf[offset].toInt() and 0xFF
            val b1 = buf[offset + 1].toInt() and 0xFF
            if (b0 != 0xFF || (b1 and 0xF6) != 0xF0) return null

            val protectionAbsent = (b1 and 0x01) != 0
            val headerSize = if (protectionAbsent) 7 else 9
            if (available < headerSize) return null

            val b2 = buf[offset + 2].toInt() and 0xFF
            val b3 = buf[offset + 3].toInt() and 0xFF
            val b4 = buf[offset + 4].toInt() and 0xFF
            val b5 = buf[offset + 5].toInt() and 0xFF

            val profileMinus1 = (b2 ushr 6) and 0x03
            val freqIdx = (b2 ushr 2) and 0x0F
            val sampleRate = sampleRateForIndex(freqIdx)
            if (sampleRate <= 0) return null

            val chanCfg = ((b2 and 0x01) shl 2) or ((b3 ushr 6) and 0x03)
            val frameLength = ((b3 and 0x03) shl 11) or (b4 shl 3) or ((b5 ushr 5) and 0x07)
            if (frameLength <= headerSize || frameLength > 8192) return null

            return AdtsHeader(
                profileMinus1 = profileMinus1,
                freqIdx = freqIdx,
                sampleRate = sampleRate,
                channelCount = if (chanCfg == 0) 2 else chanCfg.coerceIn(1, 2),
                headerSize = headerSize,
                frameLength = frameLength
            )
        }

        fun buildAudioSpecificConfig(profileMinus1: Int, freqIdx: Int, chanCfg: Int): ByteArray {
            val aot = if (profileMinus1 == 0) 2 else (profileMinus1 + 1).coerceIn(1, 5)
            val ch = if (chanCfg <= 0) 2 else chanCfg.coerceIn(1, 7)
            val word = ((aot and 0x1F) shl 11) or ((freqIdx and 0x0F) shl 7) or ((ch and 0x0F) shl 3)
            return byteArrayOf(((word ushr 8) and 0xFF).toByte(), (word and 0xFF).toByte())
        }
    }

    @Volatile
    private var stopped = false
    @Volatile
    private var currentVolume = 1.0f
    @Volatile
    private var connRef: HttpURLConnection? = null
    @Volatile
    private var audioTrackRef: AudioTrack? = null
    private var workerThread: Thread? = null

    fun setVolume(gain: Float) {
        val g = gain.coerceIn(0f, 1f)
        currentVolume = g
        try {
            audioTrackRef?.setVolume(g)
        } catch (_: Throwable) {}
    }

    fun start() {
        val t = Thread({ runLoop() }, "AdtsAacPlayer")
        t.isDaemon = true
        workerThread = t
        t.start()
    }

    fun stop() {
        stopped = true
        try { connRef?.disconnect() } catch (_: Throwable) {}
        try {
            audioTrackRef?.let {
                if (it.playState == AudioTrack.PLAYSTATE_PLAYING) it.pause()
                it.flush()
            }
        } catch (_: Throwable) {}
        workerThread?.interrupt()
    }

    private fun openUpstream(): HttpURLConnection? {
        var cur = upstreamUrl
        for (hop in 0 until MAX_REDIRECTS) {
            if (stopped) return null
            val conn = (URL(cur).openConnection() as HttpURLConnection).apply {
                instanceFollowRedirects = false
                connectTimeout = 7000
                readTimeout = 10000
                setRequestProperty("User-Agent", USER_AGENT)
                setRequestProperty("Icy-MetaData", "1")
            }
            val code = conn.responseCode
            if (code in 300..399) {
                val loc = conn.getHeaderField("Location")?.trim()
                conn.disconnect()
                if (!loc.isNullOrEmpty()) {
                    cur = URI(cur).resolve(loc).toString()
                    continue
                }
            }
            if (code !in 200..299) {
                conn.disconnect()
                throw IllegalStateException("HTTP $code")
            }
            return conn
        }
        throw IllegalStateException("Too many redirects")
    }

    private fun runLoop() {
        var wakeLock: PowerManager.WakeLock? = null
        var codec: MediaCodec? = null
        var track: AudioTrack? = null
        var preparedSignaled = false

        try {
            val pm = context.getSystemService(PowerManager::class.java)
            wakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "openstation:radio_aac").apply {
                setReferenceCounted(false)
                acquire(4 * 3600 * 1000L)
            }

            val conn = openUpstream() ?: return
            connRef = conn
            val metaInt = conn.getHeaderFieldInt("icy-metaint", 0)
            val input = BufferedInputStream(conn.inputStream, 16384)

            var bytesLeft = if (metaInt > 0) metaInt else Int.MAX_VALUE
            var lastMeta = ""
            val adtsBuf = ByteArray(65536)
            var adtsLen = 0
            val readChunk = ByteArray(4096)
            var syncedOnce = false
            val bufInfo = MediaCodec.BufferInfo()
            var outSr = 44100
            var outCh = 2

            fun ensureAudioTrack(sr: Int, ch: Int): AudioTrack {
                val cur = track
                if (cur != null && outSr == sr && outCh == ch) return cur
                try {
                    cur?.stop()
                    cur?.release()
                } catch (_: Throwable) {}
                outSr = sr
                outCh = ch.coerceIn(1, 2)
                val mask = if (outCh == 1) AudioFormat.CHANNEL_OUT_MONO else AudioFormat.CHANNEL_OUT_STEREO
                val minBuf = AudioTrack.getMinBufferSize(outSr, mask, AudioFormat.ENCODING_PCM_16BIT).coerceAtLeast(4096)
                val targetBuf = max(minBuf * 4, (outSr * outCh * 2) / 4)
                val attrs = AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_MEDIA)
                    .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                    .build()
                val fmt = AudioFormat.Builder()
                    .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                    .setSampleRate(outSr)
                    .setChannelMask(mask)
                    .build()
                val created = AudioTrack.Builder()
                    .setAudioAttributes(attrs)
                    .setAudioFormat(fmt)
                    .setTransferMode(AudioTrack.MODE_STREAM)
                    .setBufferSizeInBytes(targetBuf)
                    .build()
                created.setVolume(currentVolume)
                created.play()
                track = created
                audioTrackRef = created
                if (!preparedSignaled) {
                    preparedSignaled = true
                    onPrepared()
                }
                return created
            }

            fun drainCodecOutput(mc: MediaCodec) {
                while (!stopped) {
                    val outIdx = mc.dequeueOutputBuffer(bufInfo, 0L)
                    when {
                        outIdx == MediaCodec.INFO_TRY_AGAIN_LATER -> return
                        outIdx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> {
                            val fmt = mc.outputFormat
                            val sr = if (fmt.containsKey(MediaFormat.KEY_SAMPLE_RATE)) fmt.getInteger(MediaFormat.KEY_SAMPLE_RATE) else outSr
                            val ch = if (fmt.containsKey(MediaFormat.KEY_CHANNEL_COUNT)) fmt.getInteger(MediaFormat.KEY_CHANNEL_COUNT) else outCh
                            ensureAudioTrack(sr, ch)
                        }
                        outIdx >= 0 -> {
                            val outBuf = mc.getOutputBuffer(outIdx)
                            if (outBuf != null && bufInfo.size > 0) {
                                outBuf.position(bufInfo.offset)
                                outBuf.limit(bufInfo.offset + bufInfo.size)
                                val at = ensureAudioTrack(outSr, outCh)
                                val pcm = ByteArray(bufInfo.size)
                                outBuf.get(pcm)
                                var written = 0
                                while (written < pcm.size && !stopped) {
                                    val w = at.write(pcm, written, pcm.size - written)
                                    if (w <= 0) break
                                    written += w
                                }
                            }
                            mc.releaseOutputBuffer(outIdx, false)
                        }
                    }
                }
            }

            while (!stopped) {
                val maxRead = minOf(readChunk.size, if (metaInt > 0) bytesLeft else readChunk.size, adtsBuf.size - adtsLen)
                if (maxRead <= 0) {
                    // Compact or drop stale unsynced bytes safely
                    adtsLen = 0
                    continue
                }
                val r = input.read(readChunk, 0, maxRead)
                if (r < 0) break
                System.arraycopy(readChunk, 0, adtsBuf, adtsLen, r)
                adtsLen += r

                if (metaInt > 0) {
                    bytesLeft -= r
                    if (bytesLeft == 0) {
                        val lenByte = input.read()
                        if (lenByte < 0) break
                        val metaLen = (lenByte and 0xFF) * 16
                        if (metaLen > 0) {
                            val metaBuf = ByteArray(metaLen)
                            var got = 0
                            while (got < metaLen && !stopped) {
                                val mr = input.read(metaBuf, got, metaLen - got)
                                if (mr < 0) throw EOFException("ICY EOF")
                                got += mr
                            }
                            val decoded = RadioStreamProxy.decodeIcyText(metaBuf, metaLen)
                            val stTitle = RadioStreamProxy.parseIcyStreamTitle(decoded)
                            if (stTitle.isNotEmpty() && stTitle != lastMeta) {
                                lastMeta = stTitle
                                val (artist, title) = RadioStreamProxy.splitArtistAndTitle(stTitle, stationName)
                                onMetadata(artist, title)
                            }
                        }
                        bytesLeft = metaInt
                    }
                }

                // Consume all complete ADTS frames in adtsBuf[0..adtsLen)
                var pos = 0
                while (!stopped && adtsLen - pos >= 7) {
                    val hdr = parseAdtsHeader(adtsBuf, pos, adtsLen - pos)
                    if (hdr == null) {
                        pos++
                        continue
                    }
                    if (!syncedOnce) {
                        // Require a second consecutive valid sync header on initial lock to avoid false sync
                        if (adtsLen - pos < hdr.frameLength + 7) break
                        if (parseAdtsHeader(adtsBuf, pos + hdr.frameLength, adtsLen - (pos + hdr.frameLength)) == null) {
                            pos++
                            continue
                        }
                        syncedOnce = true
                    }
                    if (adtsLen - pos < hdr.frameLength) break

                    if (codec == null) {
                        outSr = hdr.sampleRate
                        outCh = hdr.channelCount
                        val csd = buildAudioSpecificConfig(hdr.profileMinus1, hdr.freqIdx, hdr.channelCount)
                        val fmt = MediaFormat.createAudioFormat(MediaFormat.MIMETYPE_AUDIO_AAC, hdr.sampleRate, hdr.channelCount)
                        fmt.setByteBuffer("csd-0", ByteBuffer.wrap(csd))
                        codec = MediaCodec.createDecoderByType(MediaFormat.MIMETYPE_AUDIO_AAC).apply {
                            configure(fmt, null, null, 0)
                            start()
                        }
                    }

                    val mc = codec ?: break
                    val inIdx = mc.dequeueInputBuffer(15000L)
                    if (inIdx >= 0) {
                        val inBuf = mc.getInputBuffer(inIdx)
                        val payloadLen = hdr.frameLength - hdr.headerSize
                        if (inBuf != null && payloadLen > 0) {
                            inBuf.clear()
                            inBuf.put(adtsBuf, pos + hdr.headerSize, payloadLen)
                            mc.queueInputBuffer(inIdx, 0, payloadLen, 0L, 0)
                        } else {
                            mc.queueInputBuffer(inIdx, 0, 0, 0L, 0)
                        }
                        pos += hdr.frameLength
                        drainCodecOutput(mc)
                    } else {
                        drainCodecOutput(mc)
                        Thread.sleep(5)
                    }
                }
                if (pos > 0) {
                    val rem = adtsLen - pos
                    if (rem > 0) System.arraycopy(adtsBuf, pos, adtsBuf, 0, rem)
                    adtsLen = rem
                }
            }

            if (!stopped) onEndedOrError("Поток прервался")
        } catch (t: Throwable) {
            if (!stopped) {
                Log.w(TAG, "AAC stream failed ($upstreamUrl): ${t.message}")
                onEndedOrError(t.message ?: "Ошибка AAC-потока")
            }
        } finally {
            audioTrackRef = null
            try { connRef?.disconnect() } catch (_: Throwable) {}
            connRef = null
            try { codec?.stop() } catch (_: Throwable) {}
            try { codec?.release() } catch (_: Throwable) {}
            try { track?.stop() } catch (_: Throwable) {}
            try { track?.release() } catch (_: Throwable) {}
            try {
                if (wakeLock?.isHeld == true) wakeLock.release()
            } catch (_: Throwable) {}
        }
    }
}
