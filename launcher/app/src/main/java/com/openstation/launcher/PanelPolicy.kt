package com.openstation.launcher

internal object PanelPolicy {
    fun matches(order: List<String>, installed: Set<String>) =
        order.size == installed.size && order.toSet() == installed &&
            order.none { StationAppsPolicy.isMarketPackage(it) }

    fun state(current: Long, target: Long, minSdk: Int, sdk: Int, protected: Boolean) = when {
        protected || minSdk > sdk || target <= 0 -> "blocked"
        current < 0 -> "install"
        target > current -> "update"
        else -> "current"
    }
}
