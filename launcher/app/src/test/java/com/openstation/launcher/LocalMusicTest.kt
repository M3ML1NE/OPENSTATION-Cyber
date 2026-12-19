package com.openstation.launcher

import java.nio.file.Files
import org.junit.Assert.*
import org.junit.Test
import org.junit.Rule
import org.junit.rules.TemporaryFolder

class LocalMusicTest {
    @get:Rule val temp = TemporaryFolder()

    @Test fun libraryIsConfinedAndSearchesAlbumAndFileNames() {
        val root = temp.newFolder("Music")
        val dir = root.resolve("Зелёный альбом").apply { mkdir() }
        dir.resolve("02 - Утро.FLAC").writeText("test")
        dir.resolve("01 - Ночь.mp3").writeText("test")
        root.resolve("01.jpg").writeText("test")
        root.resolve(".hidden.mp3").writeText("test")
        val other = temp.newFile("outside.wav")
        runCatching { Files.createSymbolicLink(root.resolve("escape.wav").toPath(),other.toPath()) }
        val tracks = LocalMusic.find(root,"")
        assertEquals(2,tracks.size)
        assertEquals("01 - Ночь", tracks.first().title)
        assertEquals("02 - Утро", LocalMusic.find(root,"утро зеленый").single().title)
        assertTrue(LocalMusic.find(root,"../").isEmpty())
        assertTrue(LocalMusic.find(root,"неизвестно").isEmpty())
        assertTrue(tracks.all { it.localPath != null && !it.id.contains("/") })
    }
}
