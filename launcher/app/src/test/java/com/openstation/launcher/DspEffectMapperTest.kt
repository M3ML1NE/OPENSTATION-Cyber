package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class DspEffectMapperTest {
    @Test fun resolvesBassBoostOntoLowPreEqBandsWithoutClipping() {
        val base = FloatArray(10) { if (it == 0) 10f else 0f }
        val res = DspEffectMapper.resolvePreEqWithBassBoost(base, 100)
        assertEquals(12f, res[0], 0.001f)
        assertEquals(2.5f, res[1], 0.001f)
        assertEquals(1.2f, res[2], 0.001f)
        assertEquals(0f, res[5], 0.001f)
    }

    @Test fun bypassesPostEqAndMbcWhenDspDisabled() {
        val cmd = DspEffectMapper.resolveDspCommand(
            enabled = false,
            preset = "club",
            preGainDb = 4.0,
            postEqInputs = listOf(PostEqInputSpec(40.0, 6.0)),
            mbcEnabledFlag = true,
            mbcInputs = listOf(MbcInputSpec(true, 240.0, 5.0, 110.0, 3.0, -20.0, 6.0, 0.0, 1.0)),
            limiterInput = LimiterInputSpec(true, 1.5, 80.0, 8.0, -3.0, 0.0)
        )
        assertFalse(cmd.enabled)
        assertEquals(0f, cmd.preGainDb, 0.001f)
        assertFalse(cmd.mbcEnabled)
        assertEquals(0f, cmd.postEqBands[0].gainDb, 0.001f)
        assertTrue(cmd.limiter.enabled)
        assertEquals(-3f, cmd.limiter.thresholdDb, 0.001f)
    }

    @Test fun enforcesStrictlyIncreasingMbcCutoffsAndFiniteClamping() {
        val cmd = DspEffectMapper.resolveDspCommand(
            enabled = true,
            preset = "night",
            preGainDb = 99.0,
            postEqInputs = emptyList(),
            mbcEnabledFlag = true,
            mbcInputs = listOf(
                MbcInputSpec(true, 300.0, 5.0, 110.0, 50.0, -120.0, 6.0, 0.0, 0.0),
                MbcInputSpec(true, 200.0, 5.0, 110.0, 0.2, 5.0, 6.0, 0.0, 0.0),
                MbcInputSpec(true, Double.NaN, 5.0, 110.0, 2.0, -16.0, 6.0, 0.0, 0.0)
            ),
            limiterInput = null
        )
        assertTrue(cmd.enabled)
        assertEquals(12f, cmd.preGainDb, 0.001f)
        assertTrue(cmd.mbcEnabled)
        assertEquals(3, cmd.mbcBands.size)
        assertTrue(cmd.mbcBands[0].cutoffHz < cmd.mbcBands[1].cutoffHz)
        assertTrue(cmd.mbcBands[1].cutoffHz < cmd.mbcBands[2].cutoffHz)
        assertEquals(20f, cmd.mbcBands[0].ratio, 0.001f)
        assertEquals(-60f, cmd.mbcBands[0].thresholdDb, 0.001f)
        assertEquals(1f, cmd.mbcBands[1].ratio, 0.001f)
        assertEquals(0f, cmd.mbcBands[1].thresholdDb, 0.001f)
    }
}
