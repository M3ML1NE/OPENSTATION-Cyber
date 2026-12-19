package com.openstation.mobile

import org.json.JSONObject

/**
 * Music state reported by the station daemon in /api/status and in the
 * telemetry messages of /ws. Field names mirror daemon/src/system/station_helpers.cpp.
 */
data class StationMusic(
    val playing: Boolean = false,
    val paused: Boolean = false,
    val buffering: Boolean = false,
    val title: String = "",
    val artist: String = "",
    val album: String = "",
    val coverUrl: String = "",
    val durationMs: Long = 0L,
    val positionMs: Long = 0L,
    val liked: Boolean = false,
    val trackId: String = "",
    val updatedMs: Long = 0L,
) {
    /** True while the station has an active player session (playing or paused). */
    val isActive: Boolean get() = playing || paused || buffering

    val displayTitle: String
        get() = title.ifBlank { artist.ifBlank { "Яндекс Музыка" } }

    val displayArtist: String
        get() = artist.ifBlank { album }

    companion object {
        fun fromJson(json: JSONObject?): StationMusic? {
            if (json == null) return null
            return StationMusic(
                playing = json.optBoolean("playing", false),
                paused = json.optBoolean("paused", false),
                buffering = json.optBoolean("buffering", false),
                title = json.optString("title", ""),
                artist = json.optString("artist", ""),
                album = json.optString("album", ""),
                coverUrl = json.optString("coverUrl", ""),
                durationMs = json.optLong("durationMs", 0L).coerceAtLeast(0L),
                positionMs = json.optLong("positionMs", 0L).coerceAtLeast(0L),
                liked = json.optBoolean("liked", false),
                trackId = json.optString("trackId", ""),
                updatedMs = json.optLong("updatedMs", 0L),
            )
        }
    }
}

/** Assistant state from /api/status and assistant_event messages. */
data class StationAssistant(
    val state: String = "idle",
    val active: Boolean = false,
) {
    val isBusy: Boolean
        get() = active || state == "connecting" || state == "listening" ||
            state == "thinking" || state == "speaking"

    companion object {
        fun fromJson(json: JSONObject?): StationAssistant? {
            if (json == null) return null
            return StationAssistant(
                state = json.optString("state", "idle"),
                active = json.optBoolean("active", false),
            )
        }
    }
}

/** Formats a duration for the notification / player strip. */
fun formatMediaTime(ms: Long): String {
    val totalSeconds = (ms.coerceAtLeast(0L) / 1000L)
    val minutes = totalSeconds / 60L
    val seconds = totalSeconds % 60L
    return "%d:%02d".format(minutes, seconds)
}
