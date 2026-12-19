package com.openstation.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class YandexMusicSearchPolicyTest {
    private fun tr(id: String, title: String, artists: String, album: String = "") = YmTrack(
        id = id,
        realId = id,
        title = title,
        artists = artists,
        album = album,
        albumId = "a$id",
        coverUri = "",
        durationMs = 200_000L
    )

    @Test
    fun likedQueryDetectionHandlesRussianVariants() {
        assertTrue(YandexMusicSearchPolicy.isLikedTracksQuery("избранное"))
        assertTrue(YandexMusicSearchPolicy.isLikedTracksQuery("включи плейлист избранное"))
        assertTrue(YandexMusicSearchPolicy.isLikedTracksQuery("поставь мои лайки"))
        assertTrue(YandexMusicSearchPolicy.isLikedTracksQuery("любимые треки"))
        assertFalse(YandexMusicSearchPolicy.isLikedTracksQuery("Любэ Конь"))
        assertFalse(YandexMusicSearchPolicy.isLikedTracksQuery("включи плейлист избранное", hintTitle = "Конь"))
    }

    @Test
    fun kidsMusicUsesOneCollectionUnlessASpecificRecordingWasRequested() {
        val policy = YandexMusicSearchPolicy
        for (request in listOf(
            "Алиса, включи детскую музыку!", "детская музыка", "песни для детей",
            "Поставь мне подборку детских песен", "музыку для детей"
        )) assertTrue(request, policy.wantsKidsPlaylist(request))
        for (request in listOf(
            "песню Детская музыка", "альбом Детская музыка", "мой плейлист Детская музыка",
            "детская музыка Моцарта", "детские песни на английском"
        )) assertFalse(request, policy.wantsKidsPlaylist(request))
        assertFalse(policy.wantsKidsPlaylist("Детская музыка", hintTitle = "Детская музыка"))
        assertFalse(policy.wantsKidsPlaylist("Детская музыка", hintArtist = "Исполнитель"))
        assertEquals(0, policy.kidsPlaylistScore("Недетская музыка", true))
        assertTrue(policy.kidsPlaylistScore("Детские песни из мультфильмов", true) >
            policy.kidsPlaylistScore("Детская музыка", false))
    }

    @Test
    fun ranksOriginalLubeHorseAboveCompilationAndCovers() {
        val sectorWrong = RankedTrackCandidate(
            track = tr("1", "Людмила", "Юрий Хой", "Сборник Русский Рок"),
            isBestTrack = false,
            isUgc = false,
            likesCount = 15000,
            originalIndex = 0
        )
        val ugcCover = RankedTrackCandidate(
            track = tr("2", "Конь (Cover)", "Неизвестный бард"),
            isBestTrack = true,
            isUgc = true,
            likesCount = 120,
            originalIndex = 1
        )
        val officialOriginal = RankedTrackCandidate(
            track = tr("3", "Конь", "Любэ", "Зона Любэ"),
            isBestTrack = false,
            isUgc = false,
            likesCount = 250000,
            originalIndex = 2
        )

        val ranked = YandexMusicSearchPolicy.rankCandidates(
            listOf(sectorWrong, ugcCover, officialOriginal),
            rawQuery = "группа Любэ, Конь",
            hintTitle = "Конь",
            hintArtist = "Любэ"
        )
        assertEquals("3", ranked.first().id)
        assertEquals("1", ranked.last().id)
    }

    @Test
    fun penalizesRemixAndKaraokeUnlessRequested() {
        val remix = RankedTrackCandidate(
            track = tr("10", "Звезда по имени Солнце (Phonk Remix)", "DJ Test"),
            isUgc = false,
            likesCount = 80000,
            originalIndex = 0
        )
        val orig = RankedTrackCandidate(
            track = tr("11", "Звезда по имени Солнце", "КИНО"),
            isUgc = false,
            likesCount = 90000,
            originalIndex = 1
        )

        val defaultRanked = YandexMusicSearchPolicy.rankCandidates(
            listOf(remix, orig),
            rawQuery = "Кино Звезда по имени Солнце"
        )
        assertEquals("11", defaultRanked.first().id)

        val remixRequested = YandexMusicSearchPolicy.rankCandidates(
            listOf(remix, orig),
            rawQuery = "Звезда по имени Солнце phonk remix"
        )
        assertEquals("10", remixRequested.first().id)
    }
}
