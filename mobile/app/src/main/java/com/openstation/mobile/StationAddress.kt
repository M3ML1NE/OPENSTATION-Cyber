package com.openstation.mobile

import java.net.URI

/**
 * A station address is deliberately transport-only: scheme, host and port.
 * Paths and query strings are ignored because the OpenStation UI lives at the
 * server root. Keeping this class free of Android dependencies makes it easy
 * to unit-test and to reuse from future native screens.
 */
data class StationAddress(
    val scheme: String,
    val host: String,
    val port: Int,
) {
    init {
        require(scheme == "http" || scheme == "https") { "unsupported scheme" }
        require(host.isNotBlank()) { "missing host" }
        require(port in 1..65535) { "invalid port" }
    }

    val authority: String
        get() = if (host.contains(':') && !host.startsWith("[")) "[$host]" else host

    val baseUrl: String
        get() {
            val isDefaultPort = (scheme == "http" && port == 80) ||
                (scheme == "https" && port == 443)
            return if (isDefaultPort) "$scheme://$authority" else "$scheme://$authority:$port"
        }

    val displayAddress: String
        get() = if (port == 80 && scheme == "http") authority
        else if (port == 443 && scheme == "https") authority
        else "$authority:$port"

    companion object {
        const val DEFAULT_PORT = 8080

        /**
         * Accepts all common user inputs:
         *   192.168.0.72
         *   192.168.0.72:8080
         *   station-max.local
         *   http://station-max.local:8080/
         *   https://[fe80::1]:8080
         */
        fun parse(
            rawInput: String,
            fallbackPort: Int? = null,
            defaultScheme: String = "http",
        ): StationAddress {
            val raw = rawInput.trim()
            require(raw.isNotEmpty()) { "empty" }

            val withScheme = if (raw.contains("://")) raw else "$defaultScheme://$raw"
            val uri = try {
                URI(withScheme)
            } catch (e: Exception) {
                throw IllegalArgumentException("invalid address", e)
            }

            val scheme = (uri.scheme ?: defaultScheme).lowercase()
            require(scheme == "http" || scheme == "https") { "unsupported scheme" }

            val host = (uri.host ?: throw IllegalArgumentException("missing host"))
                .removePrefix("[")
                .removeSuffix("]")
                .trim()
            require(host.isNotEmpty()) { "missing host" }
            require(!host.any { it.isWhitespace() }) { "invalid host" }
            require(!host.contains('/')) { "invalid host" }

            val port = when {
                uri.port != -1 -> uri.port
                fallbackPort != null && fallbackPort > 0 -> fallbackPort
                scheme == "https" -> 443
                else -> 80
            }
            require(port in 1..65535) { "invalid port" }

            return StationAddress(scheme, host, port)
        }
    }
}
