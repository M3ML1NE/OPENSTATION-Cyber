package com.openstation.launcher

import android.speech.SpeechRecognizer
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class SpeechSearchPolicyTest {
    @Test fun normalizesTrailingPunctuationAndSpacing() {
        assertEquals("Интерстеллар", SpeechSearchPolicy.normalizeRecognizedQuery("  Интерстеллар.  "))
        assertEquals("Во все тяжкие", SpeechSearchPolicy.normalizeRecognizedQuery("Во   все   тяжкие?! "))
        assertEquals("", SpeechSearchPolicy.normalizeRecognizedQuery("   ...  "))
    }

    @Test fun buildsResultsAndConfidencesCleanly() {
        val list = SpeechSearchPolicy.buildResultsList("Матрица.", maxResults = 5)
        assertEquals(listOf("Матрица"), list)
        assertArrayEquals(floatArrayOf(0.95f), SpeechSearchPolicy.buildConfidenceArray(list.size), 0.001f)
        assertTrue(SpeechSearchPolicy.buildResultsList("  ").isEmpty())
    }

    @Test fun mapsPromptAndAudioLevelsSafely() {
        assertEquals(SpeechSearchPolicy.DEFAULT_PROMPT, SpeechSearchPolicy.parsePromptText("  "))
        assertEquals("Поиск фильма", SpeechSearchPolicy.parsePromptText("  Поиск фильма "))
        assertEquals(-2f, SpeechSearchPolicy.levelToSpeechRmsDb(-0.5f), 0.001f)
        assertEquals(10f, SpeechSearchPolicy.levelToSpeechRmsDb(2.0f), 0.001f)
    }

    @Test fun classifiesStatesAndErrors() {
        assertTrue(SpeechSearchPolicy.isActiveListeningState("listening"))
        assertTrue(SpeechSearchPolicy.isActiveListeningState("loading"))
        assertFalse(SpeechSearchPolicy.isTerminalState("listening"))
        assertTrue(SpeechSearchPolicy.isTerminalState("final"))

        assertEquals(
            SpeechRecognizer.ERROR_AUDIO,
            SpeechSearchPolicy.mapDictationErrorToSpeechError("Микрофон выключен", "error")
        )
        assertEquals(
            SpeechRecognizer.ERROR_NETWORK,
            SpeechSearchPolicy.mapDictationErrorToSpeechError("Служба OpenStation не отвечает", "error")
        )
        assertEquals(
            SpeechRecognizer.ERROR_NO_MATCH,
            SpeechSearchPolicy.mapDictationErrorToSpeechError("", "final")
        )
    }
}
