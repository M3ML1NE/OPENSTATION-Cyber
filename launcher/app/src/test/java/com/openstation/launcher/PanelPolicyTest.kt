package com.openstation.launcher

import org.junit.Test
import org.junit.Assert.*

class PanelPolicyTest {
    @Test fun orderIsCompleteAndNeverIncludesMarket() {
        val installed = setOf("radio","video")
        assertTrue(PanelPolicy.matches(listOf("video","radio"),installed))
        assertFalse(PanelPolicy.matches(listOf("radio","radio"),installed))
        assertFalse(PanelPolicy.matches(listOf("video"),installed))
        val market = StationAppsPolicy.PKG_OPENSTATION_APPS
        assertFalse(PanelPolicy.matches(listOf(market),setOf(market)))
    }

    @Test fun installAndUpdateEligibility() {
        assertEquals("install",PanelPolicy.state(-1,5,28,28,false))
        assertEquals("update",PanelPolicy.state(4,5,28,28,false))
        assertEquals("current",PanelPolicy.state(6,5,28,28,false))
        assertEquals("current",PanelPolicy.state(5,5,28,28,false))
        assertEquals("blocked",PanelPolicy.state(4,5,29,28,false))
        assertEquals("blocked",PanelPolicy.state(4,5,28,28,true))
    }
}
