package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class OtaUiGuardTest {
    @Test
    fun `never shows update complete when postOta version differs from daemon version`() {
        assertFalse(OtaUiGuard.shouldLaunchUpdateComplete(true, "1.6.55", "1.6.32"))
        assertFalse(OtaUiGuard.shouldLaunchUpdateComplete(true, "", "1.6.56"))
        assertFalse(OtaUiGuard.shouldLaunchUpdateComplete(true, "1.6.56", ""))
        assertFalse(OtaUiGuard.shouldLaunchUpdateComplete(false, "1.6.56", "1.6.56"))

        assertTrue(OtaUiGuard.shouldLaunchUpdateComplete(true, "1.6.56", "1.6.56"))
        assertTrue(OtaUiGuard.shouldLaunchUpdateComplete(true, " v1.6.56 ", "1.6.56"))
    }

    @Test
    fun `detects partial update launcher vs daemon mismatch`() {
        assertTrue(OtaUiGuard.isVersionMismatch("1.6.56", "1.6.32"))
        assertFalse(OtaUiGuard.isVersionMismatch("v1.6.56", "1.6.56"))
        assertFalse(OtaUiGuard.isVersionMismatch("1.6.56", ""))
    }

    @Test
    fun `classifies 94 percent rollback on both patched and legacy daemons`() {
        assertEquals(
            OtaProgressOutcome.PROGRESS,
            OtaUiGuard.classifyProgressPoll("restarting", seenUpdate = true, seenRestarting = true, "1.6.32", "1.6.56")
        )
        assertEquals(
            OtaProgressOutcome.ERROR,
            OtaUiGuard.classifyProgressPoll("error", seenUpdate = true, seenRestarting = true, "1.6.56", "1.6.57")
        )
        // Legacy unpatched daemon rolls back and wakes up in idle or available or checking
        assertEquals(
            OtaProgressOutcome.ROLLED_BACK,
            OtaUiGuard.classifyProgressPoll("idle", seenUpdate = true, seenRestarting = true, "1.6.32", "1.6.56")
        )
        assertEquals(
            OtaProgressOutcome.ROLLED_BACK,
            OtaUiGuard.classifyProgressPoll("available", seenUpdate = true, seenRestarting = true, "1.6.32", "1.6.56")
        )
        assertEquals(
            OtaProgressOutcome.ROLLED_BACK,
            OtaUiGuard.classifyProgressPoll("checking", seenUpdate = true, seenRestarting = true, "1.6.32", "1.6.56")
        )
        assertEquals(
            OtaProgressOutcome.ROLLED_BACK,
            OtaUiGuard.classifyProgressPoll("up_to_date", seenUpdate = true, seenRestarting = false, "1.6.32", "1.6.56")
        )
        // Successful in-place or target match
        assertEquals(
            OtaProgressOutcome.SUCCESS_REBOOTING,
            OtaUiGuard.classifyProgressPoll("up_to_date", seenUpdate = true, seenRestarting = false, "1.6.56", "1.6.56")
        )
        // Before active install begins, idle should just wait
        assertEquals(
            OtaProgressOutcome.WAIT,
            OtaUiGuard.classifyProgressPoll("idle", seenUpdate = false, seenRestarting = false, "1.6.32", "1.6.56")
        )
    }
}
