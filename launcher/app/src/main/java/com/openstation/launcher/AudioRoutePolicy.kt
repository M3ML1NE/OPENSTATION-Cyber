package com.openstation.launcher

/** Match the daemon's effective output without changing Android's stream index. */
internal object AudioRoutePolicy {
    fun halParameters(route: String, hdmiActive: Boolean, percent: Int): String {
        // "both" normally means speakers + jack. With the optional HDMI Max
        // service it means speakers + HDMI, which only the daemon can resolve.
        val hdmi = hdmiActive && (route == "hdmi" || route == "both") && percent > 0
        val speakerMute = route == "hdmi" || route == "headphones"
        return "Audio hdmi-out mute=${if (hdmi) 0 else 1};speaker_mute=${if (speakerMute) 1 else 0}"
    }
}
