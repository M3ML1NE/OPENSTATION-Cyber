package com.openstation.launcher

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test

class SoundCloudFmp4Test {

    @Test
    fun fragmentReadsAcrossInitAndMediaBoundariesSafely() {
        val init = byteArrayOf(1, 2, 3, 4)
        val media = byteArrayOf(10, 20, 30, 40, 50)
        val fragment = SoundCloudFragment(init, media)
        assertEquals(9L, fragment.size)

        val cross = ByteArray(6)
        assertEquals(6, fragment.readAt(2, cross, 0, 6))
        assertArrayEquals(byteArrayOf(3, 4, 10, 20, 30, 40), cross)

        val tail = ByteArray(8)
        assertEquals(2, fragment.readAt(7, tail, 3, 5))
        assertArrayEquals(byteArrayOf(0, 0, 0, 40, 50, 0, 0, 0), tail)

        assertEquals(0, fragment.readAt(0, tail, 0, 0))
        assertEquals(-1, fragment.readAt(9, tail, 0, 1))
        assertEquals(-1, fragment.readAt(Long.MAX_VALUE - 1, tail, 0, 4))
        assertEquals(-1, fragment.readAt(-1, tail, 0, 1))
        assertEquals(-1, fragment.readAt(0, tail, tail.size, 1))

        assertThrows(IllegalArgumentException::class.java) { SoundCloudFragment(ByteArray(0), media) }
        assertThrows(IllegalArgumentException::class.java) { SoundCloudFragment(init, ByteArray(0)) }
    }

    @Test
    fun timelinePreservesExtinfPrecisionAndSeeksToContainingFragment() {
        val timeline = SoundCloudTimeline(listOf(9.984, 10.007, 5.5))
        assertEquals(3, timeline.count)
        assertEquals(25_491L, timeline.durationMs)
        assertEquals(0L, timeline.startUs(0))
        assertEquals(9_984_000L, timeline.startUs(1))
        assertEquals(19_991_000L, timeline.startUs(2))
        assertEquals(25_491_000L, timeline.startUs(3))

        assertEquals(0, timeline.segmentAt(-100))
        assertEquals(0, timeline.segmentAt(0))
        assertEquals(0, timeline.segmentAt(9_983))
        assertEquals(1, timeline.segmentAt(9_984))
        assertEquals(1, timeline.segmentAt(19_990))
        assertEquals(2, timeline.segmentAt(19_991))
        assertEquals(2, timeline.segmentAt(99_999))

        assertThrows(IllegalArgumentException::class.java) { SoundCloudTimeline(emptyList()) }
        assertThrows(IllegalArgumentException::class.java) { SoundCloudTimeline(listOf(0.0)) }
        assertThrows(IllegalArgumentException::class.java) { SoundCloudTimeline(listOf(Double.NaN)) }
    }

    @Test
    fun parserHandlesByteRangeContinuationAndRejectsMapChangesOrOverflow() {
        val url = "https://cf-hls-media.sndcdn.com/pl/media.m3u8"
        val playlist = SoundCloudStreamProxy.parseM3u8(
            url,
            """
            #EXTM3U
            #EXT-X-VERSION:7
            #EXT-X-TARGETDURATION:10
            #EXT-X-MAP:URI="track.mp4",BYTERANGE="720@0"
            #EXTINF:9.5,
            #EXT-X-BYTERANGE:1000@720
            track.mp4
            #EXTINF:9.5,
            #EXT-X-BYTERANGE:1500
            track.mp4
            #EXT-X-ENDLIST
            """.trimIndent()
        )
        assertEquals("https://cf-hls-media.sndcdn.com/pl/track.mp4", playlist.mapUri)
        assertEquals("720@0", playlist.mapByteRange)
        assertEquals("1000@720", playlist.segments[0].byteRange)
        assertEquals("1500@1720", playlist.segments[1].byteRange)

        assertThrows(IllegalArgumentException::class.java) {
            SoundCloudStreamProxy.parseM3u8(
                url,
                """
                #EXTM3U
                #EXT-X-MAP:URI="a.mp4"
                #EXTINF:5.0,
                0.m4s
                #EXT-X-MAP:URI="b.mp4"
                #EXTINF:5.0,
                1.m4s
                """.trimIndent()
            )
        }

        assertThrows(IllegalArgumentException::class.java) {
            SoundCloudStreamProxy.parseM3u8(
                url,
                """
                #EXTM3U
                #EXT-X-BYTERANGE:10@${Long.MAX_VALUE - 5}
                #EXTINF:5.0,
                0.m4s
                """.trimIndent()
            )
        }

        assertTrue(SoundCloudStreamProxy.parseM3u8(url, "#EXTM3U\n#EXT-X-MAP:URI=\"init.mp4\"\n#EXTINF:4.0,\nseg0.m4s").mapUri != null)
    }
}
