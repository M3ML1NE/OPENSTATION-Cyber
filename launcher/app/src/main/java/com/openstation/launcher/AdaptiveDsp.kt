package com.openstation.launcher

import kotlin.math.abs

/** Stateful control of the global media mix. No application or stream volume writes. */
internal class AdaptiveDsp {
    private var attenuation = 0f
    private var lastMeterMs = -1L
    private var lastUpdate = -1L

    // Visualizer reports millibels, not the normalized FFT used by the LED display.
    // Only attenuate sustained loud sections. Ignore silence and missing meter data.
    fun meter(now: Long, rmsMb: Int?, enabled: Boolean): Float {
        if (!enabled) {
            attenuation = 0f
            lastMeterMs = -1L
            lastUpdate = -1L
            return 0f
        }
        val dt = if (lastUpdate < 0L) 250L else (now - lastUpdate).coerceIn(0L, 500L)
        lastUpdate = now
        val desired = if (rmsMb != null && rmsMb in -5500..0) {
            lastMeterMs = now
            ((rmsMb / 100f + 19f) * 0.72f).coerceIn(0f, 6f)
        } else if (lastMeterMs >= 0 && now - lastMeterMs < 1200L) attenuation else 0f
        val rate = if (desired > attenuation) 0.004f else 0.0012f
        attenuation += (desired - attenuation).coerceIn(-dt * rate, dt * rate)
        return kotlin.math.round(attenuation * 4f) / 4f
    }

    fun target(base: DspCommand, volume: Int, autoBass: Boolean, reduction: Float): DspCommand {
        if (!base.enabled) return base
        // Smoothly taper to zero by 45%. Keep bypass and night/speech profiles unboosted.
        val t = ((45 - volume.coerceIn(0, 100)) / 35f).coerceIn(0f, 1f)
        val lift = if (autoBass && volume > 0 && base.preset !in listOf("night", "speech", "stock"))
            2.5f * t * t * (3f - 2f * t) else 0f
        val bands = base.postEqBands.mapIndexed { i, band ->
            val add = when (i) { 0 -> lift * 0.60f; 1 -> lift; else -> 0f }
            band.copy(gainDb = (band.gainDb + add).coerceAtMost(12f))
        }
        return base.copy(
            preGainDb = (base.preGainDb - reduction.coerceIn(0f, 6f) - lift * 0.4f).coerceAtLeast(-12f),
            postEqBands = bands
        )
    }

    // Always interpolate from the last frame actually sent, including mid-ramp retargets.
    fun blend(from: DspCommand, to: DspCommand, fraction: Float): DspCommand {
        if (fraction <= 0f) return from
        if (fraction >= 1f || from.postEqBands.size != to.postEqBands.size ||
            from.mbcBands.size != to.mbcBands.size) return to
        val t = fraction * fraction * (3f - 2f * fraction)
        fun mix(a: Float, b: Float) = if (abs(a - b) < 0.0001f) b else a + (b - a) * t
        val bands = to.postEqBands.mapIndexed { i, b ->
            b.copy(gainDb = mix(from.postEqBands[i].gainDb, b.gainDb))
        }
        val mbc = to.mbcBands.mapIndexed { i, b ->
            val a = from.mbcBands[i]
            b.copy(
                enabled = a.enabled || b.enabled,
                ratio = mix(if (a.enabled) a.ratio else 1f, if (b.enabled) b.ratio else 1f),
                thresholdDb = mix(a.thresholdDb, b.thresholdDb),
                preGainDb = mix(a.preGainDb, b.preGainDb),
                postGainDb = mix(a.postGainDb, b.postGainDb)
            )
        }
        return to.copy(
            enabled = from.enabled || to.enabled,
            preGainDb = mix(from.preGainDb, to.preGainDb),
            postEqBands = bands,
            mbcEnabled = from.mbcEnabled || to.mbcEnabled,
            mbcBands = mbc,
            limiter = to.limiter.copy(
                ratio = mix(from.limiter.ratio, to.limiter.ratio),
                thresholdDb = mix(from.limiter.thresholdDb, to.limiter.thresholdDb)
            )
        )
    }
}
