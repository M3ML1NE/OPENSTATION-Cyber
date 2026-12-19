package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Test

class YandexMusicShuffleTest {

    private fun mkTrack(id: String, liked: Boolean = false) = YmTrack(
        id = id,
        realId = id,
        title = "Track $id",
        artists = "Artist",
        album = "Album",
        albumId = "1",
        coverUri = "",
        durationMs = 180_000L,
        liked = liked
    )

    @Test
    fun waveRefillFiltersDuplicatesAndPreservesAppendedSongsOnRestore() {
        val original = listOf(mkTrack("a"), mkTrack("b"))
        val (mixed, index) = YandexMusicPlayer.shuffleQueuePreservingAnchor(original, 1)
        val batch = listOf(mkTrack("a"), mkTrack("c"), mkTrack("c"), mkTrack("d"))
        val added = YandexMusicPlayer.newWaveTracks(mixed, index, batch)
        assertEquals(listOf("c", "d"), added.map { it.id })
        val (restored, position) = YandexMusicPlayer.restoreQueuePreservingTrack(
            original + added, mixed + added.reversed(), "d"
        )
        assertEquals(listOf("a", "b", "c", "d"), restored.map { it.id })
        assertEquals(3, position)
    }

    @Test
    fun shufflePreservesAnchorAtZeroAndAllTracks() {
        val original = (1..8).map { mkTrack("t$it") }
        val (shuffled, idx) = YandexMusicPlayer.shuffleQueuePreservingAnchor(original, anchorIndex = 3)
        assertEquals(0, idx)
        assertEquals("t4", shuffled[0].id)
        assertEquals(original.map { it.id }.toSet(), shuffled.map { it.id }.toSet())
        assertEquals(original.size, shuffled.size)
    }

    @Test
    fun restoreUnshuffledQueuePreservesCurrentTrackAndUpdatedLikes() {
        val original = listOf(mkTrack("a", false), mkTrack("b", false), mkTrack("c", false))
        val (shuffled, _) = YandexMusicPlayer.shuffleQueuePreservingAnchor(original, anchorIndex = 1)
        val mutatedShuffled = shuffled.map { if (it.id == "c") it.copy(liked = true) else it }

        val (restored, restoredIdx) = YandexMusicPlayer.restoreQueuePreservingTrack(
            original,
            mutatedShuffled,
            currentTrackId = "b"
        )
        assertEquals(1, restoredIdx)
        assertEquals(listOf("a", "b", "c"), restored.map { it.id })
        assertEquals(true, restored[2].liked)
    }
}
