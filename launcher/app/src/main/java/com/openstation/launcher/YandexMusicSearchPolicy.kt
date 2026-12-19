package com.openstation.launcher

import kotlin.math.ln

internal data class RankedTrackCandidate(
    val track: YmTrack,
    val isBestTrack: Boolean = false,
    val isUgc: Boolean = false,
    val likesCount: Int = 0,
    val originalIndex: Int = 0
)

internal object YandexMusicSearchPolicy {
    private val FILLER_WORDS = setOf(
        "включи", "поставь", "запусти", "найди", "сыграй", "играй", "слушать",
        "трек", "песню", "песня", "песни", "композицию", "композиция", "музыку", "музыка",
        "альбом", "album", "плейлист", "playlist", "подборку", "подборка",
        "группу", "группы", "исполнителя", "пожалуйста", "алиса", "мне"
    )

    private val LIKED_PHRASES = setOf(
        "избранное", "избранные", "избранный", "избранном",
        "мои лайки", "лайки", "лайкнутые", "понравившиеся",
        "понравившиеся треки", "понравившиеся песни",
        "любимые", "любимые треки", "любимые песни", "любимая музыка",
        "мне нравится", "моя коллекция", "мои любимые"
    )

    private val COVER_MARKERS = listOf(
        "cover", "кавер", "tribute", "трибьют", "8-bit", "8 bit", "8bit",
        "lullaby", "колыбельная", "piano version", "на пианино", "acoustic version",
        "parody", "пародия", "ai cover"
    )

    private val KARAOKE_MARKERS = listOf(
        "karaoke", "караоке", "instrumental", "инструментал", "минус", "minus", "backing track"
    )

    private val REMIX_MARKERS = listOf(
        "remix", "ремикс", "nightcore", "sped up", "speed up", "slowed", "reverb",
        "bass boosted", "bassboost", "mashup", "мэшап", "hardstyle", "phonk edit",
        "vip mix", "club mix", "radio edit", "extended mix"
    )

    private val LIVE_MARKERS = listOf(
        "live", "концерт", "акустика на", "unplugged"
    )

    fun normalize(raw: String): String =
        raw.lowercase()
            .replace('ё', 'е')
            .replace(Regex("""[«»"'`.,!?()\[\]{}:;/\\—–\-_+]+"""), " ")
            .replace(Regex("""\s+"""), " ")
            .trim()

    fun tokenize(raw: String): List<String> =
        normalize(raw).split(' ').filter { it.isNotBlank() }

    fun cleanQueryTokens(rawQuery: String): List<String> =
        tokenize(rawQuery).filter { it !in FILLER_WORDS }

    fun isLikedTracksQuery(rawQuery: String, hintTitle: String = "", hintArtist: String = ""): Boolean {
        if (hintTitle.isNotBlank() || hintArtist.isNotBlank()) return false
        val norm = normalize(rawQuery)
        if (norm.isEmpty()) return false
        if (norm in LIKED_PHRASES) return true
        val stripped = cleanQueryTokens(rawQuery).joinToString(" ")
        return stripped.isNotEmpty() && stripped in LIKED_PHRASES
    }

    // Only the generic request implies a collection. Preserve an explicitly
    // requested artist, song, album or personal playlist, even with a similar name.
    fun wantsKidsPlaylist(rawQuery: String, hintTitle: String = "", hintArtist: String = ""): Boolean {
        if (hintTitle.isNotBlank() || hintArtist.isNotBlank()) return false
        val words = tokenize(rawQuery).filterNot {
            it in setOf("включи", "поставь", "запусти", "сыграй", "алиса", "мне", "пожалуйста", "подборку", "плейлист")
        }
        return words.joinToString(" ") in setOf(
            "детская музыка", "детскую музыку", "музыка для детей", "музыку для детей",
            "детские песни", "детские песенки", "песни для детей", "песенки для детей",
            "детской музыки", "детских песен"
        )
    }

    fun kidsPlaylistScore(title: String, editorial: Boolean): Int {
        val name = normalize(title)
        val match = when {
            name in setOf("детская музыка", "детские песни", "музыка для детей", "песни для детей") -> 3
            name.startsWith("детские песни ") || name.startsWith("детские песенки ") ||
                name.startsWith("детская музыка ") || name.startsWith("музыка для детей ") -> 2
            name.endsWith(" для детей") || name.endsWith(" для малышей") -> 1
            else -> return 0
        }
        return match + if (editorial) 4 else 0
    }

    private fun stripVersionSuffix(rawTitle: String): Pair<String, String> {
        val m = Regex("""^(.*?)(?:\s*[\(\[]([^\)\]]+)[\)\]]|\s+-\s+(.+))$""").find(rawTitle.trim())
        if (m == null) return rawTitle.trim() to ""
        val base = m.groupValues[1].trim()
        val tail = (m.groupValues[2].ifBlank { m.groupValues[3] }).trim()
        return if (base.isNotEmpty()) base to tail else rawTitle.trim() to ""
    }

    private fun containsMarker(hay: String, markers: List<String>): Boolean {
        val normHay = " " + normalize(hay) + " "
        return markers.any { marker ->
            val nm = normalize(marker)
            normHay.contains(" $nm ")
        }
    }

    private fun tokenMatchesWordList(queryTok: String, words: List<String>): Boolean {
        if (words.any { it == queryTok }) return true
        if (queryTok.length >= 4) {
            return words.any { w ->
                w.length >= 4 && (w.startsWith(queryTok) || queryTok.startsWith(w))
            }
        }
        return false
    }

    fun buildStructuredQuery(query: String, hintTitle: String, hintArtist: String): String {
        val q = query.trim()
        if (q.isNotEmpty()) return q
        return listOf(hintArtist.trim(), hintTitle.trim()).filter { it.isNotEmpty() }.joinToString(" ")
    }

    fun rankCandidates(
        candidates: List<RankedTrackCandidate>,
        rawQuery: String,
        hintTitle: String = "",
        hintArtist: String = ""
    ): List<YmTrack> {
        if (candidates.size <= 1) return candidates.map { it.track }

        val fullQueryNorm = normalize(listOf(rawQuery, hintArtist, hintTitle).filter { it.isNotBlank() }.joinToString(" "))
        val qTokens = cleanQueryTokens(
            rawQuery.ifBlank { listOf(hintArtist, hintTitle).filter { it.isNotBlank() }.joinToString(" ") }
        ).distinct()
        val titleTokens = cleanQueryTokens(hintTitle).distinct()
        val artistTokens = cleanQueryTokens(hintArtist).distinct()

        val wantsCover = containsMarker(fullQueryNorm, listOf("cover", "кавер", "трибьют", "tribute"))
        val wantsKaraoke = containsMarker(fullQueryNorm, KARAOKE_MARKERS)
        val wantsRemix = containsMarker(fullQueryNorm, REMIX_MARKERS)
        val wantsLive = containsMarker(fullQueryNorm, LIVE_MARKERS)

        val scored = candidates.map { c ->
            val tr = c.track
            val (baseTitleRaw, suffixRaw) = stripVersionSuffix(tr.title)
            val normBaseTitle = normalize(baseTitleRaw)
            val normFullTitle = normalize(tr.title)
            val normArtists = normalize(tr.artists)

            val baseTitleWords = normBaseTitle.split(' ').filter { it.isNotBlank() }
            val fullTitleWords = normFullTitle.split(' ').filter { it.isNotBlank() }
            val artistWords = normArtists.split(' ').filter { it.isNotBlank() }

            var score = 0

            // Exact & structured artist / track title matching
            val normHintTitle = normalize(hintTitle)
            val normHintArtist = normalize(hintArtist)
            var matchedArtistHint = false
            var matchedTitleHint = false

            if (normHintArtist.isNotEmpty()) {
                when {
                    normArtists == normHintArtist -> {
                        score += 550
                        matchedArtistHint = true
                    }
                    artistTokens.isNotEmpty() && artistTokens.all { tokenMatchesWordList(it, artistWords) } -> {
                        score += 420
                        matchedArtistHint = true
                    }
                    else -> {
                        val hits = artistTokens.count { tokenMatchesWordList(it, artistWords) }
                        if (hits > 0) score += hits * 110 else score -= 350
                    }
                }
            }

            if (normHintTitle.isNotEmpty()) {
                when {
                    normBaseTitle == normHintTitle || normFullTitle == normHintTitle -> {
                        score += 600
                        matchedTitleHint = true
                    }
                    titleTokens.isNotEmpty() && titleTokens.all { tokenMatchesWordList(it, baseTitleWords) } -> {
                        score += 400
                        matchedTitleHint = true
                    }
                    titleTokens.isNotEmpty() && titleTokens.all { tokenMatchesWordList(it, fullTitleWords) } -> {
                        score += 320
                        matchedTitleHint = true
                    }
                    else -> {
                        val hits = titleTokens.count { tokenMatchesWordList(it, fullTitleWords) }
                        if (hits > 0) score += hits * 100 else score -= 400
                    }
                }
            }

            if (matchedArtistHint && matchedTitleHint) score += 350

            // Unstructured multi-token coverage across title & artist
            var titleMatchedCount = 0
            var artistMatchedCount = 0
            var totalUniqueMatched = 0
            for (tok in qTokens) {
                val inTitle = tokenMatchesWordList(tok, baseTitleWords) || tokenMatchesWordList(tok, fullTitleWords)
                val inArtist = tokenMatchesWordList(tok, artistWords)
                if (inTitle) {
                    titleMatchedCount++
                    score += if (tokenMatchesWordList(tok, baseTitleWords)) 130 else 80
                }
                if (inArtist) {
                    artistMatchedCount++
                    score += 120
                }
                if (inTitle || inArtist) totalUniqueMatched++
            }
            if (qTokens.size >= 2) {
                if (totalUniqueMatched == qTokens.size) score += 280
                if (titleMatchedCount > 0 && artistMatchedCount > 0) score += 240
                if (totalUniqueMatched == 0) score -= 600
            } else if (qTokens.size == 1) {
                val only = qTokens[0]
                if (normBaseTitle == only) score += 260
                if (normArtists == only) score += 220
                if (totalUniqueMatched == 0) score -= 450
            }

            // Prefer official catalog tracks over UGC user uploads
            if (c.isUgc) score -= 420 else score += 200

            // Best-result boost only if track actually matches the request
            if (c.isBestTrack && totalUniqueMatched > 0) score += 60

            // Penalize covers, karaoke, remixes, live versions unless explicitly requested
            val combinedTitleAndTail = "${tr.title} ${tr.album} $suffixRaw"
            if (!wantsCover && containsMarker(combinedTitleAndTail, COVER_MARKERS)) score -= 520
            if (!wantsKaraoke && containsMarker(combinedTitleAndTail, KARAOKE_MARKERS)) score -= 480
            if (!wantsRemix && containsMarker(combinedTitleAndTail, REMIX_MARKERS)) score -= 320
            if (!wantsLive && containsMarker(combinedTitleAndTail, LIVE_MARKERS)) score -= 90

            // Popularity tie-breaker from Yandex Music likesCount
            if (c.likesCount > 0) {
                score += (ln(1.0 + c.likesCount.toDouble()) * 14.0).toInt().coerceIn(0, 180)
            }

            Triple(score, -c.originalIndex, tr)
        }

        return scored
            .sortedWith(compareByDescending<Triple<Int, Int, YmTrack>> { it.first }.thenByDescending { it.second })
            .map { it.third }
    }
}
