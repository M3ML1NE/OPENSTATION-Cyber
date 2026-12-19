package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class AdaptiveDspTest {
    private val dsp = AdaptiveDsp()
    private fun cmd(preset: String = "music", enabled: Boolean = true) =
        DspEffectMapper.resolveDspCommand(enabled, preset, -2.0,
            listOf(PostEqInputSpec(40.0, 3.0), PostEqInputSpec(110.0, 1.0)),
            true, emptyList(), null)

    @Test fun bassIsBoundedAndFadesWithVolume() {
        val base = cmd()
        val low = dsp.target(base, 10, true, 0f)
        assertEquals(3.5f, low.postEqBands[1].gainDb, 0.001f)
        assertTrue(low.preGainDb < base.preGainDb)
        assertEquals(base, dsp.target(base, 45, true, 0f))
        assertEquals(base, dsp.target(base, 0, true, 0f))
        assertEquals(base, dsp.target(base, 10, false, 0f))
        for (p in listOf("night","speech","stock")) assertEquals(cmd(p), dsp.target(cmd(p),10,true,0f))
        assertEquals(cmd(enabled=false), dsp.target(cmd(enabled=false),10,true,6f))
    }

    @Test fun normalizationNeverAmplifiesSilenceAndReleasesStaleMeter() {
        assertEquals(0f, dsp.meter(1000, -9600, true))
        repeat(30) { dsp.meter(1500L + it*350L, -500, true) }
        assertEquals(6f, dsp.meter(12000, -500, true))
        assertEquals(6f, dsp.meter(12300, null, true))
        repeat(30) { dsp.meter(13000L + it*350L, null, true) }
        assertEquals(0f, dsp.meter(24000, null, true))
        assertEquals(0f, dsp.meter(24500, -500, false))
    }

    @Test fun rampReversesFromLastFrameAndLandsOnExactTarget() {
        val a = cmd()
        val b = cmd(enabled=false)
        val middle = dsp.blend(a,b,0.5f)
        assertTrue(middle.enabled && middle.mbcEnabled)
        assertEquals(1.5f,middle.postEqBands[0].gainDb,0.001f)
        assertEquals(middle,dsp.blend(middle,a,0f))
        assertEquals(a,dsp.blend(middle,a,1f))
        assertEquals(b,dsp.blend(a,b,1f))
        val gains = (0..10).map { dsp.blend(a,b,it/10f).postEqBands[0].gainDb }
        assertTrue(gains.zipWithNext().all { (x,y) -> x >= y && x-y < 0.5f })
    }
}
