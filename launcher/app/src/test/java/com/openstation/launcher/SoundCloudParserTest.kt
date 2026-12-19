package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class SoundCloudParserTest {

    @Test
    fun resolveUrlHandlesAbsoluteRelativeAndProtocolRelative() {
        val base = "https://cf-hls-media.sndcdn.com/playlist/abc/playlist.m3u8?Policy=xyz"
        assertEquals(
            "https://cdn.example.com/init.mp4",
            SoundCloudStreamProxy.resolveUrl(base, "https://cdn.example.com/init.mp4")
        )
        assertEquals(
            "https://edge.sndcdn.com/seg0.m4s",
            SoundCloudStreamProxy.resolveUrl(base, "//edge.sndcdn.com/seg0.m4s")
        )
        assertEquals(
            "https://cf-hls-media.sndcdn.com/media/init.mp4",
            SoundCloudStreamProxy.resolveUrl(base, "/media/init.mp4")
        )
        assertEquals(
            "https://cf-hls-media.sndcdn.com/playlist/abc/seg_000.m4s",
            SoundCloudStreamProxy.resolveUrl(base, "seg_000.m4s")
        )
    }

    @Test
    fun parseAndRewriteFmp4HlsPlaylist() {
        val url = "https://cf-hls-media.sndcdn.com/playlist/12345/media.m3u8"
        val m3u8 = """
            #EXTM3U
            #EXT-X-VERSION:7
            #EXT-X-TARGETDURATION:10
            #EXT-X-MEDIA-SEQUENCE:0
            #EXT-X-PLAYLIST-TYPE:VOD
            #EXT-X-MAP:URI="https://cf-hls-media.sndcdn.com/media/0/0/init.mp4?tok=1"
            #EXTINF:9.984,
            https://cf-hls-media.sndcdn.com/media/0/160000/seg0.m4s?tok=1
            #EXTINF:10.007,
            seg1.m4s?tok=2
            #EXT-X-ENDLIST
        """.trimIndent()

        val parsed = SoundCloudStreamProxy.parseM3u8(url, m3u8)
        assertFalse(parsed.isMaster)
        assertTrue(parsed.isVod)
        assertEquals(10, parsed.targetDurationSec)
        assertEquals("https://cf-hls-media.sndcdn.com/media/0/0/init.mp4?tok=1", parsed.mapUri)
        assertEquals(2, parsed.segments.size)
        assertEquals("https://cf-hls-media.sndcdn.com/media/0/160000/seg0.m4s?tok=1", parsed.segments[0].uri)
        assertEquals("https://cf-hls-media.sndcdn.com/playlist/12345/seg1.m4s?tok=2", parsed.segments[1].uri)
        assertEquals(9.984, parsed.segments[0].durationSec, 0.001)

        val rewritten = SoundCloudStreamProxy.rewriteM3u8(parsed, "http://127.0.0.1:44123", "tok99")
        assertTrue(rewritten.contains("#EXT-X-MAP:URI=\"http://127.0.0.1:44123/seg/tok99/map\""))
        assertTrue(rewritten.contains("http://127.0.0.1:44123/seg/tok99/0"))
        assertTrue(rewritten.contains("http://127.0.0.1:44123/seg/tok99/1"))
        assertTrue(rewritten.contains("#EXT-X-ENDLIST"))
    }

    @Test
    fun masterPlaylistPrefersAacOverOpus() {
        val url = "https://cf-hls-media.sndcdn.com/master.m3u8"
        val master = """
            #EXTM3U
            #EXT-X-STREAM-INF:BANDWIDTH=128000,CODECS="opus"
            opus/playlist.m3u8
            #EXT-X-STREAM-INF:BANDWIDTH=96000,CODECS="mp4a.40.2"
            aac/playlist.m3u8
        """.trimIndent()

        val parsed = SoundCloudStreamProxy.parseM3u8(url, master)
        assertTrue(parsed.isMaster)
        assertEquals("https://cf-hls-media.sndcdn.com/aac/playlist.m3u8", parsed.variantUrl)
    }

    @Test
    fun ignoresAverageBandwidthAndParsesAes128Key() {
        assertEquals("256000", SoundCloudStreamProxy.extractQuotedAttr("""#EXT-X-STREAM-INF:AVERAGE-BANDWIDTH=96000,BANDWIDTH=256000""", "BANDWIDTH"))
        val media = SoundCloudStreamProxy.parseM3u8(
            "https://cdn.sndcdn.com/pl.m3u8",
            """
            #EXTM3U
            #EXT-X-KEY:METHOD=AES-128,URI="seg.key",IV=0x000102030405060708090a0b0c0d0e0f
            #EXTINF:8.0,
            seg0.ts
            """.trimIndent()
        )
        assertEquals("AES-128", media.segments[0].keyMethod)
        assertEquals("https://cdn.sndcdn.com/seg.key", media.segments[0].keyUri)
        assertFalse(media.hasUnsupportedKey)
    }

    @Test
    fun parsesTrackQueueAndResolveResponsesSafely() {
        val resolveJson = """
            {"ok":true,"streamUrl":"https://cf-media.sndcdn.com/abc.128.mp3","protocol":"progressive","mimeType":"audio/mpeg","snip":false,"track":{"id":"777","title":"IgnoredNested"}}
        """.trimIndent()
        val resolved = SoundCloudStreamProxy.parseResolveJson(resolveJson)
        assertNotNull(resolved)
        assertEquals("https://cf-media.sndcdn.com/abc.128.mp3", resolved!!.streamUrl)
        assertEquals("progressive", resolved.protocol)
        assertEquals("audio/mpeg", resolved.mimeType)
        assertFalse(resolved.isSnip)

        assertNull(SoundCloudStreamProxy.parseResolveJson("""{"ok":false,"error":"Go+ DRM"}"""))

        val queueJson = """
            [
              {"id":"101","kind":"track","title":"Ночной город","artist":"Miyagi","durationMs":195000,"artworkUrl":"https://i1.sndcdn.com/a.jpg","playable":true,"drmProtected":false,"liked":true},
              {"id":"202","kind":"track","title":"Locked Track","artist":"Artist","durationMs":210000,"playable":false,"drmProtected":true,"liked":false}
            ]
        """.trimIndent()
        val queue = SoundCloudStreamProxy.parseQueueJson(queueJson)
        assertEquals(2, queue.size)
        assertEquals("101", queue[0].id)
        assertEquals("Ночной город", queue[0].title)
        assertTrue(queue[0].playable)
        assertTrue(queue[0].liked)
        assertFalse(queue[1].playable)
        assertTrue(queue[1].drmProtected)
    }
}
