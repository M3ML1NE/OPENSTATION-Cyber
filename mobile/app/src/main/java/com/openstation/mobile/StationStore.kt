package com.openstation.mobile

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject

/**
 * One station saved by the user. The name and firmware are refreshed from
 * /api/status whenever a connection succeeds.
 */
data class Station(
    val address: StationAddress,
    val name: String,
    val firmware: String,
    val lastSeen: Long,
) {
    val baseUrl: String get() = address.baseUrl

    val displayName: String
        get() = name.ifBlank { "OpenStation" }

    fun toJson(): JSONObject = JSONObject()
        .put("scheme", address.scheme)
        .put("host", address.host)
        .put("port", address.port)
        .put("baseUrl", baseUrl)
        .put("name", name)
        .put("firmware", firmware)
        .put("lastSeen", lastSeen)

    companion object {
        fun fromJson(json: JSONObject): Station? {
            return try {
                val scheme = json.optString("scheme", "http")
                val host = json.optString("host")
                val port = json.optInt("port", StationAddress.DEFAULT_PORT)
                val address = if (host.isNotBlank()) {
                    StationAddress(scheme, host, port)
                } else {
                    StationAddress.parse(json.optString("baseUrl"), StationAddress.DEFAULT_PORT)
                }
                Station(
                    address = address,
                    name = json.optString("name"),
                    firmware = json.optString("firmware"),
                    lastSeen = json.optLong("lastSeen", 0L),
                )
            } catch (_: Exception) {
                null
            }
        }
    }
}

/**
 * Tiny JSON-backed station list. No Room / DataStore dependency on purpose:
 * the app must stay buildable with platform APIs only.
 */
class StationStore(context: Context) {
    private val prefs = context.applicationContext
        .getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)

    fun all(): List<Station> {
        val raw = prefs.getString(KEY_STATIONS, null) ?: return emptyList()
        return try {
            val array = JSONArray(raw)
            buildList {
                for (i in 0 until array.length()) {
                    val item = array.optJSONObject(i) ?: continue
                    Station.fromJson(item)?.let { add(it) }
                }
            }.sortedByDescending { it.lastSeen }
        } catch (_: Exception) {
            emptyList()
        }
    }

    fun current(): Station? {
        val currentUrl = prefs.getString(KEY_CURRENT, null).orEmpty()
        val stations = all()
        return stations.firstOrNull { it.baseUrl == currentUrl } ?: stations.firstOrNull()
    }

    fun lastHost(): String {
        val host = prefs.getString(KEY_LAST_HOST, "").orEmpty()
        return if (host.contains(':') && !host.startsWith("[")) "[$host]" else host
    }

    fun lastPort(): Int = prefs.getInt(KEY_LAST_PORT, StationAddress.DEFAULT_PORT)

    fun remember(station: Station) {
        val now = System.currentTimeMillis()
        val updated = station.copy(lastSeen = now)
        val list = all()
            .filterNot { it.baseUrl == updated.baseUrl }
            .toMutableList()
        list.add(0, updated)
        while (list.size > MAX_STATIONS) {
            list.removeAt(list.lastIndex)
        }
        save(list)
        prefs.edit()
            .putString(KEY_CURRENT, updated.baseUrl)
            .putString(KEY_LAST_HOST, updated.address.host)
            .putInt(KEY_LAST_PORT, updated.address.port)
            .apply()
    }

    fun forget(baseUrl: String) {
        val list = all().filterNot { it.baseUrl == baseUrl }
        save(list)
        if (prefs.getString(KEY_CURRENT, null) == baseUrl) {
            val next = list.firstOrNull()
            if (next == null) {
                prefs.edit().remove(KEY_CURRENT).apply()
            } else {
                prefs.edit().putString(KEY_CURRENT, next.baseUrl).apply()
            }
        }
    }

    fun setCurrent(baseUrl: String) {
        prefs.edit().putString(KEY_CURRENT, baseUrl).apply()
    }

    private fun save(list: List<Station>) {
        val array = JSONArray()
        list.forEach { array.put(it.toJson()) }
        prefs.edit().putString(KEY_STATIONS, array.toString()).apply()
    }

    companion object {
        private const val PREFS_NAME = "openstation_mobile"
        private const val KEY_STATIONS = "stations"
        private const val KEY_CURRENT = "current"
        private const val KEY_LAST_HOST = "last_host"
        private const val KEY_LAST_PORT = "last_port"
        private const val MAX_STATIONS = 12
    }
}
