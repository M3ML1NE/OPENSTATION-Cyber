package com.openstation.launcher

import android.content.Intent
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.speech.RecognitionService
import android.speech.RecognizerIntent
import android.speech.SpeechRecognizer
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledExecutorService
import java.util.concurrent.ScheduledFuture
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Android TV system RecognitionService bridging standard `SpeechRecognizer` clients
 * (Leanback SearchBar, NUM, browsers, third-party apps) to openstationd's local far-field ASR.
 */
class OpenStationRecognitionService : RecognitionService() {

    private val mainHandler = Handler(Looper.getMainLooper())
    private val io: ScheduledExecutorService = Executors.newSingleThreadScheduledExecutor()

    @Volatile private var currentSessionId = ""
    @Volatile private var currentCallback: Callback? = null
    private var pollFuture: ScheduledFuture<*>? = null
    private val speechStarted = AtomicBoolean(false)
    private val resultDelivered = AtomicBoolean(false)
    private var lastPartialText = ""

    override fun onStartListening(recognizerIntent: Intent, listener: Callback) {
        stopCurrentSession(cancelDaemon = true)

        val sessionId = "sr_${System.currentTimeMillis()}"
        currentSessionId = sessionId
        currentCallback = listener
        speechStarted.set(false)
        resultDelivered.set(false)
        lastPartialText = ""
        val wantPartial = recognizerIntent.getBooleanExtra(RecognizerIntent.EXTRA_PARTIAL_RESULTS, true)
        val maxResults = recognizerIntent.getIntExtra(RecognizerIntent.EXTRA_MAX_RESULTS, 5)

        io.execute {
            val startRes = DictationHttpClient.start(sessionId)
            if (currentSessionId != sessionId) return@execute
            if (!startRes.ok) {
                deliverError(
                    listener,
                    SpeechSearchPolicy.mapDictationErrorToSpeechError(startRes.error, "error")
                )
                return@execute
            }
            mainHandler.post {
                if (currentSessionId == sessionId && !resultDelivered.get()) {
                    try { listener.readyForSpeech(Bundle()) } catch (_: Throwable) {}
                }
            }
            pollFuture = io.scheduleWithFixedDelay({
                pollTick(sessionId, listener, wantPartial, maxResults)
            }, 60L, 80L, TimeUnit.MILLISECONDS)
        }
    }

    override fun onStopListening(listener: Callback) {
        val sessionId = currentSessionId
        if (sessionId.isBlank() || currentCallback !== listener || resultDelivered.get()) return
        io.execute {
            val stopRes = DictationHttpClient.stop(sessionId)
            if (currentSessionId != sessionId || resultDelivered.get()) return@execute
            if (stopRes.ok) {
                deliverFinal(listener, stopRes.text, maxResults = 5)
            } else {
                deliverError(listener, SpeechRecognizer.ERROR_NO_MATCH)
            }
        }
    }

    override fun onCancel(listener: Callback) {
        if (currentCallback === listener) {
            stopCurrentSession(cancelDaemon = true)
        }
    }

    override fun onDestroy() {
        stopCurrentSession(cancelDaemon = true)
        io.shutdownNow()
        super.onDestroy()
    }

    private fun pollTick(
        sessionId: String,
        listener: Callback,
        wantPartial: Boolean,
        maxResults: Int
    ) {
        if (currentSessionId != sessionId || resultDelivered.get()) return
        val snap = DictationHttpClient.status(sessionId) ?: return
        if (currentSessionId != sessionId || resultDelivered.get()) return

        if (snap.state == "listening") {
            if (speechStarted.compareAndSet(false, true)) {
                mainHandler.post {
                    if (currentSessionId == sessionId && !resultDelivered.get()) {
                        try { listener.beginningOfSpeech() } catch (_: Throwable) {}
                    }
                }
            }
            val rmsDb = SpeechSearchPolicy.levelToSpeechRmsDb(snap.level)
            val cleanPartial = SpeechSearchPolicy.normalizeRecognizedQuery(snap.text)
            mainHandler.post {
                if (currentSessionId == sessionId && !resultDelivered.get()) {
                    try { listener.rmsChanged(rmsDb) } catch (_: Throwable) {}
                    if (wantPartial && cleanPartial.isNotEmpty() && cleanPartial != lastPartialText) {
                        lastPartialText = cleanPartial
                        val bundle = Bundle().apply {
                            putStringArrayList(SpeechRecognizer.RESULTS_RECOGNITION, arrayListOf(cleanPartial))
                        }
                        try { listener.partialResults(bundle) } catch (_: Throwable) {}
                    }
                }
            }
            return
        }

        when (snap.state) {
            "final" -> deliverFinal(listener, snap.text, maxResults)
            "error" -> deliverError(
                listener,
                SpeechSearchPolicy.mapDictationErrorToSpeechError(snap.error, snap.state)
            )
            "cancelled", "idle" -> {
                resultDelivered.set(true)
                stopCurrentSession(cancelDaemon = false)
            }
        }
    }

    private fun deliverFinal(listener: Callback, rawText: String, maxResults: Int) {
        if (!resultDelivered.compareAndSet(false, true)) return
        stopCurrentSession(cancelDaemon = false)
        val results = SpeechSearchPolicy.buildResultsList(rawText, maxResults)
        mainHandler.post {
            try {
                if (speechStarted.get()) listener.endOfSpeech()
                if (results.isEmpty()) {
                    listener.error(SpeechRecognizer.ERROR_NO_MATCH)
                } else {
                    val bundle = Bundle().apply {
                        putStringArrayList(SpeechRecognizer.RESULTS_RECOGNITION, results)
                        putFloatArray(
                            SpeechRecognizer.CONFIDENCE_SCORES,
                            SpeechSearchPolicy.buildConfidenceArray(results.size)
                        )
                    }
                    listener.results(bundle)
                }
            } catch (_: Throwable) {}
        }
    }

    private fun deliverError(listener: Callback, code: Int) {
        if (!resultDelivered.compareAndSet(false, true)) return
        stopCurrentSession(cancelDaemon = false)
        mainHandler.post {
            try { listener.error(code) } catch (_: Throwable) {}
        }
    }

    private fun stopCurrentSession(cancelDaemon: Boolean) {
        pollFuture?.cancel(false)
        pollFuture = null
        val sid = currentSessionId
        currentSessionId = ""
        currentCallback = null
        if (cancelDaemon && sid.isNotBlank()) {
            io.execute { DictationHttpClient.cancel(sid) }
        }
    }
}
