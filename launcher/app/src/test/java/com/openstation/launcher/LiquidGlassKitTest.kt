package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class LiquidGlassKitTest {
    @Test fun allSixThemesMapToDistinctDrawables() {
        assertEquals(6, LiquidGlassKit.THEMES.size)
        val ids = LiquidGlassKit.THEMES.map { it.id }.toSet()
        assertEquals(6, ids.size)

        val drawables = LiquidGlassKit.THEMES.map { LiquidGlassKit.themeDrawableRes(it.id) }.toSet()
        assertEquals(6, drawables.size)
        assertEquals(
            LiquidGlassKit.themeDrawableRes("obsidian_gold"),
            LiquidGlassKit.themeDrawableRes("unknown_theme_id"),
        )
    }

    @Test fun computesPowerOfTwoInSampleSizeFor4kAssets() {
        assertEquals(1, LiquidGlassKit.computeInSampleSize(3840, 2160, 3840, 2160))
        assertEquals(2, LiquidGlassKit.computeInSampleSize(3840, 2160, 1920, 1080))
        val thumbSample = LiquidGlassKit.computeInSampleSize(3840, 2160, 56, 34)
        assertTrue(thumbSample >= 32)
        assertEquals(1, LiquidGlassKit.computeInSampleSize(1920, 1080, 0, 0))
        assertEquals(1, LiquidGlassKit.computeInSampleSize(0, 0, 1920, 1080))
    }
}
