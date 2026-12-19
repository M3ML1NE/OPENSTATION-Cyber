package com.openstation.mobile

import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class StationMediaTest {

    @Test
    fun parsesFullMusicState() {
        val json = JSONObject(
            """
            {
              "playing": true,
              "paused": false,
              "buffering": false,
              "title": "I Gotta Let U Go",
              "artist": "Dominica, Brandon",
              "album": "Brand New",
              "coverUrl": "https://example.invalid/cover.jpg",
              "durationMs": 156000,
              "positionMs": 10000,
              "liked": true,
              "trackId": "12345",
              "updatedMs": 999
            }
            """.trimIndent()
        )

        val music = StationMusic.fromJson(json)!!
        assertTrue(music.playing)
        assertTrue(music.isActive)
        assertEquals("I Gotta Let U Go", music.displayTitle)
        assertEquals("Dominica, Brandon", music.displayArtist)
        assertEquals(156000L, music.durationMs)
        assertEquals(10000L, music.positionMs)
        assertTrue(music.liked)
        assertEquals("12345", music.trackId)
    }

    @Test
    fun missingMusicFieldsFallBackToIdle() {
        val music = StationMusic.fromJson(JSONObject("{}"))!!
        assertFalse(music.playing)
        assertFalse(music.paused)
        assertFalse(music.isActive)
        assertEquals("Яндекс Музыка", music.displayTitle)
        assertEquals(0L, music.durationMs)
    }

    @Test
    fun nullMusicIsRejected() {
        assertNull(StationMusic.fromJson(null))
    }

    @Test
    fun pausedStationIsStillActive() {
        val music = StationMusic.fromJson(JSONObject("{\"paused\":true}"))!!
        assertTrue(music.isActive)
    }

    @Test
    fun assistantBusyStates() {
        assertTrue(StationAssistant("listening", false).isBusy)
        assertTrue(StationAssistant("thinking", false).isBusy)
        assertTrue(StationAssistant("speaking", false).isBusy)
        assertTrue(StationAssistant("idle", true).isBusy)
        assertFalse(StationAssistant("idle", false).isBusy)
        assertFalse(StationAssistant("error", false).isBusy)
    }

    @Test
    fun formatsMediaTime() {
        assertEquals("0:00", formatMediaTime(0))
        assertEquals("0:10", formatMediaTime(10_000))
        assertEquals("2:36", formatMediaTime(156_000))
        assertEquals("61:01", formatMediaTime(3_661_000))
        assertEquals("0:00", formatMediaTime(-500))
    }
}
