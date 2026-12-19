package com.openstation.launcher

/**
 * Enforces that OpenStation's built-in App Market (MarketActivity) is always pinned at
 * position #1 in launcher app grids and cannot be hidden, displaced, or filtered out by stale prefs.
 */
object StationAppsPolicy {
    const val PKG_OPENSTATION_APPS = "__openstation_apps__"
    const val PKG_YANDEX_MUSIC = "__ym__"
    const val PKG_RADIO = "__radio__"
    const val PKG_VIRTUAL_MARKET_API = "com.openstation.market"
    const val PKG_VIRTUAL_MUSIC_API = "com.openstation.music"
    const val PKG_VIRTUAL_RADIO_API = "com.openstation.radio"
    const val MARKET_LABEL = "Маркет"
    const val MARKET_SUBTITLE = "OPENSTATION APPS · APK"

    private val NON_HIDEABLE_MARKET_IDS = setOf(
        PKG_OPENSTATION_APPS,
        PKG_VIRTUAL_MARKET_API
    )

    fun isMarketPackage(pkg: String?): Boolean {
        if (pkg.isNullOrBlank()) return false
        return NON_HIDEABLE_MARKET_IDS.contains(pkg.trim())
    }

    fun isRadioPackage(pkg: String?): Boolean {
        val trimmed = pkg?.trim() ?: return false
        return trimmed == PKG_RADIO || trimmed == PKG_VIRTUAL_RADIO_API
    }

    fun shouldSkipDiscoveredPackage(pkg: String?, launcherPackage: String): Boolean {
        if (pkg.isNullOrBlank()) return true
        val trimmed = pkg.trim()
        return trimmed == launcherPackage ||
            trimmed == "com.openstation.ime" ||
            trimmed == PKG_VIRTUAL_MARKET_API ||
            trimmed == PKG_VIRTUAL_MUSIC_API ||
            trimmed == PKG_VIRTUAL_RADIO_API ||
            trimmed.startsWith("com.yandex.") ||
            trimmed.startsWith("ru.yandex.")
    }

    fun sanitizeHiddenPackages(raw: Set<String>): MutableSet<String> {
        val clean = HashSet<String>(raw.size)
        for (p in raw) {
            val trimmed = p.trim()
            if (trimmed.isNotEmpty() && !isMarketPackage(trimmed)) {
                clean.add(trimmed)
            }
        }
        return clean
    }

    fun sanitizeSavedOrder(rawOrder: List<String>): MutableList<String> {
        val clean = ArrayList<String>(rawOrder.size)
        val seen = HashSet<String>(rawOrder.size)
        for (p in rawOrder) {
            val trimmed = p.trim()
            if (trimmed.isNotEmpty() && !isMarketPackage(trimmed) && seen.add(trimmed)) {
                clean.add(trimmed)
            }
        }
        return clean
    }

    /**
     * Builds the final visible app list with [marketEntry] forcibly pinned at index 0.
     * [extraPinnedAfterMarket] (such as Yandex Music) and [installedEntries] remain reorderable
     * and hideable without ever displacing or hiding [marketEntry].
     */
    fun <T> buildVisibleEntries(
        marketEntry: T,
        extraPinnedAfterMarket: List<T>,
        installedEntries: List<T>,
        savedOrder: List<String>,
        hiddenPackages: Set<String>,
        pkgOf: (T) -> String
    ): List<T> {
        val cleanHidden = sanitizeHiddenPackages(hiddenPackages)
        val cleanOrder = sanitizeSavedOrder(savedOrder)
        val orderIdx = HashMap<String, Int>(cleanOrder.size)
        cleanOrder.forEachIndexed { idx, p -> orderIdx[p] = idx }

        val reorderable = ArrayList<T>(extraPinnedAfterMarket.size + installedEntries.size)
        val seen = HashSet<String>()
        val marketPkg = pkgOf(marketEntry)
        seen.add(marketPkg)

        for (item in extraPinnedAfterMarket) {
            val p = pkgOf(item)
            if (p.isNotEmpty() && !isMarketPackage(p) && seen.add(p)) {
                reorderable.add(item)
            }
        }
        for (item in installedEntries) {
            val p = pkgOf(item)
            if (p.isNotEmpty() && !isMarketPackage(p) && seen.add(p)) {
                reorderable.add(item)
            }
        }

        val defaultPos = HashMap<String, Int>(reorderable.size)
        reorderable.forEachIndexed { idx, item -> defaultPos[pkgOf(item)] = idx }

        val sortedReorderable = reorderable.sortedWith { a, b ->
            val pa = pkgOf(a)
            val pb = pkgOf(b)
            val ka = orderIdx[pa] ?: (10000 + (defaultPos[pa] ?: 0))
            val kb = orderIdx[pb] ?: (10000 + (defaultPos[pb] ?: 0))
            ka.compareTo(kb)
        }

        val out = ArrayList<T>(1 + sortedReorderable.size)
        out.add(marketEntry)
        for (item in sortedReorderable) {
            if (!cleanHidden.contains(pkgOf(item))) {
                out.add(item)
            }
        }
        return out
    }
}
