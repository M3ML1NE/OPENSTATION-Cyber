package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Test

class BtVolumeSyncPolicyTest {
    @Test fun aLateStartupStepCannotUndoAManualMuteWaitingForUpload() {
        assertEquals(false, BtVolumeSyncPolicy.ignoreRampStep(true, -1, 45))
        assertEquals(true, BtVolumeSyncPolicy.ignoreRampStep(true, 30, 45))
        assertEquals(true, BtVolumeSyncPolicy.ignoreRampStep(true, 30, 910))
        assertEquals(false, BtVolumeSyncPolicy.ignoreRampStep(false, 30, 45))
        assertEquals(false, BtVolumeSyncPolicy.ignoreRampStep(true, 30, 1600))
    }

    @Test fun rapidVolumeChangeIsNotAnAcknowledgementOfThePreviousLevel() {
        assertEquals(true, BtVolumeSyncPolicy.acknowledgesChange(28, false, 28, 60))
        assertEquals(false, BtVolumeSyncPolicy.acknowledgesChange(32, false, 28, 60))
        assertEquals(false, BtVolumeSyncPolicy.acknowledgesChange(22, false, 32, 90))
        assertEquals(false, BtVolumeSyncPolicy.acknowledgesChange(32, true, 32, 100))
        assertEquals(true, BtVolumeSyncPolicy.acknowledgesChange(32, true, 0, 100))
        assertEquals(false, BtVolumeSyncPolicy.acknowledgesChange(28, false, 28, 900))
        assertNull(BtVolumeSyncPolicy.resolveIncomingAvrcpVolume(0, 32, 100, true, 5000, 4900, 0))
    }

    @Test fun phoneMuteAndFullScaleAreNeverLostToSystemRounding() {
        for (maximum in listOf(15, 100)) {
            for (index in 1 until maximum) {
                val mirrored = BtVolumeSyncPolicy.exportedAvrcpForMusicIndex(index, maximum, 7)
                assertEquals(true, mirrored in 1..126)
                fun incoming(raw: Int) = BtVolumeSyncPolicy.resolveIncomingAvrcpVolume(
                    raw, index, maximum, false, 5100L, 5000L, index, 7
                )
                assertNull(incoming(mirrored))
                assertEquals(0, incoming(0)?.streamIndex)
                assertEquals(maximum, incoming(127)?.streamIndex)
            }
            assertEquals(1, BtVolumeSyncPolicy.percentToStreamIndex(1, maximum))
            assertEquals(1, BtVolumeSyncPolicy.resolveIncomingAvrcpVolume(
                1, 0, maximum, true, 5100L, 5000L, 0, 7
            )?.streamIndex)
            assertEquals(0, BtVolumeSyncPolicy.exportedAvrcpForMusicIndex(5, maximum, 7, muted = true))
        }
    }

    @Test fun percentAndStreamIndexRoundTripOn100Steps() {
        for (pct in 0..100) {
            val idx = BtVolumeSyncPolicy.percentToStreamIndex(pct, 100)
            assertEquals(pct, idx)
            assertEquals(pct, BtVolumeSyncPolicy.streamIndexToPercent(idx, 100, muted = false))
        }
        assertEquals(0, BtVolumeSyncPolicy.streamIndexToPercent(50, 100, muted = true))
    }

    @Test fun resolvesPhoneVolumeAcrossFullAvrcpRange() {
        val maxV = 100
        val zero = BtVolumeSyncPolicy.resolveIncomingAvrcpVolume(
            rawVol = 0,
            currentIdx = 40,
            maxVol = maxV,
            muted = false,
            nowMs = 5_000L,
            lastStationChangeMs = 0L,
            lastStationIdx = -1
        )
        assertEquals(BtVolumeSyncPolicy.IncomingDecision(0, 0), zero)

        val mid = BtVolumeSyncPolicy.resolveIncomingAvrcpVolume(
            rawVol = 64,
            currentIdx = 20,
            maxVol = maxV,
            muted = false,
            nowMs = 5_000L,
            lastStationChangeMs = 0L,
            lastStationIdx = -1
        )
        assertEquals(BtVolumeSyncPolicy.IncomingDecision(50, 50), mid)

        val full = BtVolumeSyncPolicy.resolveIncomingAvrcpVolume(
            rawVol = 127,
            currentIdx = 20,
            maxVol = maxV,
            muted = false,
            nowMs = 5_000L,
            lastStationChangeMs = 0L,
            lastStationIdx = -1
        )
        assertEquals(BtVolumeSyncPolicy.IncomingDecision(100, 100), full)
    }

    @Test fun rejectsInvalidAvrcpPayloads() {
        assertNull(
            BtVolumeSyncPolicy.resolveIncomingAvrcpVolume(-1, 30, 100, false, 5_000L, 0L, -1)
        )
        assertNull(
            BtVolumeSyncPolicy.resolveIncomingAvrcpVolume(128, 30, 100, false, 5_000L, 0L, -1)
        )
    }

    @Test fun suppressesEchoRightAfterStationVolumeChange() {
        // Station changed to 10% -> Bluetooth.apk exports (10 * 127) / 100 = 12.
        // Phone echoes 12 back 200ms later: must be ignored to prevent OSD re-flash / 10->9 drift.
        val echo = BtVolumeSyncPolicy.resolveIncomingAvrcpVolume(
            rawVol = 12,
            currentIdx = 10,
            maxVol = 100,
            muted = false,
            nowMs = 10_200L,
            lastStationChangeMs = 10_000L,
            lastStationIdx = 10
        )
        assertNull(echo)

        // If user presses Vol+ on phone 200ms later (e.g. 12 -> 20), it IS applied immediately.
        val realPhoneUp = BtVolumeSyncPolicy.resolveIncomingAvrcpVolume(
            rawVol = 20,
            currentIdx = 10,
            maxVol = 100,
            muted = false,
            nowMs = 10_200L,
            lastStationChangeMs = 10_000L,
            lastStationIdx = 10
        )
        assertEquals(BtVolumeSyncPolicy.IncomingDecision(16, 16), realPhoneUp)
    }

    @Test fun preservesExactStationIndexAgainstFloorQuantizationDrift() {
        // After echo window expires, phone sending the exact exported byte 12 while station is 10
        // keeps index 10 instead of dropping to 9 due to floor(10*127/100)=12 vs round(12*100/127)=9.
        val steady = BtVolumeSyncPolicy.resolveIncomingAvrcpVolume(
            rawVol = 12,
            currentIdx = 10,
            maxVol = 100,
            muted = false,
            nowMs = 15_000L,
            lastStationChangeMs = 10_000L,
            lastStationIdx = 10
        )
        assertNotNull(steady)
        assertEquals(BtVolumeSyncPolicy.IncomingDecision(10, 10), steady)

        // Meanwhile if stream was muted (raw=12 implies unmuted playback at 9-10%), resolve unmuted.
        val unmuting = BtVolumeSyncPolicy.resolveIncomingAvrcpVolume(
            rawVol = 12,
            currentIdx = 10,
            maxVol = 100,
            muted = true,
            nowMs = 15_000L,
            lastStationChangeMs = 10_000L,
            lastStationIdx = 10
        )
        assertEquals(BtVolumeSyncPolicy.IncomingDecision(9, 9), unmuting)
    }

    @Test fun unmutedOnePercentDoesNotCollapseToZero() {
        val minNonZero = BtVolumeSyncPolicy.resolveIncomingAvrcpVolume(
            rawVol = 1,
            currentIdx = 0,
            maxVol = 100,
            muted = false,
            nowMs = 5_000L,
            lastStationChangeMs = 0L,
            lastStationIdx = -1
        )
        assertEquals(BtVolumeSyncPolicy.IncomingDecision(1, 1), minNonZero)
    }

    @Test fun suppressesEchoWhenSystemStreamMaxDiffersFromMusic() {
        // MUSIC max 15, SYSTEM max 7: station sets music 8 -> system round(3.73)=4 -> phone gets
        // floor(4*127/7)=72. Comparing against the MUSIC scale (floor(8*127/15)=67) would miss
        // the echo and bump the station to round(72*15/127)=9.
        assertEquals(72, BtVolumeSyncPolicy.exportedAvrcpForMusicIndex(8, 15, 7))
        val echo = BtVolumeSyncPolicy.resolveIncomingAvrcpVolume(
            rawVol = 72,
            currentIdx = 8,
            maxVol = 15,
            muted = false,
            nowMs = 10_200L,
            lastStationChangeMs = 10_000L,
            lastStationIdx = 8,
            systemMax = 7
        )
        assertNull(echo)

        // Outside the echo window the same byte still keeps the current index instead of drifting.
        val steady = BtVolumeSyncPolicy.resolveIncomingAvrcpVolume(
            rawVol = 72,
            currentIdx = 8,
            maxVol = 15,
            muted = false,
            nowMs = 20_000L,
            lastStationChangeMs = 10_000L,
            lastStationIdx = 8,
            systemMax = 7
        )
        assertEquals(BtVolumeSyncPolicy.IncomingDecision(8, 53), steady)
    }

    @Test fun scalesStreamIndexAccuratelyAcrossMatchingAndMismatchedMax() {
        assertEquals(42, BtVolumeSyncPolicy.scaleStreamIndex(42, 100, 100))
        assertEquals(4, BtVolumeSyncPolicy.scaleStreamIndex(50, 100, 7))
    }
}
