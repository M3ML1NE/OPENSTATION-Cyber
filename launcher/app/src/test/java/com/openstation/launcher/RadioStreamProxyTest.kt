package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.nio.charset.Charset

class RadioStreamProxyTest {

    @Test
    fun parsesIcyStreamTitleAndSplitsArtistTrack() {
        val raw = "StreamTitle='Depeche Mode - Enjoy the Silence';StreamUrl='https://example.org';"
        val parsed = RadioStreamProxy.parseIcyStreamTitle(raw)
        assertEquals("Depeche Mode - Enjoy the Silence", parsed)
        val (artist, title) = RadioStreamProxy.splitArtistAndTitle(parsed, "Наше Радио")
        assertEquals("Depeche Mode", artist)
        assertEquals("Enjoy the Silence", title)
    }

    @Test
    fun parsesCp1251IcyBytesCleanly() {
        val cp1251 = "StreamTitle='Кино — Группа крови';".toByteArray(Charset.forName("windows-1251"))
        val decoded = RadioStreamProxy.decodeIcyText(cp1251, cp1251.size)
        val title = RadioStreamProxy.parseIcyStreamTitle(decoded)
        assertEquals("Кино — Группа крови", title)
        val (artist, track) = RadioStreamProxy.splitArtistAndTitle(title, "Наше Радио")
        assertEquals("Кино", artist)
        assertEquals("Группа крови", track)
    }

    @Test
    fun extractsUrlsFromPlsAndM3uWhileLeavingHlsIntact() {
        val pls = "[playlist]\nNumberOfEntries=1\nFile1=https://stream.example.org/live.aac\nTitle1=Live"
        assertEquals(
            "https://stream.example.org/live.aac",
            RadioStreamProxy.extractStreamUrlFromPlaylist(pls, "https://example.org/listen.pls")
        )

        val m3u = "#EXTM3U\n#EXTINF:-1,Station\n/audio/main.mp3\n"
        assertEquals(
            "https://example.org/audio/main.mp3",
            RadioStreamProxy.extractStreamUrlFromPlaylist(m3u, "https://example.org/live.m3u")
        )

        val hls = "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=128000\nchunklist.m3u8"
        assertTrue(RadioStreamProxy.isHlsContent(hls))
        assertNull(RadioStreamProxy.extractStreamUrlFromPlaylist(hls, "https://example.org/playlist.m3u8"))
        assertTrue(RadioStreamProxy.isHlsUrl("https://example.org/20/playlist.m3u8?token=1"))
        assertFalse(RadioStreamProxy.isHlsUrl("https://example.org/stream.mp3"))
        assertTrue(RadioStreamProxy.isAacStream("https://example.org/rr_main96.aacp", ""))
        assertTrue(RadioStreamProxy.isAacStream("https://example.org/live", "audio/aacp; charset=utf-8"))
        assertFalse(RadioStreamProxy.isAacStream("https://example.org/live.mp3", "audio/mpeg"))
    }

    @Test
    fun parsesAdtsAacHeaderAndBuildsAudioSpecificConfig() {
        // Construct a valid 7-byte ADTS AAC-LC 44.1kHz stereo header, frameLen=128 (0x080)
        // Byte0: 0xFF, Byte1: 0xF1 (MPEG-4, layer 0, no CRC)
        // profileMinus1=1 (LC -> bits 7..6 = 01), freqIdx=4 (44100 -> bits 5..2 = 0100), chanCfg=2 -> Byte2 = 01010000 = 0x50
        // chanCfg=2 in bits 7..6 = 10 -> Byte3 = 0x80 | (frameLen >> 11) = 0x80
        // frameLen=128 = 0x080 -> Byte4 = (0x080 >> 3) = 0x10, Byte5 = ((0x080 & 7) << 5) | 0x1F = 0x1F, Byte6 = 0xFC
        val adts = byteArrayOf(
            0xFF.toByte(),
            0xF1.toByte(),
            0x50.toByte(),
            0x80.toByte(),
            0x10.toByte(),
            0x1F.toByte(),
            0xFC.toByte()
        )
        val hdr = AdtsAacStreamPlayer.parseAdtsHeader(adts, 0, adts.size)!!
        assertEquals(1, hdr.profileMinus1)
        assertEquals(4, hdr.freqIdx)
        assertEquals(44100, hdr.sampleRate)
        assertEquals(2, hdr.channelCount)
        assertEquals(7, hdr.headerSize)
        assertEquals(128, hdr.frameLength)

        val csd = AdtsAacStreamPlayer.buildAudioSpecificConfig(hdr.profileMinus1, hdr.freqIdx, hdr.channelCount)
        // AOT=2 (00010), freqIdx=4 (0100), ch=2 (0010) -> 00010_0100_0010_000 = 0x1210
        assertEquals(0x12.toByte(), csd[0])
        assertEquals(0x10.toByte(), csd[1])
    }
}
