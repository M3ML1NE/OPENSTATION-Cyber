package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class StationAppsPolicyTest {

    private data class FakeApp(val pkg: String, val label: String)

    private val market = FakeApp(StationAppsPolicy.PKG_OPENSTATION_APPS, StationAppsPolicy.MARKET_LABEL)
    private val music = FakeApp(StationAppsPolicy.PKG_YANDEX_MUSIC, "Музыка")

    @Test
    fun marketIsForciblyInjectedFirstEvenWhenNoAppsInstalled() {
        val visible = StationAppsPolicy.buildVisibleEntries(
            marketEntry = market,
            extraPinnedAfterMarket = emptyList(),
            installedEntries = emptyList(),
            savedOrder = emptyList(),
            hiddenPackages = emptySet(),
            pkgOf = { it.pkg }
        )
        assertEquals(listOf(market), visible)
    }

    @Test
    fun marketCannotBeHiddenOrMovedByUserPrefs() {
        val yt = FakeApp("org.smarttube.stable", "SmartTube")
        val kodi = FakeApp("org.xbmc.kodi", "Kodi")
        val visible = StationAppsPolicy.buildVisibleEntries(
            marketEntry = market,
            extraPinnedAfterMarket = listOf(music),
            installedEntries = listOf(yt, kodi),
            savedOrder = listOf("org.xbmc.kodi", StationAppsPolicy.PKG_OPENSTATION_APPS, "org.smarttube.stable"),
            hiddenPackages = setOf(
                StationAppsPolicy.PKG_OPENSTATION_APPS,
                StationAppsPolicy.PKG_VIRTUAL_MARKET_API,
                "org.smarttube.stable"
            ),
            pkgOf = { it.pkg }
        )
        assertEquals(listOf(market, kodi, music), visible)
        assertFalse(StationAppsPolicy.sanitizeHiddenPackages(setOf(StationAppsPolicy.PKG_OPENSTATION_APPS)).contains(StationAppsPolicy.PKG_OPENSTATION_APPS))
        assertFalse(StationAppsPolicy.sanitizeSavedOrder(listOf("a", StationAppsPolicy.PKG_OPENSTATION_APPS, "b")).contains(StationAppsPolicy.PKG_OPENSTATION_APPS))
    }

    @Test
    fun duplicateAndLegacyMarketPackagesAreSkippedOrDeduped() {
        val dupVirtual = FakeApp(StationAppsPolicy.PKG_VIRTUAL_MARKET_API, "Old Market")
        val app = FakeApp("com.example.tv", "TV Player")
        val visible = StationAppsPolicy.buildVisibleEntries(
            marketEntry = market,
            extraPinnedAfterMarket = listOf(music),
            installedEntries = listOf(dupVirtual, app),
            savedOrder = emptyList(),
            hiddenPackages = emptySet(),
            pkgOf = { it.pkg }
        )
        assertEquals(listOf(market, music, app), visible)
        assertTrue(StationAppsPolicy.shouldSkipDiscoveredPackage("com.openstation.launcher", "com.openstation.launcher"))
        assertTrue(StationAppsPolicy.shouldSkipDiscoveredPackage("com.openstation.market", "com.openstation.launcher"))
        assertTrue(StationAppsPolicy.shouldSkipDiscoveredPackage("com.openstation.radio", "com.openstation.launcher"))
        assertTrue(StationAppsPolicy.isRadioPackage(StationAppsPolicy.PKG_RADIO))
        assertTrue(StationAppsPolicy.isRadioPackage(StationAppsPolicy.PKG_VIRTUAL_RADIO_API))
        assertFalse(StationAppsPolicy.isRadioPackage("org.smarttube.stable"))
        assertTrue(StationAppsPolicy.shouldSkipDiscoveredPackage("com.openstation.ime", "com.openstation.launcher"))
        assertFalse(StationAppsPolicy.shouldSkipDiscoveredPackage("org.smarttube.stable", "com.openstation.launcher"))
    }
}
