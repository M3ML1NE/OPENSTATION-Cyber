package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Test

class AudioRoutePolicyTest {
    @Test fun hdmiTracksMuteAndPositiveVolumeWithoutEnablingSpeakers() {
        assertEquals("Audio hdmi-out mute=1;speaker_mute=1", AudioRoutePolicy.halParameters("hdmi", true, 0))
        for (percent in listOf(1, 5, 50, 100)) {
            assertEquals("Audio hdmi-out mute=0;speaker_mute=1", AudioRoutePolicy.halParameters("hdmi", true, percent))
        }
    }

    @Test fun dualOutputUsesTheDaemonsRouteAndMuteState() {
        assertEquals("Audio hdmi-out mute=1;speaker_mute=0", AudioRoutePolicy.halParameters("both", false, 50))
        assertEquals("Audio hdmi-out mute=0;speaker_mute=0", AudioRoutePolicy.halParameters("both", true, 50))
        assertEquals("Audio hdmi-out mute=1;speaker_mute=0", AudioRoutePolicy.halParameters("both", true, 0))
    }

    @Test fun localRoutesKeepHdmiMuted() {
        for (route in listOf("auto", "speakers")) {
            assertEquals("Audio hdmi-out mute=1;speaker_mute=0", AudioRoutePolicy.halParameters(route, false, 50))
        }
        assertEquals("Audio hdmi-out mute=1;speaker_mute=1", AudioRoutePolicy.halParameters("headphones", false, 50))
    }
}
