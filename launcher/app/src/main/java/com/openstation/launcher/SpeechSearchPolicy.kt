package com.openstation.launcher

import android.speech.SpeechRecognizer
import java.util.Locale

data class DictationStatusSnapshot(
    val session: String = "",
    val state: String = "idle",
    val text: String = "",
    val level: Float = 0f,
    val reason: String = "",
    val error: String = "",
    val modelLoading: Boolean = false,
    val modelReady: Boolean = false
)

/**
 * Pure Kotlin helpers for OpenStation Android speech recognition (`ACTION_RECOGNIZE_SPEECH`
 * and `RecognitionService`) backed by openstationd's local Sherpa ASR dictation API.
 */
object SpeechSearchPolicy {

    const val DEFAULT_PROMPT = "Говорите — OpenStation слушает"

    fun parsePromptText(rawPrompt: String?): String {
        val clean = rawPrompt?.trim().orEmpty()
        return if (clean.isNotEmpty()) clean else DEFAULT_PROMPT
    }

    /** Trims dictation punctuation that breaks search queries in TV apps like NUM or Lampa. */
    fun normalizeRecognizedQuery(raw: String): String {
        var s = raw.trim()
        while (s.isNotEmpty()) {
            val last = s[s.length - 1]
            if (last == '.' || last == ',' || last == '!' || last == '?' || last == ';') {
                s = s.substring(0, s.length - 1).trimEnd()
            } else {
                break
            }
        }
        return s.replace(Regex("\\s+"), " ")
    }

    fun buildResultsList(text: String, maxResults: Int = 5): ArrayList<String> {
        if (maxResults <= 0) return arrayListOf()
        val clean = normalizeRecognizedQuery(text)
        return if (clean.isNotEmpty()) arrayListOf(clean) else arrayListOf()
    }

    fun buildConfidenceArray(resultsCount: Int): FloatArray =
        if (resultsCount > 0) FloatArray(resultsCount) { idx -> if (idx == 0) 0.95f else 0.7f } else FloatArray(0)

    /** Maps normalized daemon dictation audio level [0..1] to Android SpeechRecognizer RMS dB [-2..10]. */
    fun levelToSpeechRmsDb(level: Float): Float =
        -2f + level.coerceIn(0f, 1f) * 12f

    fun isTerminalState(state: String): Boolean =
        state == "final" || state == "error" || state == "cancelled" || state == "unknown"

    fun isActiveListeningState(state: String): Boolean =
        state == "starting" || state == "loading" || state == "listening"

    fun mapDictationErrorToSpeechError(error: String, state: String): Int {
        val lower = error.lowercase(Locale.ROOT)
        return when {
            lower.contains("микрофон") || lower.contains("mic") -> SpeechRecognizer.ERROR_AUDIO
            lower.contains("не отвечает") || lower.contains("недоступ") || lower.contains("связ") || lower.contains("http") ->
                SpeechRecognizer.ERROR_NETWORK
            lower.contains("модель") -> SpeechRecognizer.ERROR_RECOGNIZER_BUSY
            state == "cancelled" -> SpeechRecognizer.ERROR_CLIENT
            else -> SpeechRecognizer.ERROR_NO_MATCH
        }
    }
}
