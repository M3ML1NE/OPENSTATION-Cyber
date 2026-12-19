package com.openstation.launcher

import android.content.Context
import android.media.MediaPlayer
import android.os.Handler
import android.os.Looper
import android.speech.tts.TextToSpeech
import android.speech.tts.UtteranceProgressListener
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import kotlin.concurrent.thread

/** Main-thread owner. Only a Russian voice marked offline may receive the reply. */
internal class LocalSpeech(private val context: Context) {
    private val handler = Handler(Looper.getMainLooper())
    private var engine: TextToSpeech? = null
    private var ready = false
    private var initializing = false
    private var closed = false
    private var player: MediaPlayer? = null
    private var current = 0L
    private var phrase = ""
    private var isPc = false
    private val timeout = Runnable { fallback(current) }

    fun say(id: Long, text: String, pc: Boolean) {
        if (closed || id <= 0) return
        stop()
        current = id
        phrase = text
        isPc = pc
        if (ready) return speak(id)
        val service = android.content.Intent(TextToSpeech.Engine.INTENT_ACTION_TTS_SERVICE)
        if (context.packageManager.queryIntentServices(service, 0).isEmpty()) return fallback(id)
        handler.postDelayed(timeout, 1600)
        if (initializing) return
        initializing = true
        try {
            engine = TextToSpeech(context) { status ->
                handler.post {
                    initializing = false
                    if (closed) return@post
                    val tts = engine
                    ready = try {
                        val voice = tts?.voices?.firstOrNull {
                            it.locale.language == "ru" && !it.isNetworkConnectionRequired &&
                                !it.features.orEmpty().contains(TextToSpeech.Engine.KEY_FEATURE_NOT_INSTALLED)
                        }
                        status == TextToSpeech.SUCCESS && voice != null && tts.setVoice(voice) == TextToSpeech.SUCCESS
                    } catch (_: Exception) { false }
                    if (ready) {
                        tts?.setOnUtteranceProgressListener(object : UtteranceProgressListener() {
                            override fun onStart(utteranceId: String?) {}
                            override fun onDone(utteranceId: String?) { handler.post { finish(utteranceId?.toLongOrNull() ?: 0) } }
                            override fun onError(utteranceId: String?) { handler.post { fallback(utteranceId?.toLongOrNull() ?: 0) } }
                        })
                    } else {
                        engine?.shutdown()
                        engine = null
                    }
                    if (current != 0L && player == null) {
                        if (ready) speak(current) else fallback(current)
                    }
                }
            }
        } catch (_: Exception) { initializing = false; fallback(id) }
    }

    private fun speak(id: Long) {
        handler.removeCallbacks(timeout)
        if (engine?.speak(phrase, TextToSpeech.QUEUE_FLUSH, null, id.toString()) != TextToSpeech.SUCCESS) fallback(id)
    }

    private fun fallback(id: Long) {
        if (id == 0L || id != current || player != null || closed) return
        handler.removeCallbacks(timeout)
        val clip = when {
            phrase == "Добро пожаловать домой" -> R.raw.house_arrival
            phrase == "Спокойной ночи" -> R.raw.house_night
            phrase == "Режим кино включён" -> R.raw.house_cinema
            phrase == "Дверь открыта" -> R.raw.house_door
            phrase == "Обнаружено движение" -> R.raw.house_motion
            phrase == "В комнате жарко" -> R.raw.house_hot
            phrase == "В комнате прохладно" -> R.raw.house_cold
            phrase == "Высокая влажность" -> R.raw.house_humidity
            phrase == "Высокая потребляемая мощность" -> R.raw.house_power
            phrase.startsWith("Таймер на ") -> R.raw.os_timer
            phrase.startsWith("Последний таймер") -> R.raw.os_cancel
            phrase == "Нет таймеров" -> R.raw.os_empty
            phrase == "Запомнила" || phrase == "Уже запомнила" -> R.raw.os_note
            phrase.startsWith("Не расслышала") -> R.raw.os_unknown
            phrase.startsWith("Локально доступны") || phrase.startsWith("Эта команда") -> R.raw.os_local
            phrase.startsWith("Не удалось") || phrase.contains("недоступна") ||
                phrase.startsWith("Укажите") || phrase.contains("не готово") -> R.raw.os_error
            isPc -> R.raw.os_pc
            phrase.startsWith("Громкость") || phrase.startsWith("Сигнал выключен") ||
                phrase.startsWith("Команда Zigbee") -> R.raw.os_done
            phrase.startsWith("Ищу в папке") -> return finish(id)
            else -> R.raw.os_pc
        }
        try {
            val mp = MediaPlayer.create(context, clip) ?: return finish(id)
            player = mp
            mp.setOnCompletionListener { finish(id) }
            mp.setOnErrorListener { _, _, _ -> finish(id); true }
            mp.start()
        } catch (_: Exception) { finish(id) }
    }

    private fun finish(id: Long) {
        if (id <= 0 || current != id) return
        current = 0L
        phrase = ""
        handler.removeCallbacks(timeout)
        player?.release()
        player = null
        thread(isDaemon = true, name = "LocalSpeechDone") {
            try {
                val data = "{\"cmd\":\"local_speech_done\",\"id\":$id}".toByteArray()
                DatagramSocket().use { it.send(DatagramPacket(data, data.size, InetAddress.getByName("127.0.0.1"), 8087)) }
            } catch (_: Exception) {}
        }
    }

    fun stop() {
        if (current == 0L) return
        engine?.stop()
        finish(current)
    }

    fun close() {
        closed = true
        stop()
        engine?.shutdown()
        engine = null
    }
}
