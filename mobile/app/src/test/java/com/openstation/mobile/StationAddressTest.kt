package com.openstation.mobile

import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Test

class StationAddressTest {

    @Test
    fun parsesBareIpv4WithDefaultStationPort() {
        val address = StationAddress.parse("192.168.0.72", 8080)
        assertEquals("http", address.scheme)
        assertEquals("192.168.0.72", address.host)
        assertEquals(8080, address.port)
        assertEquals("http://192.168.0.72:8080", address.baseUrl)
    }

    @Test
    fun explicitPortWinsOverFallback() {
        val address = StationAddress.parse("192.168.0.72:9090", 8080)
        assertEquals(9090, address.port)
        assertEquals("http://192.168.0.72:9090", address.baseUrl)
    }

    @Test
    fun parsesMdnsHostname() {
        val address = StationAddress.parse("station-max.local", 8080)
        assertEquals("station-max.local", address.host)
        assertEquals("http://station-max.local:8080", address.baseUrl)
    }

    @Test
    fun fullUrlIsAcceptedAndPathIsIgnored() {
        val address = StationAddress.parse("http://station-max.local:8080/api/status", 8080)
        assertEquals("station-max.local", address.host)
        assertEquals(8080, address.port)
        assertEquals("http://station-max.local:8080", address.baseUrl)
    }

    @Test
    fun ipv6IsNormalizedAndBracketed() {
        val address = StationAddress.parse("https://[fe80::1]:8080", 8080)
        assertEquals("fe80::1", address.host)
        assertEquals("[fe80::1]", address.authority)
        assertEquals("https://[fe80::1]:8080", address.baseUrl)
    }

    @Test
    fun httpsWithoutPortUsesSchemeDefaultWhenNoFallback() {
        val address = StationAddress.parse("https://example.local", null)
        assertEquals(443, address.port)
        assertEquals("https://example.local", address.baseUrl)
    }

    @Test
    fun httpPort80IsHiddenFromBaseUrl() {
        val address = StationAddress.parse("http://example.local:80", 8080)
        assertEquals(80, address.port)
        assertEquals("http://example.local", address.baseUrl)
    }

    @Test
    fun emptyInputIsRejected() {
        assertThrows(IllegalArgumentException::class.java) {
            StationAddress.parse("   ", 8080)
        }
    }

    @Test
    fun unsupportedSchemeIsRejected() {
        assertThrows(IllegalArgumentException::class.java) {
            StationAddress.parse("ftp://example.local", 8080)
        }
    }

    @Test
    fun zeroPortIsRejected() {
        assertThrows(IllegalArgumentException::class.java) {
            StationAddress.parse("example.local:0", 8080)
        }
    }

    @Test
    fun invalidPortIsRejected() {
        assertThrows(IllegalArgumentException::class.java) {
            StationAddress.parse("http://example.local:not-a-port", 8080)
        }
    }
}
