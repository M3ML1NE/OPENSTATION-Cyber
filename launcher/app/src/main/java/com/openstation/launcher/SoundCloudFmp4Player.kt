package com.openstation.launcher

import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.media.MediaCodec
import android.media.MediaDataSource
import android.media.MediaExtractor
import android.media.MediaFormat
import android.os.PowerManager
import android.os.SystemClock
import android.util.Log
import java.nio.ByteBuffer

/**
 * One playback run, including a seek into an HLS segment. The vendor MediaPlayer cannot
 * open EXT-X-MAP, and its HTTP cache can crash on streaming MP4 with no Content-Length.
 * Keep HTTP in the proxy, expose only one bounded fragment at a time to the extractor
 * and keep the same decoder and audio output across fragment boundaries.
 */
internal class SoundCloudFmp4Player(
    private val context: Context?,
    durationsSec: List<Double>,
    private val segment: (Int) -> ByteArray?,
    private val onPrepared: () -> Unit,
    private val onCompletion: () -> Unit,
    private val onError: (String) -> Unit
) {
    private val timeline = SoundCloudTimeline(durationsSec)
    val durationMs get() = timeline.durationMs
    private val outputLock = Any()
    private var output: AudioTrack? = null
    private var gain = 1f
    private var outputRate = 0
    private var frameBytes = 0
    private var startMs = 0L
    private var writtenFrames = 0L
    private val info = MediaCodec.BufferInfo()
    private var codec: MediaCodec? = null
    private var worker: Thread? = null
    @Volatile private var stopped = false
    @Volatile private var lastPositionMs = 0L

    val positionMs: Long get() = synchronized(outputLock) {
        output?.let { lastPositionMs = minOf(durationMs, startMs + playedFrames(it) * 1000 / outputRate) }
        lastPositionMs
    }

    private fun playedFrames(track: AudioTrack) = track.playbackHeadPosition.toLong() and 0xffffffffL

    fun start(startMs: Long = 0L) {
        check(worker == null && !stopped)
        this.startMs = startMs.coerceIn(0, durationMs)
        lastPositionMs = this.startMs
        worker = Thread({ run() }, "SoundCloud-fMP4").also { it.isDaemon = true; it.start() }
    }

    fun setVolume(gain: Float) = synchronized(outputLock) {
        this.gain = gain.coerceIn(0f, 1f)
        output?.setVolume(this.gain)
        Unit
    }

    fun stop() {
        stopped = true
        synchronized(outputLock) {
            output?.let { runCatching { it.pause(); it.flush() } }
        }
        // Never join here. The caller may hold the player's state lock during a seek.
        worker?.interrupt()
    }

    private fun run() {
        var wake: PowerManager.WakeLock? = null
        var failure: Exception? = null
        try {
            wake = context?.getSystemService(PowerManager::class.java)
                ?.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "openstation:soundcloud")
            wake?.acquire((durationMs - startMs + 120_000L).coerceIn(120_000L, 24 * 3600_000L))
            val init = checkNotNull(segment(-1)) { "Init segment unavailable" }
            for (index in timeline.segmentAt(startMs) until timeline.count) {
                if (stopped) return
                val media = checkNotNull(segment(index)) { "Segment $index unavailable" }
                if (stopped) return
                decodeFragment(SoundCloudFragment(init, media), timeline.startUs(index))
            }
            if (stopped) return
            val decoder = checkNotNull(codec)
            val index = inputIndex(decoder)
            decoder.queueInputBuffer(index, 0, 0, timeline.startUs(timeline.count), MediaCodec.BUFFER_FLAG_END_OF_STREAM)
            val deadline = SystemClock.elapsedRealtime() + 5000
            while (!stopped && !drain(decoder, 10_000)) {
                check(SystemClock.elapsedRealtime() < deadline) { "AAC decoder did not finish" }
            }
            if (stopped) return
            if (writtenFrames > 0) {
                val track = checkNotNull(output)
                val until = SystemClock.elapsedRealtime() + 3000
                while (!stopped && playedFrames(track) < writtenFrames && SystemClock.elapsedRealtime() < until) {
                    Thread.sleep(10)
                }
            } else {
                check(startMs == durationMs) { "No AAC output" }
            }
            lastPositionMs = durationMs
        } catch (e: Exception) {
            failure = e
        } finally {
            synchronized(outputLock) {
                output?.let { runCatching { it.pause(); it.flush() }; runCatching { it.release() } }
                output = null
            }
            runCatching { codec?.stop() }
            runCatching { codec?.release() }
            codec = null
            runCatching { if (wake?.isHeld == true) wake.release() }
        }
        if (stopped) return
        if (failure == null) {
            onCompletion()
        } else {
            Log.w("SoundCloudPlayer", "fMP4 decoder failed", failure)
            onError("Не удалось воспроизвести фрагмент SoundCloud.")
        }
    }

    private fun decodeFragment(bytes: SoundCloudFragment, baseUs: Long) {
        val source = object : MediaDataSource() {
            override fun getSize() = bytes.size
            override fun readAt(position: Long, buffer: ByteArray, offset: Int, size: Int) =
                bytes.readAt(position, buffer, offset, size)
            override fun close() = Unit
        }
        val extractor = MediaExtractor()
        try {
            extractor.setDataSource(source)
            val track = (0 until extractor.trackCount).firstOrNull {
                extractor.getTrackFormat(it).getString(MediaFormat.KEY_MIME) == MediaFormat.MIMETYPE_AUDIO_AAC
            } ?: error("No AAC track")
            extractor.selectTrack(track)
            val format = extractor.getTrackFormat(track)
            val decoder = codec ?: MediaCodec.createDecoderByType(MediaFormat.MIMETYPE_AUDIO_AAC).also {
                // Android 9's MPEG4Extractor misreads gapless edit lists in SoundCloud's
                // iso5 init.mp4 and reports encoder-padding equal to the whole segment,
                // causing OMX.google.aac.decoder to trim every output buffer to 0 bytes.
                format.setInteger(MediaFormat.KEY_ENCODER_DELAY, 0)
                format.setInteger(MediaFormat.KEY_ENCODER_PADDING, 0)
                codec = it
                it.configure(format, null, null, 0)
                it.start()
            }
            // Some Android versions restart the timestamp at zero for each new extractor,
            // others honour tfdt. Keep the stream monotonic in both cases.
            val first = extractor.sampleTime
            check(first >= 0) { "No samples at $baseUs" }
            var queuedAny = false
            while (!stopped) {
                // Android 9 may return true from advance() once past the last sample,
                // after which sampleTime/sampleSize/readSampleData report -1.
                val sampleTime = extractor.sampleTime
                val sampleSize = extractor.sampleSize
                if (sampleTime < 0L || sampleSize < 0L) break
                if (sampleSize == 0L) {
                    if (!extractor.advance()) break
                    continue
                }
                val index = inputIndex(decoder)
                val input = checkNotNull(decoder.getInputBuffer(index))
                input.clear()
                val size = extractor.readSampleData(input, 0)
                if (size <= 0) {
                    decoder.queueInputBuffer(index, 0, 0, baseUs, 0)
                    break
                }
                check(size <= input.capacity()) { "Invalid AAC sample ($size > ${input.capacity()})" }
                val time = baseUs + (sampleTime - first).coerceAtLeast(0)
                decoder.queueInputBuffer(index, 0, size, time, 0)
                queuedAny = true
                drain(decoder, 0)
                if (!extractor.advance()) break
            }
            check(queuedAny) { "No AAC samples queued at $baseUs" }
        } finally {
            extractor.release()
            source.close()
        }
    }

    private fun inputIndex(decoder: MediaCodec): Int {
        val until = SystemClock.elapsedRealtime() + 5000
        while (!stopped) {
            val index = decoder.dequeueInputBuffer(10_000)
            if (index >= 0) return index
            drain(decoder, 0)
            check(SystemClock.elapsedRealtime() < until) { "AAC input stalled" }
        }
        throw InterruptedException()
    }

    private fun drain(decoder: MediaCodec, timeoutUs: Long): Boolean {
        var wait = timeoutUs
        while (!stopped) {
            val index = decoder.dequeueOutputBuffer(info, wait)
            wait = 0
            if (index == MediaCodec.INFO_TRY_AGAIN_LATER) return false
            if (index < 0) continue
            try {
                if (info.size > 0 && info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG == 0) {
                    val pcm = checkNotNull(decoder.getOutputBuffer(index))
                    val track = output ?: createOutput(decoder.outputFormat)
                    // Decode from the containing fragment, but omit PCM before the seek point.
                    val skip = ((startMs * 1000 - info.presentationTimeUs).coerceAtLeast(0) * outputRate / 1_000_000L)
                        .coerceAtMost((info.size / frameBytes).toLong()).toInt() * frameBytes
                    pcm.limit(info.offset + info.size)
                    pcm.position(info.offset + skip)
                    writePcm(track, pcm)
                }
                if (info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0) return true
            } finally {
                decoder.releaseOutputBuffer(index, false)
            }
        }
        return false
    }

    private fun createOutput(format: MediaFormat): AudioTrack {
        val rate = format.getInteger(MediaFormat.KEY_SAMPLE_RATE)
        val channels = format.getInteger(MediaFormat.KEY_CHANNEL_COUNT)
        check(rate in 8000..192000 && channels in 1..2)
        check(!format.containsKey(MediaFormat.KEY_PCM_ENCODING) ||
            format.getInteger(MediaFormat.KEY_PCM_ENCODING) == AudioFormat.ENCODING_PCM_16BIT)
        val mask = if (channels == 1) AudioFormat.CHANNEL_OUT_MONO else AudioFormat.CHANNEL_OUT_STEREO
        val minimum = AudioTrack.getMinBufferSize(rate, mask, AudioFormat.ENCODING_PCM_16BIT)
        check(minimum > 0)
        val attrs = AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA)
            .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build()
        val audio = AudioFormat.Builder().setEncoding(AudioFormat.ENCODING_PCM_16BIT)
            .setSampleRate(rate).setChannelMask(mask).build()
        synchronized(outputLock) {
            if (stopped) throw InterruptedException()
            outputRate = rate
            frameBytes = channels * 2
            val track = AudioTrack.Builder().setAudioAttributes(attrs).setAudioFormat(audio)
                .setTransferMode(AudioTrack.MODE_STREAM)
                .setBufferSizeInBytes(maxOf(minimum, rate * frameBytes / 4)).build()
            output = track
            track.setVolume(gain)
            track.play()
            return track
        }
    }

    private fun writePcm(track: AudioTrack, buffer: ByteBuffer) {
        var until = SystemClock.elapsedRealtime() + 5000
        while (!stopped && buffer.hasRemaining()) {
            val result = track.write(buffer, buffer.remaining(), AudioTrack.WRITE_NON_BLOCKING)
            check(result >= 0) { "AudioTrack write $result" }
            if (result == 0) {
                check(SystemClock.elapsedRealtime() < until) { "AudioTrack stalled" }
                Thread.sleep(6)
                continue
            }
            until = SystemClock.elapsedRealtime() + 5000
            val first = writtenFrames == 0L
            writtenFrames += result / frameBytes
            if (first && !stopped) onPrepared()
        }
    }
}
