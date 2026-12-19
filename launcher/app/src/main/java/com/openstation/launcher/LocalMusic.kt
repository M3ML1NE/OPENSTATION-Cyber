package com.openstation.launcher

import java.io.File

/** Only files below Android's shared Music directory, with no arbitrary URI input. */
internal object LocalMusic {
    private val extensions = setOf("mp3","ogg","flac","m4a","wav","aac","opus")
    private fun normalized(s: String) = s.lowercase().replace('ё','е')
        .replace(Regex("[^\\p{L}\\p{N}]+")," ").trim()

    fun find(directory: File, query: String): List<YmTrack> {
        val root = directory.canonicalFile
        if (!root.isDirectory || !root.canRead()) return emptyList()
        val words = normalized(query).split(' ').filter(String::isNotBlank)
        if (query.isNotBlank() && words.isEmpty()) return emptyList()
        val prefix = root.path + File.separator
        return root.walkTopDown().maxDepth(6).onEnter {
            it == root || (!it.name.startsWith('.') && it.canonicalFile == it.absoluteFile && it.path.startsWith(prefix))
        }.filter { f ->
            f.extension.lowercase() in extensions && !f.name.startsWith('.') && f.isFile &&
                f.canRead() && f.canonicalFile == f.absoluteFile && f.path.startsWith(prefix)
        }.filter { f ->
            val title = normalized(f.relativeTo(root).path.substringBeforeLast('.'))
            words.all { title.contains(it) }
        }.take(500).sortedBy { it.path.lowercase() }.mapIndexed { i, f ->
            val id = "local-$i"
            val folder = if (f.parentFile == root) "На станции" else f.parentFile?.name.orEmpty()
            YmTrack(id, id, f.nameWithoutExtension, folder, "Music", "", "", 0L, localPath = f.path)
        }.toList()
    }
}
