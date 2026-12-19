package com.openstation.launcher

import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioManager
import android.media.MediaMetadata
import android.media.MediaPlayer
import android.media.session.MediaSession
import android.media.session.PlaybackState
import android.os.Handler
import android.os.Looper
import android.os.PowerManager
import android.os.SystemClock
import android.util.Log
import org.json.JSONArray
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.atomic.AtomicLong

class SoundCloudPlayer(private val context: Context) {
    companion object {
        private const val TAG = "SoundCloudPlayer"
        private const val DAEMON_BASE = "http://127.0.0.1:8080"
    }

    private val audioManager = context.getSystemService(AudioManager::class.java)
    private val mainHandler = Handler(Looper.getMainLooper())
    private val worker = Executors.newSingleThreadExecutor()
    private val netPool = Executors.newCachedThreadPool()
    private val proxy = SoundCloudStreamProxy()

    private val lock = Any()
    private var mediaPlayer: MediaPlayer? = null
    private var fmp4Player: SoundCloudFmp4Player? = null
    private var activePrepared: SoundCloudStreamProxy.PreparedStream? = null
    private var activePreparedTrackId = ""
    private var mediaSession: MediaSession? = null
    private var focusRequest: AudioFocusRequest? = null

    @Volatile
    private var isPlaying = false
    fun isPlayingFast(): Boolean = isPlaying
    private var isPaused = false
    private var isBuffering = false
    private var pausedByTransientFocus = false
    private var assistantDucked = false
    private var focusDucked = false

    private val queue = ArrayList<SoundCloudStreamProxy.ScTrack>()
    private val seenIds = HashSet<String>()
    private var currentIndex = -1
    private var currentTrack: SoundCloudStreamProxy.ScTrack? = null
    private var sourceLabel = "SoundCloud"
    private var currentCodecLabel = ""
    private var currentAccount = YmAccount(loggedIn = false, login = "", fullName = "")
    private var lastError = ""
    private var lastReportedDurMs = 0L
    private var savedPausedPosMs = 0L
    private var savedPausedTrackId = ""
    private var consecutiveErrors = 0
    private var currentArtwork: Bitmap? = null
    private var currentArtworkTrackId = ""

    private val playGen = AtomicLong(0L)
    private val snapshotSeq = AtomicLong(1L)
    private var lastDaemonPushMs = 0L
    @Volatile private var released = false
    @Volatile private var yieldedToExternal = false
    @Volatile var onActivationRequested: (() -> Unit)? = null

    private val progressTicker = object : Runnable {
        override fun run() {
            if (released || yieldedToExternal) return
            val playingNow = synchronized(lock) { isPlaying && !isPaused }
            if (playingNow) {
                emitSnapshot(forceDaemon = false)
                mainHandler.postDelayed(this, 1000L)
            }
        }
    }

    private val focusListener = AudioManager.OnAudioFocusChangeListener { change ->
        when (change) {
            AudioManager.AUDIOFOCUS_LOSS -> {
                if (synchronized(lock) { isPlaying || isBuffering }) pause()
            }
            AudioManager.AUDIOFOCUS_LOSS_TRANSIENT -> {
                val wasActive = synchronized(lock) { (isPlaying || isBuffering) && !isPaused }
                if (wasActive) {
                    synchronized(lock) { pausedByTransientFocus = true }
                    pauseInternal(clearTransientFocus = false)
                }
            }
            AudioManager.AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK -> {
                synchronized(lock) {
                    focusDucked = true
                    applyVolumeLocked()
                }
            }
            AudioManager.AUDIOFOCUS_GAIN -> {
                val resumeAfter = synchronized(lock) {
                    focusDucked = false
                    val r = pausedByTransientFocus
                    pausedByTransientFocus = false
                    applyVolumeLocked()
                    r
                }
                if (resumeAfter) play()
            }
        }
    }

    init {
        setupMediaSession()
        proxy.onRefreshStreamUrl = { tid -> resolveTrackFromDaemon(tid).first?.streamUrl }
    }

    private fun setupMediaSession() {
        try {
            val ms = MediaSession(context, "OpenStationSoundCloud")
            ms.setCallback(object : MediaSession.Callback() {
                override fun onPlay() { play() }
                override fun onPause() { pause() }
                override fun onSkipToNext() { next() }
                override fun onSkipToPrevious() { prev() }
                override fun onFastForward() { next() }
                override fun onRewind() { prev() }
                override fun onStop() { stop() }
                override fun onSeekTo(pos: Long) { seekTo(pos) }
            }, mainHandler)
            @Suppress("DEPRECATION")
            ms.setFlags(
                MediaSession.FLAG_HANDLES_MEDIA_BUTTONS or
                    MediaSession.FLAG_HANDLES_TRANSPORT_CONTROLS
            )
            mediaSession = ms
        } catch (t: Throwable) {
            Log.w(TAG, "MediaSession init failed: ${t.message}")
        }
    }

    private fun submitWorker(task: () -> Unit) {
        if (released) return
        try {
            worker.submit { task() }
        } catch (_: RejectedExecutionException) {}
    }

    private fun submitNet(task: () -> Unit) {
        if (released) return
        try {
            netPool.submit { task() }
        } catch (_: RejectedExecutionException) {}
    }

    fun isActiveOwner(): Boolean = synchronized(lock) {
        !yieldedToExternal && (isPlaying || isPaused || isBuffering)
    }

    fun setDuck(ducked: Boolean) {
        synchronized(lock) {
            if (assistantDucked == ducked) return
            assistantDucked = ducked
            applyVolumeLocked()
        }
    }

    private fun currentGainLocked(): Float =
        (if (assistantDucked) 0.16f else 1.0f) * (if (focusDucked) 0.25f else 1.0f)

    private fun applyVolumeLocked() {
        val g = currentGainLocked()
        try {
            mediaPlayer?.setVolume(g, g)
        } catch (_: Throwable) {}
        try {
            fmp4Player?.setVolume(g)
        } catch (_: Throwable) {}
    }

    private fun currentPositionMsLocked(): Long = try {
        val fmp4 = fmp4Player
        val mp = mediaPlayer
        when {
            fmp4 != null && (isPlaying || isPaused) && !isBuffering -> fmp4.positionMs
            mp != null && (isPlaying || isPaused) && !isBuffering -> mp.currentPosition.toLong()
            isPaused && currentTrack?.id == savedPausedTrackId -> savedPausedPosMs
            else -> 0L
        }
    } catch (_: Throwable) {
        if (isPaused && currentTrack?.id == savedPausedTrackId) savedPausedPosMs else 0L
    }.coerceAtLeast(0L)

    private fun currentDurationMsLocked(): Long = try {
        val fmp4 = fmp4Player
        val mp = mediaPlayer
        val d = when {
            fmp4 != null && (isPlaying || isPaused) && !isBuffering -> fmp4.durationMs
            mp != null && (isPlaying || isPaused) && !isBuffering -> mp.duration.toLong()
            else -> 0L
        }
        if (d > 0L) d else maxOf(lastReportedDurMs, currentTrack?.durationMs ?: 0L)
    } catch (_: Throwable) {
        maxOf(lastReportedDurMs, currentTrack?.durationMs ?: 0L)
    }.coerceAtLeast(0L)

    private fun requestFocusLocked(): Boolean {
        return try {
            val attrs = AudioAttributes.Builder()
                .setUsage(AudioAttributes.USAGE_MEDIA)
                .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                .build()
            val req = focusRequest ?: AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
                .setAudioAttributes(attrs)
                .setAcceptsDelayedFocusGain(true)
                .setWillPauseWhenDucked(false)
                .setOnAudioFocusChangeListener(focusListener)
                .build().also { focusRequest = it }
            audioManager.requestAudioFocus(req) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED
        } catch (_: Throwable) {
            true
        }
    }

    private fun abandonFocusLocked() {
        try {
            focusRequest?.let { audioManager.abandonAudioFocusRequest(it) }
        } catch (_: Throwable) {}
    }

    fun playTracks(trackObj: JSONObject, queueArr: JSONArray?, label: String) {
        val target = jsonObjToTrack(trackObj) ?: return
        if (!target.playable) {
            synchronized(lock) {
                lastError = if (target.drmProtected) {
                    "Трек защищён DRM (SoundCloud Go+) и недоступен."
                } else {
                    "Трек SoundCloud недоступен для воспроизведения."
                }
            }
            emitSnapshot(forceDaemon = true)
            return
        }

        val parsedQueue = ArrayList<SoundCloudStreamProxy.ScTrack>()
        if (queueArr != null) {
            for (i in 0 until queueArr.length()) {
                val item = queueArr.optJSONObject(i) ?: continue
                val t = jsonObjToTrack(item) ?: continue
                if (t.playable && parsedQueue.none { it.id == t.id }) {
                    parsedQueue.add(t)
                }
            }
        }
        var targetIdx = parsedQueue.indexOfFirst { it.id == target.id }
        if (targetIdx < 0) {
            parsedQueue.add(0, target)
            targetIdx = 0
        }

        yieldedToExternal = false
        onActivationRequested?.invoke()

        submitWorker {
            synchronized(lock) {
                consecutiveErrors = 0
                queue.clear()
                queue.addAll(parsedQueue)
                seenIds.clear()
                parsedQueue.forEach { seenIds.add(it.id) }
                sourceLabel = label.ifBlank { "SoundCloud" }
                currentIndex = targetIdx
            }
            submitNet { refreshAccountFromDaemon() }
            startTrackAtLocked(targetIdx)
        }
    }

    private fun jsonObjToTrack(obj: JSONObject): SoundCloudStreamProxy.ScTrack? {
        val id = obj.optString("id", "").trim()
        if (id.isEmpty()) return null
        return SoundCloudStreamProxy.ScTrack(
            id = id,
            title = obj.optString("title", "SoundCloud").ifBlank { "SoundCloud" },
            artist = obj.optString("artist", "SoundCloud").ifBlank { "SoundCloud" },
            durationMs = obj.optLong("durationMs", 0L).coerceAtLeast(0L),
            artworkUrl = obj.optString("artworkUrl", ""),
            permalinkUrl = obj.optString("permalinkUrl", ""),
            playable = obj.optBoolean("playable", true),
            drmProtected = obj.optBoolean("drmProtected", false),
            liked = obj.optBoolean("liked", false)
        )
    }

    fun refreshAccountAsync() {
        submitNet {
            refreshAccountFromDaemon()
            emitSnapshot(forceDaemon = true)
        }
    }

    private fun refreshAccountFromDaemon() {
        try {
            val conn = (URL("$DAEMON_BASE/api/music/soundcloud/status").openConnection() as HttpURLConnection).apply {
                connectTimeout = 1200
                readTimeout = 3000
            }
            if (conn.responseCode == 200) {
                val raw = conn.inputStream.bufferedReader().use { it.readText() }
                val st = JSONObject(raw)
                val acct = YmAccount(
                    loggedIn = st.optBoolean("loggedIn", false),
                    login = st.optString("username", ""),
                    fullName = st.optString("fullName", st.optString("username", ""))
                )
                synchronized(lock) { currentAccount = acct }
            }
            conn.disconnect()
        } catch (_: Throwable) {}
    }

    private fun startTrackAtLocked(
        index: Int,
        resumeSeekMs: Long = 0L,
        prePrepared: SoundCloudStreamProxy.PreparedStream? = null,
        preCodecLabel: String = ""
    ) {
        val gen = playGen.incrementAndGet()
        stopTicker()
        val track: SoundCloudStreamProxy.ScTrack
        synchronized(lock) {
            if (index !in queue.indices) {
                isBuffering = false
                isPlaying = false
                emitSnapshot(forceDaemon = true)
                return
            }
            currentIndex = index
            track = queue[index]
            seenIds.add(track.id)
            currentTrack = track
            isPlaying = false
            isPaused = false
            isBuffering = true
            pausedByTransientFocus = false
            lastReportedDurMs = track.durationMs
            savedPausedPosMs = resumeSeekMs
            savedPausedTrackId = if (resumeSeekMs > 0) track.id else ""
            currentCodecLabel = preCodecLabel
            if (activePreparedTrackId != track.id || prePrepared == null) {
                activePrepared = prePrepared
                activePreparedTrackId = if (prePrepared != null) track.id else ""
            }
            if (currentArtworkTrackId != track.id) {
                currentArtwork = null
                currentArtworkTrackId = track.id
            }
            lastError = ""
            releaseMediaPlayerLocked()
            updateMediaSessionLocked()
        }
        emitSnapshot(forceDaemon = true)

        submitNet {
            if (released || playGen.get() != gen || yieldedToExternal) return@submitNet
            var prepared: SoundCloudStreamProxy.PreparedStream
            var codecLbl: String
            var hlsPlaylist: SoundCloudStreamProxy.HlsPlaylist? = null

            fun resolveAndRegister(): Boolean {
                val (resolved, errMsg) = resolveTrackFromDaemon(track.id)
                if (released || playGen.get() != gen || yieldedToExternal) return false
                if (resolved == null) {
                    handleTrackFailure(gen, track, errMsg ?: "Не удалось получить аудиопоток SoundCloud.")
                    return false
                }
                if (released || playGen.get() != gen || yieldedToExternal) return false
                val nextPrepared = synchronized(lock) {
                    if (released || playGen.get() != gen || yieldedToExternal) null
                    else proxy.registerStream(resolved.streamUrl, resolved.protocol, resolved.mimeType, trackId = track.id).also {
                        activePrepared = it
                        activePreparedTrackId = track.id
                    }
                } ?: return false
                prepared = nextPrepared
                codecLbl = when {
                    resolved.protocol == "progressive" -> "MP3"
                    resolved.mimeType.contains("mp4", ignoreCase = true) -> "AAC"
                    else -> "HLS"
                }
                return true
            }

            if (prePrepared != null) {
                prepared = prePrepared
                codecLbl = preCodecLabel
            } else {
                prepared = SoundCloudStreamProxy.PreparedStream("", "", false, "")
                codecLbl = ""
                if (!resolveAndRegister()) return@submitNet
            }

            if (prepared.isHls) {
                hlsPlaylist = proxy.playlist(prepared.token)
                if (hlsPlaylist == null && prePrepared != null) {
                    // Cached token may have been invalidated or expired while paused; re-resolve once.
                    if (!resolveAndRegister()) return@submitNet
                    if (prepared.isHls) hlsPlaylist = proxy.playlist(prepared.token)
                }
                if (released || playGen.get() != gen || yieldedToExternal) return@submitNet
                if (prepared.isHls && hlsPlaylist == null) {
                    handleTrackFailure(gen, track, "Не удалось загрузить плейлист SoundCloud.")
                    return@submitNet
                }
            }

            requestFocusLocked()

            val fmp4Playlist = hlsPlaylist?.takeIf { !it.mapUri.isNullOrBlank() && it.segments.isNotEmpty() }
            if (fmp4Playlist != null) {
                val durations = fmp4Playlist.segments.map { it.durationSec }
                val token = prepared.token
                synchronized(lock) {
                    if (released || playGen.get() != gen || yieldedToExternal) return@submitNet
                    currentCodecLabel = "AAC"
                    lateinit var fmp4: SoundCloudFmp4Player
                    fmp4 = SoundCloudFmp4Player(
                        context = context,
                        durationsSec = durations,
                        segment = { idx ->
                            if (released || playGen.get() != gen || yieldedToExternal) null
                            else proxy.segment(token, idx)
                        },
                        onPrepared = {
                            var ok = false
                            synchronized(lock) {
                                if (playGen.get() == gen && !released && !yieldedToExternal && fmp4Player === fmp4) {
                                    isBuffering = false
                                    isPlaying = true
                                    isPaused = false
                                    consecutiveErrors = 0
                                    lastReportedDurMs = maxOf(fmp4.durationMs, track.durationMs)
                                    savedPausedPosMs = 0L
                                    savedPausedTrackId = ""
                                    updateMediaSessionLocked()
                                    ok = true
                                }
                            }
                            if (ok) {
                                startTicker()
                                emitSnapshot(forceDaemon = true)
                                loadArtworkForMediaSession(track, gen)
                            }
                        },
                        onCompletion = {
                            val active = synchronized(lock) {
                                playGen.get() == gen && !released && !yieldedToExternal && fmp4Player === fmp4
                            }
                            if (active) advanceOrFetchRelated(gen, manualSkip = false)
                        },
                        onError = { message ->
                            val active = synchronized(lock) {
                                playGen.get() == gen && !released && !yieldedToExternal && fmp4Player === fmp4
                            }
                            if (active) handleTrackFailure(gen, track, message)
                        }
                    )
                    fmp4Player = fmp4
                    lastReportedDurMs = maxOf(fmp4.durationMs, track.durationMs)
                    fmp4.setVolume(currentGainLocked())
                    mainHandler.postDelayed({
                        if (playGen.get() != gen || released || yieldedToExternal) return@postDelayed
                        submitWorker {
                            val timedOut = synchronized(lock) {
                                playGen.get() == gen && isBuffering && !isPaused && fmp4Player === fmp4
                            }
                            if (timedOut) {
                                Log.w(TAG, "SoundCloud fMP4 prepare timeout for ${track.id}")
                                handleTrackFailure(gen, track, "Превышено время загрузки трека SoundCloud")
                            }
                        }
                    }, 24_000L)
                    try {
                        fmp4.start(resumeSeekMs)
                    } catch (t: Throwable) {
                        Log.w(TAG, "SoundCloud fMP4 start failed: ${t.message}")
                        handleTrackFailure(gen, track, t.message ?: "Ошибка запуска потока")
                    }
                }
                return@submitNet
            }

            val dataSourceUrl = prepared.playableUrl
            val finalCodecLabel = codecLbl

            synchronized(lock) {
                if (released || playGen.get() != gen || yieldedToExternal) return@submitNet
                currentCodecLabel = finalCodecLabel

                val mp = MediaPlayer()
                mediaPlayer = mp
                mp.setAudioAttributes(
                    AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_MEDIA)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                        .build()
                )
                mp.setWakeMode(context, PowerManager.PARTIAL_WAKE_LOCK)
                mp.setOnPreparedListener { readyMp ->
                    synchronized(lock) {
                        if (playGen.get() != gen || released || yieldedToExternal || mediaPlayer !== readyMp) {
                            try { readyMp.release() } catch (_: Throwable) {}
                            return@setOnPreparedListener
                        }
                        isBuffering = false
                        isPlaying = true
                        isPaused = false
                        consecutiveErrors = 0
                        val durMs = readyMp.duration.toLong().coerceAtLeast(track.durationMs)
                        lastReportedDurMs = durMs
                        if (resumeSeekMs > 0L) {
                            try {
                                val tgt = if (durMs > 1200L) resumeSeekMs.coerceIn(0L, durMs - 1000L) else resumeSeekMs
                                readyMp.seekTo(tgt.toInt())
                            } catch (_: Throwable) {}
                        } else {
                            savedPausedPosMs = 0L
                            savedPausedTrackId = ""
                        }
                        applyVolumeLocked()
                        readyMp.start()
                        updateMediaSessionLocked()
                    }
                    startTicker()
                    emitSnapshot(forceDaemon = true)
                    loadArtworkForMediaSession(track, gen)
                }
                mp.setOnCompletionListener { completed ->
                    synchronized(lock) {
                        if (playGen.get() != gen || released || yieldedToExternal || mediaPlayer !== completed) {
                            return@setOnCompletionListener
                        }
                    }
                    advanceOrFetchRelated(gen, manualSkip = false)
                }
                mp.setOnErrorListener { failedMp, what, extra ->
                    Log.w(TAG, "SoundCloud MediaPlayer error what=$what extra=$extra isHls=${prepared.isHls} id=${track.id}")
                    if (playGen.get() != gen || released || yieldedToExternal) return@setOnErrorListener true
                    submitWorker {
                        synchronized(lock) {
                            if (playGen.get() != gen || released || mediaPlayer !== failedMp) return@submitWorker
                        }
                        handleTrackFailure(gen, track, "Ошибка воспроизведения SoundCloud (код $what)")
                    }
                    true
                }
                mainHandler.postDelayed({
                    if (playGen.get() != gen || released || yieldedToExternal) return@postDelayed
                    submitWorker {
                        val timedOut = synchronized(lock) {
                            playGen.get() == gen && isBuffering && !isPaused && mediaPlayer === mp
                        }
                        if (timedOut) {
                            Log.w(TAG, "SoundCloud prepare timeout for ${track.id}, isHls=${prepared.isHls}")
                            handleTrackFailure(gen, track, "Превышено время загрузки трека SoundCloud")
                        }
                    }
                }, 24_000L)
                try {
                    mp.setDataSource(dataSourceUrl)
                    mp.prepareAsync()
                } catch (t: Throwable) {
                    Log.w(TAG, "SoundCloud setDataSource failed: ${t.message}")
                    handleTrackFailure(gen, track, t.message ?: "Ошибка запуска потока")
                }
            }
        }
    }

    private fun resolveTrackFromDaemon(trackId: String): Pair<SoundCloudStreamProxy.ScResolvedStream?, String?> {
        return try {
            val encoded = URLEncoder.encode(trackId, "UTF-8")
            val conn = (URL("$DAEMON_BASE/api/music/soundcloud/resolve?id=$encoded").openConnection() as HttpURLConnection).apply {
                connectTimeout = 5000
                readTimeout = 15000
            }
            val code = conn.responseCode
            val raw = (if (code < 400) conn.inputStream else conn.errorStream)
                ?.bufferedReader()?.use { it.readText() } ?: ""
            conn.disconnect()
            if (code != 200) {
                val msg = runCatching { JSONObject(raw).optString("error", "") }.getOrNull().orEmpty()
                return null to msg.ifBlank { null }
            }
            SoundCloudStreamProxy.parseResolveJson(raw) to null
        } catch (t: Throwable) {
            Log.w(TAG, "resolveTrackFromDaemon failed: ${t.message}")
            null to null
        }
    }

    private fun handleTrackFailure(gen: Long, failedTrack: SoundCloudStreamProxy.ScTrack, msg: String) {
        submitWorker {
            if (playGen.get() != gen || released || yieldedToExternal) return@submitWorker
            val nextIdx: Int
            val errCount: Int
            synchronized(lock) {
                errCount = ++consecutiveErrors
                nextIdx = if (currentIndex + 1 < queue.size && errCount < 3) currentIndex + 1 else -1
                if (nextIdx < 0) {
                    releaseMediaPlayerLocked()
                    abandonFocusLocked()
                    isBuffering = false
                    isPlaying = false
                    isPaused = false
                    lastError = msg
                    updateMediaSessionLocked()
                }
            }
            if (nextIdx >= 0) {
                Log.i(TAG, "Skipping unplayable track ${failedTrack.id}, next=$nextIdx")
                startTrackAtLocked(nextIdx)
            } else {
                stopTicker()
                emitSnapshot(forceDaemon = true)
            }
        }
    }

    private fun advanceOrFetchRelated(gen: Long, manualSkip: Boolean = false) {
        submitWorker {
            if (playGen.get() != gen || released || yieldedToExternal) return@submitWorker
            val nextIdx: Int
            val seedId: String
            synchronized(lock) {
                if (manualSkip) consecutiveErrors = 0
                nextIdx = if (currentIndex + 1 < queue.size) currentIndex + 1 else -1
                seedId = currentTrack?.id ?: ""
            }
            if (nextIdx >= 0) {
                startTrackAtLocked(nextIdx)
                return@submitWorker
            }
            if (seedId.isBlank()) {
                stop()
                return@submitWorker
            }
            val fetchGen = playGen.incrementAndGet()
            stopTicker()
            synchronized(lock) {
                releaseMediaPlayerLocked()
                isPlaying = false
                isPaused = false
                isBuffering = true
                updateMediaSessionLocked()
            }
            emitSnapshot(forceDaemon = true)

            // Fetch related tracks automatically so playback flows smoothly after the last queued track.
            submitNet {
                if (playGen.get() != fetchGen || released || yieldedToExternal) return@submitNet
                val related = fetchRelatedTracks(seedId)
                if (related.isEmpty()) {
                    stop()
                    return@submitNet
                }
                submitWorker inner@{
                    if (playGen.get() != fetchGen || released || yieldedToExternal) return@inner
                    val startAt: Int
                    synchronized(lock) {
                        val fresh = related.filter { it.playable && !seenIds.contains(it.id) }
                        if (fresh.isEmpty()) {
                            startAt = -1
                        } else {
                            startAt = queue.size
                            queue.addAll(fresh)
                            fresh.forEach { seenIds.add(it.id) }
                        }
                    }
                    if (startAt >= 0) {
                        startTrackAtLocked(startAt)
                    } else {
                        stop()
                    }
                }
            }
        }
    }

    private fun fetchRelatedTracks(trackId: String): List<SoundCloudStreamProxy.ScTrack> {
        return try {
            val payload = JSONObject().put("section", "related").put("id", trackId).toString()
            val conn = (URL("$DAEMON_BASE/api/music/soundcloud/browse").openConnection() as HttpURLConnection).apply {
                requestMethod = "POST"
                doOutput = true
                connectTimeout = 5000
                readTimeout = 15000
                setRequestProperty("Content-Type", "application/json")
            }
            conn.outputStream.use { it.write(payload.toByteArray(Charsets.UTF_8)) }
            if (conn.responseCode != 200) {
                conn.disconnect()
                return emptyList()
            }
            val raw = conn.inputStream.bufferedReader().use { it.readText() }
            conn.disconnect()
            val arr = JSONObject(raw).optJSONArray("items") ?: return emptyList()
            val out = ArrayList<SoundCloudStreamProxy.ScTrack>()
            for (i in 0 until arr.length()) {
                arr.optJSONObject(i)?.let { jsonObjToTrack(it) }?.let { if (it.playable) out.add(it) }
            }
            out
        } catch (_: Throwable) {
            emptyList()
        }
    }

    fun play() {
        submitWorker {
            val hasPlayable = synchronized(lock) {
                (mediaPlayer != null && isPaused && !isBuffering) ||
                    (currentTrack != null && currentIndex in queue.indices)
            }
            if (!hasPlayable) return@submitWorker
            // Invoke onActivationRequested OUTSIDE synchronized(lock) to prevent AB-BA deadlock
            // with RadioPlayer / YandexMusicPlayer stopping SoundCloudPlayer concurrently.
            onActivationRequested?.invoke()
            var restarted = false
            synchronized(lock) {
                yieldedToExternal = false
                consecutiveErrors = 0
                val mp = mediaPlayer
                if (mp != null && isPaused && !isBuffering) {
                    requestFocusLocked()
                    applyVolumeLocked()
                    try {
                        mp.start()
                        isPaused = false
                        isPlaying = true
                        savedPausedPosMs = 0L
                        savedPausedTrackId = ""
                        updateMediaSessionLocked()
                        restarted = true
                    } catch (_: Throwable) {
                        val resumeAt = if (currentTrack?.id == savedPausedTrackId) savedPausedPosMs else 0L
                        val reuse = if (currentTrack?.id == activePreparedTrackId) activePrepared else null
                        val lbl = if (reuse != null) currentCodecLabel else ""
                        if (currentTrack != null && currentIndex in queue.indices) {
                            startTrackAtLocked(currentIndex, resumeSeekMs = resumeAt, prePrepared = reuse, preCodecLabel = lbl)
                            return@submitWorker
                        }
                    }
                } else if (currentTrack != null && currentIndex in queue.indices) {
                    val resumeAt = if (currentTrack?.id == savedPausedTrackId) savedPausedPosMs else 0L
                    val reuse = if (currentTrack?.id == activePreparedTrackId) activePrepared else null
                    val lbl = if (reuse != null) currentCodecLabel else ""
                    startTrackAtLocked(currentIndex, resumeSeekMs = resumeAt, prePrepared = reuse, preCodecLabel = lbl)
                    return@submitWorker
                }
            }
            if (restarted) {
                startTicker()
                emitSnapshot(forceDaemon = true)
            }
        }
    }

    fun pause() = pauseInternal(clearTransientFocus = true)

    private fun pauseInternal(clearTransientFocus: Boolean) {
        stopTicker()
        submitWorker {
            var changed = false
            synchronized(lock) {
                val fmp4 = fmp4Player
                val mp = mediaPlayer
                if (fmp4 != null && isPlaying && !isPaused) {
                    savedPausedPosMs = fmp4.positionMs.coerceAtLeast(0L)
                    savedPausedTrackId = currentTrack?.id ?: ""
                    releaseMediaPlayerLocked()
                    abandonFocusLocked()
                    isPlaying = false
                    isPaused = true
                    isBuffering = false
                    if (clearTransientFocus) pausedByTransientFocus = false
                    updateMediaSessionLocked()
                    changed = true
                } else if (mp != null && isPlaying && !isPaused) {
                    try {
                        savedPausedPosMs = mp.currentPosition.toLong().coerceAtLeast(0L)
                        savedPausedTrackId = currentTrack?.id ?: ""
                        mp.pause()
                    } catch (_: Throwable) {}
                    isPlaying = false
                    isPaused = true
                    isBuffering = false
                    if (clearTransientFocus) pausedByTransientFocus = false
                    updateMediaSessionLocked()
                    changed = true
                } else if (isBuffering && !isPaused && currentTrack != null) {
                    playGen.incrementAndGet()
                    releaseMediaPlayerLocked()
                    abandonFocusLocked()
                    isPlaying = false
                    isPaused = true
                    isBuffering = false
                    if (clearTransientFocus) pausedByTransientFocus = false
                    updateMediaSessionLocked()
                    changed = true
                }
            }
            if (changed) emitSnapshot(forceDaemon = true)
        }
    }

    fun togglePlayPause() {
        val active = synchronized(lock) { (isPlaying || isBuffering) && !isPaused }
        if (active) pause() else play()
    }

    fun stop() {
        playGen.incrementAndGet()
        stopTicker()
        submitWorker {
            synchronized(lock) {
                releaseMediaPlayerLocked()
                abandonFocusLocked()
                proxy.invalidateStreams()
                activePrepared = null
                activePreparedTrackId = ""
                isPlaying = false
                isPaused = false
                isBuffering = false
                pausedByTransientFocus = false
                currentTrack = null
                currentIndex = -1
                currentArtwork = null
                currentArtworkTrackId = ""
                currentCodecLabel = ""
                savedPausedPosMs = 0L
                savedPausedTrackId = ""
                lastError = ""
                updateMediaSessionLocked()
            }
            if (!yieldedToExternal) emitSnapshot(forceDaemon = true)
        }
    }

    fun stopSilently() {
        yieldedToExternal = true
        playGen.incrementAndGet()
        stopTicker()
        synchronized(lock) {
            releaseMediaPlayerLocked()
            abandonFocusLocked()
            proxy.invalidateStreams()
            activePrepared = null
            activePreparedTrackId = ""
            isPlaying = false
            isPaused = false
            isBuffering = false
            pausedByTransientFocus = false
            mediaSession?.isActive = false
            updateMediaSessionLocked()
        }
    }

    fun next() {
        val gen = playGen.get()
        advanceOrFetchRelated(gen, manualSkip = true)
    }

    fun prev() {
        submitWorker {
            val pos = synchronized(lock) {
                consecutiveErrors = 0
                if (!isBuffering && (isPlaying || isPaused)) currentPositionMsLocked() else 0L
            }
            if (pos > 4500) {
                seekTo(0L)
                return@submitWorker
            }
            val prevIdx = synchronized(lock) { if (currentIndex > 0) currentIndex - 1 else -1 }
            if (prevIdx >= 0) {
                startTrackAtLocked(prevIdx)
            } else {
                seekTo(0L)
            }
        }
    }

    fun seekTo(posMs: Long) = seek(posMs, relative = false)

    fun seekBy(deltaMs: Long) = seek(deltaMs, relative = true)

    private fun seek(posMs: Long, relative: Boolean) {
        submitWorker {
            var updated = false
            var restartFmp4: Triple<Int, Long, SoundCloudStreamProxy.PreparedStream?>? = null
            synchronized(lock) {
                val fmp4 = fmp4Player
                val mp = mediaPlayer
                if (fmp4 != null && !isBuffering) {
                    val dur = maxOf(fmp4.durationMs, lastReportedDurMs, currentTrack?.durationMs ?: 0L)
                    val req = if (relative) fmp4.positionMs + posMs else posMs
                    val tgt = if (dur > 0L) req.coerceIn(0L, dur) else req.coerceAtLeast(0L)
                    savedPausedPosMs = tgt
                    savedPausedTrackId = currentTrack?.id ?: ""
                    if (isPlaying && !isPaused && currentIndex in queue.indices) {
                        val reuse = if (currentTrack?.id == activePreparedTrackId) activePrepared else null
                        restartFmp4 = Triple(currentIndex, tgt, reuse)
                    } else {
                        updateMediaSessionLocked()
                        updated = true
                    }
                } else if (mp != null && !isBuffering) {
                    try {
                        val mpDur = try { mp.duration.toLong() } catch (_: Throwable) { 0L }
                        val dur = if (mpDur > 0L) mpDur else lastReportedDurMs.coerceAtLeast(currentTrack?.durationMs ?: 0L)
                        val req = if (relative) mp.currentPosition.toLong() + posMs else posMs
                        val tgt = if (dur > 0L) req.coerceIn(0L, dur) else req.coerceIn(0L, Int.MAX_VALUE.toLong())
                        mp.seekTo(tgt.toInt())
                        savedPausedPosMs = tgt
                        updateMediaSessionLocked()
                        updated = true
                    } catch (_: Throwable) {}
                } else if (isPaused && currentTrack != null) {
                    val dur = lastReportedDurMs.coerceAtLeast(currentTrack?.durationMs ?: 0L)
                    val req = if (relative) savedPausedPosMs + posMs else posMs
                    savedPausedPosMs = if (dur > 0L) req.coerceIn(0L, dur) else req.coerceIn(0L, Int.MAX_VALUE.toLong())
                    updateMediaSessionLocked()
                    updated = true
                }
            }
            restartFmp4?.let { (idx, tgt, reuse) ->
                startTrackAtLocked(idx, resumeSeekMs = tgt, prePrepared = reuse, preCodecLabel = "AAC")
                return@submitWorker
            }
            if (updated) emitSnapshot(forceDaemon = true)
        }
    }

    fun applyLikeState(liked: Boolean, apiAlreadySynced: Boolean) {
        submitWorker {
            val tr = synchronized(lock) { currentTrack } ?: return@submitWorker
            synchronized(lock) {
                val upd = tr.copy(liked = liked)
                currentTrack = upd
                if (currentIndex in queue.indices && queue[currentIndex].id == tr.id) {
                    queue[currentIndex] = upd
                }
            }
            emitSnapshot(forceDaemon = true)
            if (!apiAlreadySynced) {
                submitNet { syncLikeWithDaemon(tr.id, liked) }
            }
        }
    }

    fun toggleLikeCurrent() {
        val nextLiked = synchronized(lock) { !(currentTrack?.liked ?: false) }
        applyLikeState(nextLiked, apiAlreadySynced = false)
    }

    private fun syncLikeWithDaemon(trackId: String, liked: Boolean) {
        try {
            val body = JSONObject().put("trackId", trackId).put("liked", liked).toString()
            val conn = (URL("$DAEMON_BASE/api/music/soundcloud/like").openConnection() as HttpURLConnection).apply {
                requestMethod = "POST"
                doOutput = true
                connectTimeout = 2000
                readTimeout = 4000
                setRequestProperty("Content-Type", "application/json")
            }
            conn.outputStream.use { it.write(body.toByteArray(Charsets.UTF_8)) }
            val code = conn.responseCode
            conn.disconnect()
            if (code == 401) {
                synchronized(lock) {
                    lastError = "Войдите в аккаунт SoundCloud для сохранения лайков."
                }
                emitSnapshot(forceDaemon = true)
            }
        } catch (_: Throwable) {}
    }

    fun handleAction(rawAction: String, obj: JSONObject = JSONObject()) {
        when (rawAction.trim().uppercase()) {
            "PLAY", "PLAY_PAUSE", "TOGGLE" -> togglePlayPause()
            "RESUME", "PLAY_ONLY" -> play()
            "PAUSE" -> pause()
            "STOP" -> stop()
            "NEXT", "MOVE_FORWARD" -> next()
            "PREV", "PREVIOUS", "MOVE_BACKWARD" -> prev()
            "SEEK_TO" -> seekTo(obj.optLong("positionMs", obj.optLong("seconds", 0L) * 1000L))
            "SEEK_BY" -> seekBy(obj.optLong("seconds", 0L) * 1000L)
            "LIKE" -> applyLikeState(true, apiAlreadySynced = obj.optBoolean("apiSynced", false))
            "DISLIKE" -> {
                applyLikeState(false, apiAlreadySynced = obj.optBoolean("apiSynced", false))
                next()
            }
            "UNLIKE" -> applyLikeState(false, apiAlreadySynced = obj.optBoolean("apiSynced", false))
            "TOGGLE_LIKE" -> toggleLikeCurrent()
            else -> Log.w(TAG, "Unknown sc_action: $rawAction")
        }
    }

    fun getSnapshot(): YmPlayerSnapshot = synchronized(lock) {
        val pos = currentPositionMsLocked()
        val dur = currentDurationMsLocked()
        if (dur > 0L) lastReportedDurMs = dur

        val ymTrack = currentTrack?.let { toYmTrack(it) }
        val startIdx = currentIndex.coerceIn(0, queue.size)
        val preview = queue.subList(startIdx, minOf(queue.size, startIdx + 15)).map { toYmTrack(it) }

        YmPlayerSnapshot(
            playing = isPlaying && !isPaused,
            paused = isPaused,
            buffering = isBuffering,
            ducked = assistantDucked || focusDucked,
            sourceType = "soundcloud",
            sourceLabel = sourceLabel,
            waveMood = "",
            quality = currentCodecLabel.ifBlank { "STREAM" },
            codecLabel = currentCodecLabel,
            currentTrack = ymTrack,
            positionMs = pos.coerceAtLeast(0L),
            durationMs = dur.coerceAtLeast(0L),
            queueSize = queue.size,
            currentIndex = currentIndex,
            shuffle = false,
            queuePreview = preview,
            account = currentAccount,
            lastError = lastError,
            seq = snapshotSeq.get()
        )
    }

    private fun toYmTrack(t: SoundCloudStreamProxy.ScTrack) = YmTrack(
        id = t.id,
        realId = t.id,
        title = t.title,
        artists = t.artist,
        album = "SoundCloud",
        albumId = "",
        coverUri = t.artworkUrl,
        durationMs = t.durationMs,
        liked = t.liked,
        permalinkUrl = t.permalinkUrl
    )

    fun emitSnapshot(forceDaemon: Boolean) {
        if (released || yieldedToExternal) return
        snapshotSeq.incrementAndGet()
        val jsonStr = getSnapshot().toJson().toString()
        try {
            context.sendBroadcast(Intent(YandexMusicPlayer.ACTION_MUSIC_STATE).apply {
                setPackage(context.packageName)
                putExtra(YandexMusicPlayer.EXTRA_SNAPSHOT_JSON, jsonStr)
            })
        } catch (_: Throwable) {}
        val now = SystemClock.elapsedRealtime()
        if (forceDaemon || (now - lastDaemonPushMs) >= 1800L) {
            lastDaemonPushMs = now
            submitNet { postJsonToDaemon("$DAEMON_BASE/api/music/state", jsonStr) }
        }
    }

    private fun updateMediaSessionLocked(artwork: Bitmap? = null) {
        val ms = mediaSession ?: return
        try {
            val stCode = when {
                yieldedToExternal -> PlaybackState.STATE_STOPPED
                isBuffering -> PlaybackState.STATE_BUFFERING
                isPlaying && !isPaused -> PlaybackState.STATE_PLAYING
                isPaused -> PlaybackState.STATE_PAUSED
                else -> PlaybackState.STATE_STOPPED
            }
            val pos = currentPositionMsLocked()
            val pb = PlaybackState.Builder()
                .setActions(
                    PlaybackState.ACTION_PLAY or
                        PlaybackState.ACTION_PAUSE or
                        PlaybackState.ACTION_PLAY_PAUSE or
                        PlaybackState.ACTION_SKIP_TO_NEXT or
                        PlaybackState.ACTION_SKIP_TO_PREVIOUS or
                        PlaybackState.ACTION_STOP or
                        PlaybackState.ACTION_SEEK_TO
                )
                .setState(stCode, pos.coerceAtLeast(0L), if (stCode == PlaybackState.STATE_PLAYING) 1.0f else 0f)
                .build()
            ms.setPlaybackState(pb)
            ms.isActive = (!yieldedToExternal && stCode != PlaybackState.STATE_STOPPED)
            val tr = currentTrack
            val artToUse = artwork ?: if (tr != null && currentArtworkTrackId == tr.id) currentArtwork else null
            if (tr != null && !yieldedToExternal) {
                val mb = MediaMetadata.Builder()
                    .putString(MediaMetadata.METADATA_KEY_TITLE, tr.title)
                    .putString(MediaMetadata.METADATA_KEY_ARTIST, tr.artist)
                    .putString(MediaMetadata.METADATA_KEY_ALBUM, "SoundCloud")
                    .putLong(MediaMetadata.METADATA_KEY_DURATION, tr.durationMs)
                if (artToUse != null) {
                    mb.putBitmap(MediaMetadata.METADATA_KEY_ALBUM_ART, artToUse)
                }
                ms.setMetadata(mb.build())
            }
        } catch (_: Throwable) {}
    }

    private fun loadArtworkForMediaSession(track: SoundCloudStreamProxy.ScTrack, gen: Long) {
        if (!track.artworkUrl.startsWith("http")) return
        submitNet {
            try {
                val conn = (URL(track.artworkUrl).openConnection() as HttpURLConnection).apply {
                    connectTimeout = 3000
                    readTimeout = 4000
                }
                if (conn.responseCode == 200) {
                    val bmp = conn.inputStream.use { BitmapFactory.decodeStream(it) }
                    if (bmp != null) {
                        synchronized(lock) {
                            if (playGen.get() == gen && !released && !yieldedToExternal && currentTrack?.id == track.id) {
                                currentArtwork = bmp
                                currentArtworkTrackId = track.id
                                updateMediaSessionLocked(bmp)
                            }
                        }
                    }
                }
                conn.disconnect()
            } catch (_: Throwable) {}
        }
    }

    private fun startTicker() {
        mainHandler.removeCallbacks(progressTicker)
        if (!released && !yieldedToExternal) mainHandler.postDelayed(progressTicker, 1000L)
    }

    private fun stopTicker() {
        mainHandler.removeCallbacks(progressTicker)
    }

    private fun releaseMediaPlayerLocked() {
        val fmp4 = fmp4Player
        fmp4Player = null
        fmp4?.stop()
        val mp = mediaPlayer
        mediaPlayer = null
        if (mp != null) {
            try { mp.setOnPreparedListener(null) } catch (_: Throwable) {}
            try { mp.setOnCompletionListener(null) } catch (_: Throwable) {}
            try { mp.setOnErrorListener(null) } catch (_: Throwable) {}
            try { if (mp.isPlaying) mp.stop() } catch (_: Throwable) {}
            try { mp.reset() } catch (_: Throwable) {}
            try { mp.release() } catch (_: Throwable) {}
        }
    }

    private fun postJsonToDaemon(urlStr: String, body: String) {
        try {
            val conn = (URL(urlStr).openConnection() as HttpURLConnection).apply {
                requestMethod = "POST"
                doOutput = true
                connectTimeout = 600
                readTimeout = 800
                setRequestProperty("Content-Type", "application/json")
            }
            conn.outputStream.use { it.write(body.toByteArray(Charsets.UTF_8)) }
            conn.responseCode
            conn.disconnect()
        } catch (_: Throwable) {}
    }

    fun release() {
        released = true
        playGen.incrementAndGet()
        stopTicker()
        synchronized(lock) {
            releaseMediaPlayerLocked()
            abandonFocusLocked()
            try { mediaSession?.isActive = false } catch (_: Throwable) {}
            try { mediaSession?.release() } catch (_: Throwable) {}
            mediaSession = null
        }
        proxy.stop()
        worker.shutdownNow()
        netPool.shutdownNow()
    }
}
