package com.openstation.launcher

import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.media.MediaPlayer
import android.os.Handler
import android.util.Log
import kotlin.concurrent.thread
import kotlin.math.PI
import kotlin.math.max
import kotlin.math.sin
import java.util.Random
import java.util.concurrent.atomic.AtomicInteger

/** Cyber UDP `radio_play` with mode/preset (d904fb2). Upstream station payloads have neither. */
internal fun isCyberAmbientPayload(hasMode: Boolean, hasPreset: Boolean, hasSleep: Boolean): Boolean =
    hasMode || hasPreset || hasSleep

/**
 * Offline sleep noises and the old preset radio list. Upstream [RadioPlayer] keeps URL stations.
 */
internal class AmbientSleep(
    private val context: Context,
    private val handler: Handler,
    private val running: () -> Boolean,
    private val toast: (title: String, text: String, color: String) -> Unit,
    private val pauseOthers: () -> Unit
) {
    private val lock = Any()
    private val gen = AtomicInteger(0)
    private var player: MediaPlayer? = null
    private var ambient: Thread? = null
    private val sleepStop = Runnable { stop(showToast = true, toastText = "Таймер сна завершён") }

    private val stations = mapOf(
        "record" to ("Radio Record" to "https://radiorecord.hostingradio.ru/rr_main96.aacp"),
        "europa_plus" to ("Европа Плюс" to "https://ep256.hostingradio.ru:8052/europaplus256.mp3"),
        "relax_fm" to ("Relax FM" to "https://pub0101.101.ru:8000/stream/air/aac/64/200"),
        "monte_carlo" to ("Monte Carlo" to "https://montecarlo.hostingradio.ru/montecarlo96.aacp"),
        "jazz" to ("Radio Jazz" to "https://nashe1.hostingradio.ru/jazz-128.mp3"),
        "lofi" to ("Record Lo-Fi" to "https://radiorecord.hostingradio.ru/lofi96.aacp")
    )

    fun stop(showToast: Boolean = false, toastText: String = "") {
        gen.incrementAndGet()
        handler.removeCallbacks(sleepStop)
        synchronized(lock) {
            ambient?.interrupt()
            ambient = null
            try { player?.stop() } catch (_: Throwable) {}
            try { player?.release() } catch (_: Throwable) {}
            player = null
        }
        if (showToast && toastText.isNotEmpty()) toast("РАДИО / СОН", toastText, "#00D4FF")
    }

    fun play(mode: String, rawPreset: String, customUrl: String, sleepMinutes: Int) {
        val preset = rawPreset.trim().lowercase().ifEmpty { if (mode == "radio") "relax_fm" else "rain" }
        stop()
        try { pauseOthers() } catch (_: Throwable) {}
        val token = gen.incrementAndGet()
        val station = stations[preset]
        val radio = mode == "radio" || customUrl.isNotBlank() || station != null
        val timer = if (sleepMinutes > 0) " · таймер $sleepMinutes мин" else ""
        if (radio) playStream(token, preset, customUrl, station, timer) else playNoise(token, preset, timer)
        if (sleepMinutes > 0) handler.postDelayed(sleepStop, sleepMinutes * 60_000L)
    }

    private fun playStream(
        token: Int,
        preset: String,
        customUrl: String,
        station: Pair<String, String>?,
        timer: String
    ) {
        val url = customUrl.trim().ifEmpty { station?.second ?: stations.getValue("relax_fm").second }
        val title = if (customUrl.isNotBlank()) "Радио" else (station?.first ?: "Радио")
        toast("ИНТЕРНЕТ-РАДИО", "$title$timer", "#00D4FF")
        synchronized(lock) {
            if (gen.get() != token) return
            val mp = MediaPlayer().apply {
                setAudioAttributes(
                    AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_MEDIA)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                        .build()
                )
                setOnPreparedListener { ready ->
                    if (gen.get() == token) {
                        try { ready.start() } catch (t: Throwable) { Log.w(TAG, "start: ${t.message}") }
                    } else {
                        try { ready.release() } catch (_: Throwable) {}
                    }
                }
                setOnErrorListener { err, what, extra ->
                    Log.w(TAG, "stream error preset=$preset what=$what extra=$extra")
                    if (gen.get() == token) toast("РАДИО", "Ошибка потока $title", "#F87171")
                    try { err.release() } catch (_: Throwable) {}
                    synchronized(lock) { if (player === err) player = null }
                    true
                }
            }
            player = mp
            try {
                mp.setDataSource(url)
                mp.prepareAsync()
            } catch (t: Throwable) {
                Log.w(TAG, "setDataSource: ${t.message}")
                try { mp.release() } catch (_: Throwable) {}
                if (player === mp) player = null
            }
        }
    }

    private fun playNoise(token: Int, preset: String, timer: String) {
        val label = when (preset) {
            "white_noise" -> "Белый шум"
            "pink_noise" -> "Розовый шум"
            "brown_noise" -> "Коричневый шум"
            "ocean" -> "Шум океана"
            else -> "Шум дождя"
        }
        toast("ЗВУКИ ДЛЯ СНА", "$label$timer", "#7C3AED")
        val t = thread(name = "AmbientSynth-$token", isDaemon = true) {
            val rate = 22050
            val minBuf = AudioTrack.getMinBufferSize(rate, AudioFormat.CHANNEL_OUT_MONO, AudioFormat.ENCODING_PCM_16BIT)
            val n = max(2048, minBuf / 2)
            val pcm = ShortArray(n)
            var track: AudioTrack? = null
            try {
                track = AudioTrack.Builder()
                    .setAudioAttributes(
                        AudioAttributes.Builder()
                            .setUsage(AudioAttributes.USAGE_MEDIA)
                            .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                            .build()
                    )
                    .setAudioFormat(
                        AudioFormat.Builder()
                            .setSampleRate(rate)
                            .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                            .setChannelMask(AudioFormat.CHANNEL_OUT_MONO)
                            .build()
                    )
                    .setBufferSizeInBytes(n * 2)
                    .setTransferMode(AudioTrack.MODE_STREAM)
                    .build()
                if (gen.get() != token) return@thread
                track.play()
                val rng = Random()
                var b0 = 0.0; var b1 = 0.0; var b2 = 0.0; var b3 = 0.0; var b4 = 0.0; var b5 = 0.0; var b6 = 0.0
                var brown = 0.0
                var dropEnv = 0.0
                var lfo = 0.0
                val lfoInc = 2.0 * PI * 0.11 / rate
                var faded = 0L
                val fadeTotal = rate * 2L
                while (running() && gen.get() == token && !Thread.currentThread().isInterrupted) {
                    for (i in 0 until n) {
                        val w = rng.nextGaussian().coerceIn(-3.5, 3.5) * 0.35
                        val raw = when (preset) {
                            "white_noise" -> { brown = 0.65 * brown + 0.35 * w; brown * 0.55 }
                            "brown_noise" -> { brown = (brown + w * 0.06) * 0.992; brown * 1.4 }
                            else -> {
                                b0 = 0.99886 * b0 + w * 0.0555179
                                b1 = 0.99332 * b1 + w * 0.0750759
                                b2 = 0.96900 * b2 + w * 0.1538520
                                b3 = 0.86650 * b3 + w * 0.3104856
                                b4 = 0.55000 * b4 + w * 0.5329522
                                b5 = -0.7616 * b5 - w * 0.0168980
                                val pink = (b0 + b1 + b2 + b3 + b4 + b5 + b6 + w * 0.5362) * 0.14
                                b6 = w * 0.115926
                                when (preset) {
                                    "rain" -> {
                                        if (rng.nextInt(900) == 0) dropEnv = 0.35 + rng.nextDouble() * 0.35
                                        val drop = dropEnv * w
                                        dropEnv *= 0.992
                                        pink * 0.72 + drop * 0.55
                                    }
                                    "ocean" -> {
                                        lfo += lfoInc
                                        if (lfo > 2.0 * PI) lfo -= 2.0 * PI
                                        pink * (0.42 + 0.58 * (0.5 + 0.5 * sin(lfo)))
                                    }
                                    else -> pink
                                }
                            }
                        }
                        val fade = if (faded < fadeTotal) (++faded).toDouble() / fadeTotal else 1.0
                        pcm[i] = (raw * fade * 11500.0).coerceIn(-32767.0, 32767.0).toInt().toShort()
                    }
                    if (gen.get() != token) break
                    track.write(pcm, 0, n)
                }
            } catch (_: InterruptedException) {
            } catch (t: Throwable) {
                Log.w(TAG, "ambient: ${t.message}")
            } finally {
                try { track?.stop() } catch (_: Throwable) {}
                try { track?.release() } catch (_: Throwable) {}
            }
        }
        synchronized(lock) {
            if (gen.get() == token) ambient = t else t.interrupt()
        }
    }

    private companion object {
        const val TAG = "AmbientSleep"
    }
}
