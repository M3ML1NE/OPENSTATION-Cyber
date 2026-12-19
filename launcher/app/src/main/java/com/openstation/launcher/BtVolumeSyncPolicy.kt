package com.openstation.launcher

import kotlin.math.roundToInt

/**
 * Bidirectional Bluetooth AVRCP Absolute Volume (0..127) <-> Station stream volume
 * conversion and Phone <-> Station echo suppression policy.
 *
 * Verified against YAOSX Android 9 Bluetooth.apk (AvrcpControllerStateMachine):
 * - Incoming phone volume changes arrive via [ACTION_AVRCP_VOLUME_EVENT] with int extra
 *   [EXTRA_AVRCP_VOLUME] in 0..127 (Bluetooth.apk does not call AudioManager.setStreamVolume).
 * - Outgoing station->phone notifications watch VOLUME_CHANGED_ACTION for STREAM_SYSTEM (1)
 *   and compute `(getStreamVolume(STREAM_SYSTEM) * 127) / getStreamMaxVolume(STREAM_SYSTEM)`.
 */
object BtVolumeSyncPolicy {
    const val ACTION_AVRCP_VOLUME_EVENT = "android.bluetooth.avrcp-controller.profile.action.VOLUME_EVENT"
    const val EXTRA_AVRCP_VOLUME = "android.bluetooth.avrcp-controller.profile.extra.VOLUME"
    const val AVRCP_MAX_VOLUME = 127
    const val ECHO_SUPPRESS_WINDOW_MS = 1200L

    // A stream callback only acknowledges our command if the actual level matches.
    // A different index, including a manual mute, belongs to the new input.
    fun acknowledgesChange(index: Int, muted: Boolean, target: Int, ageMs: Long): Boolean =
        target >= 0 && ageMs in 0L until 900L && (if (muted) 0 else index) == target

    // A ramp runs for about 900 ms. Ignore its queued UDP packets while a
    // manual change is travelling back to the daemon, including the 25 ms delay.
    fun ignoreRampStep(rampStep: Boolean, lastManualMs: Long, nowMs: Long): Boolean =
        rampStep && lastManualMs >= 0L && nowMs - lastManualMs in 0L until 1500L

    data class IncomingDecision(
        val streamIndex: Int,
        val percent: Int
    )

    fun percentToStreamIndex(percent: Int, maxVol: Int): Int {
        val m = maxVol.coerceAtLeast(1)
        val p = percent.coerceIn(0, 100)
        return if (p == 0) 0 else ((p / 100.0) * m).roundToInt().coerceIn(1, m)
    }

    fun streamIndexToPercent(index: Int, maxVol: Int, muted: Boolean = false): Int {
        if (muted || index <= 0) return 0
        val m = maxVol.coerceAtLeast(1)
        val clamped = index.coerceIn(0, m)
        return ((clamped * 100.0) / m).roundToInt().coerceIn(1, 100)
    }

    /**
     * Exact integer floor scaling used by AvrcpControllerStateMachine.getVolumePercentage().
     */
    fun expectedAvrcpFromStream(index: Int, maxVol: Int, muted: Boolean = false): Int {
        if (muted || index <= 0) return 0
        val m = maxVol.coerceAtLeast(1)
        val clamped = index.coerceIn(0, m)
        return ((clamped * AVRCP_MAX_VOLUME) / m).coerceIn(0, AVRCP_MAX_VOLUME)
    }

    fun scaleStreamIndex(srcIndex: Int, srcMax: Int, dstMax: Int): Int {
        val sm = srcMax.coerceAtLeast(1)
        val dm = dstMax.coerceAtLeast(1)
        val clamped = srcIndex.coerceIn(0, sm)
        if (sm == dm) return clamped
        val scaled = ((clamped * dm.toDouble()) / sm).roundToInt()
        // Reserve both endpoints for actual mute and full scale. Otherwise the
        // phone's next mute at e.g. MUSIC=5/100, SYSTEM=0/7 looks like an echo.
        return if (dm > 1 && clamped in 1 until sm) scaled.coerceIn(1, dm - 1) else scaled
    }

    /**
     * The AVRCP byte Bluetooth.apk actually exports to the phone for a given STREAM_MUSIC index.
     * The station mirrors MUSIC into STREAM_SYSTEM (see StationAudioService.ensureSystemStreamMatchesMusic)
     * and Bluetooth.apk reports floor(systemIdx * 127 / systemMax), so the MUSIC index has to be
     * rescaled onto the SYSTEM range first; otherwise echoes are missed whenever the two maxima differ.
     */
    fun exportedAvrcpForMusicIndex(musicIdx: Int, musicMax: Int, systemMax: Int, muted: Boolean = false): Int {
        if (muted || musicIdx <= 0) return 0
        val sysMax = systemMax.coerceAtLeast(1)
        val sysIdx = scaleStreamIndex(musicIdx, musicMax, sysMax)
        return expectedAvrcpFromStream(sysIdx, sysMax, muted = false)
    }

    /**
     * Maps an incoming AVRCP volume byte (0..127) from the connected phone to a target Station
     * STREAM_MUSIC index & percent, or returns null if the event is invalid or an echo of a recent
     * Station-initiated volume change.
     */
    fun resolveIncomingAvrcpVolume(
        rawVol: Int,
        currentIdx: Int,
        maxVol: Int,
        muted: Boolean,
        nowMs: Long,
        lastStationChangeMs: Long,
        lastStationIdx: Int,
        systemMax: Int = maxVol
    ): IncomingDecision? {
        if (rawVol !in 0..AVRCP_MAX_VOLUME) return null
        val m = maxVol.coerceAtLeast(1)
        val cur = currentIdx.coerceIn(0, m)

        val current = if (muted) 0 else cur
        if (rawVol == 0 && current != 0) return IncomingDecision(0, 0)
        if (rawVol == AVRCP_MAX_VOLUME && current != m) return IncomingDecision(m, 100)

        val ageMs = nowMs - lastStationChangeMs
        val inEchoWindow = lastStationChangeMs > 0L && ageMs in 0L until ECHO_SUPPRESS_WINDOW_MS
        if (inEchoWindow && lastStationIdx >= 0) {
            val expectedFromStation = exportedAvrcpForMusicIndex(lastStationIdx, m, systemMax)
            if (current == lastStationIdx.coerceIn(0, m) && rawVol == expectedFromStation) {
                return null
            }
        }

        // Fixed-point preservation: Bluetooth.apk exports floor(sysIdx * 127 / sysMax).
        // For example, idx=10 -> 12/127, whereas naive round(12 * 100 / 127) = 9.
        // If the incoming byte is already the exact exported byte for cur, preserve cur cleanly.
        val targetIdx = if (!muted && rawVol == exportedAvrcpForMusicIndex(cur, m, systemMax)) {
            cur
        } else {
            if (rawVol == 0) 0 else ((rawVol * m.toDouble()) / AVRCP_MAX_VOLUME).roundToInt().coerceIn(1, m)
        }
        val targetPct = if (targetIdx <= 0) 0 else streamIndexToPercent(targetIdx, m, muted = false)
        return IncomingDecision(streamIndex = targetIdx, percent = targetPct)
    }
}
