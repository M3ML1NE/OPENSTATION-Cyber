package com.openstation.launcher

import android.graphics.Color

/**
 * Shared look of the home screens: one card style, one accent, one text hierarchy.
 * Values are in dp / sp where they are sizes.
 */
object UiTokens {
    // Cards (large containers) and tiles (focusable controls inside them)
    const val CARD_RADIUS = 22f
    const val TILE_RADIUS = 16f
    const val GAP = 14

    val CARD_TINT = Color.parseColor("#54090E1A")
    val CARD_FOCUS_TINT = Color.parseColor("#76131D30")
    val CARD_STROKE = Color.parseColor("#18FFFFFF")

    val TILE_TINT = Color.parseColor("#3A0A1120")
    val TILE_FOCUS_TINT = Color.parseColor("#8A1E3354")
    val TILE_STROKE = Color.parseColor("#16FFFFFF")

    val FOCUS_STROKE = Color.parseColor("#B37DD3FC")

    // Text hierarchy
    val TEXT_PRIMARY = Color.parseColor("#F1F5F9")
    val TEXT_SECONDARY = Color.parseColor("#CBD5E1")
    val TEXT_MUTED = Color.parseColor("#94A3B8")
    val TEXT_SECTION = Color.parseColor("#8FA3BF")

    val ACCENT = Color.parseColor("#7DD3FC")

    // Focused tiles grow slightly so the remote's position is obvious from the sofa.
    const val FOCUS_SCALE = 1.04f
}
