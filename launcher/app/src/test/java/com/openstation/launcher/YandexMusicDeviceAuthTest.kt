package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class YandexMusicDeviceAuthTest {
    @Test
    fun parsesValidDeviceCodePayload() {
        val raw = """
            {
              "device_code": "dab03b36fd224b5d8b71a9ba217371ad",
              "expires_in": 300,
              "interval": 5,
              "user_code": "c2b6z45y",
              "verification_url": "https://ya.ru/device"
            }
        """.trimIndent()
        val parsed = YandexMusicApi.parseDeviceCodeJson(raw)!!
        assertEquals("dab03b36fd224b5d8b71a9ba217371ad", parsed.deviceCode)
        assertEquals("c2b6z45y", parsed.userCode)
        assertEquals("https://ya.ru/device", parsed.verificationUrl)
        assertEquals(5, parsed.intervalSec)
        assertEquals(300, parsed.expiresInSec)
    }

    @Test
    fun rejectsMalformedOrIncompleteDeviceCode() {
        assertNull(YandexMusicApi.parseDeviceCodeJson(""))
        assertNull(YandexMusicApi.parseDeviceCodeJson("""{"device_code":"abc"}"""))
    }

    @Test
    fun classifiesDeviceTokenPollingStates() {
        assertTrue(
            YandexMusicApi.classifyDeviceTokenResponse(
                400,
                """{"error":"authorization_pending"}"""
            ) is YandexMusicApi.DevicePollResult.Pending
        )
        assertTrue(
            YandexMusicApi.classifyDeviceTokenResponse(
                400,
                """{"error":"slow_down"}"""
            ) is YandexMusicApi.DevicePollResult.SlowDown
        )
        assertTrue(
            YandexMusicApi.classifyDeviceTokenResponse(
                400,
                """{"error":"expired_token"}"""
            ) is YandexMusicApi.DevicePollResult.Expired
        )
        val ok = YandexMusicApi.classifyDeviceTokenResponse(
            200,
            """{"token_type":"bearer","access_token":"y0_AgAAAAExampleToken"}"""
        )
        assertTrue(ok is YandexMusicApi.DevicePollResult.Authorized)
        assertEquals("y0_AgAAAAExampleToken", (ok as YandexMusicApi.DevicePollResult.Authorized).accessToken)
    }
}
