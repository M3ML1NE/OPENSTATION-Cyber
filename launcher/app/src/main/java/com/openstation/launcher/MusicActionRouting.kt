package com.openstation.launcher

import java.util.Locale

/** An explicit service must not be redirected to another player's active session. */
internal object MusicActionRouting {
    private val radioActions = setOf(
        "PLAY", "PLAY_PAUSE", "TOGGLE", "RESUME", "PLAY_ONLY", "PAUSE", "STOP",
        "MOVE_FORWARD", "NEXT", "MOVE_BACKWARD", "PREV", "PREVIOUS", "LIKE"
    )
    private val soundCloudActions = setOf(
        "PLAY", "PLAY_PAUSE", "TOGGLE", "RESUME", "PLAY_ONLY", "PAUSE", "STOP",
        "MOVE_FORWARD", "NEXT", "MOVE_BACKWARD", "PREV", "PREVIOUS", "LIKE", "DISLIKE"
    )

    fun shouldForwardToRadio(action: String, service: String, radioActiveOwner: Boolean): Boolean {
        val svc = service.trim().lowercase(Locale.ROOT)
        return radioActiveOwner && (svc.isEmpty() || svc == "radio") &&
            action.trim().uppercase(Locale.ROOT) in radioActions
    }

    fun shouldForwardToSoundCloud(action: String, service: String, scActiveOwner: Boolean): Boolean {
        val svc = service.trim().lowercase(Locale.ROOT)
        return scActiveOwner && (svc.isEmpty() || svc == "soundcloud") &&
            action.trim().uppercase(Locale.ROOT) in soundCloudActions
    }
}
