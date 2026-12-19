package com.openstation.launcher

import android.content.Context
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
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicLong

class RadioPlayer(
    private val context: Context,
    private val onTransportAction: (String) -> Unit
) {
    companion object {
        private const val TAG = "RadioPlayer"
    }

    data class Station(
        val id: String,
        val name: String,
        val genre: String,
        val url: String,
        val codec: String = "STREAM",
        val bitrate: Int = 0,
        val favorite: Boolean = false
    )

    private val audioManager = context.getSystemService(AudioManager::class.java)
    private val mainHandler = Handler(Looper.getMainLooper())
    private val worker = Executors.newSingleThreadExecutor()
    private val netPool = Executors.newCachedThreadPool()

    private val lock = Any()
    private var mediaPlayer: MediaPlayer? = null
    private var aacPlayer: AdtsAacStreamPlayer? = null
    private var mediaSession: MediaSession? = null
    private var focusRequest: AudioFocusRequest? = null

    private var currentStation: Station? = null
    private var liveArtist = ""
    private var liveTitle = ""
    private var activeProxyToken = ""
    @Volatile
    private var isPlaying = false
    fun isPlayingFast(): Boolean = isPlaying
    private var isPaused = false
    private var isBuffering = false
    private var lastError = ""
    private var assistantDucked = false
    private var focusDucked = false
    private var pausedByTransientFocus = false
    private var userStoppedOrPaused = true
    private var streamStartedElapsed = 0L

    private val playGen = AtomicLong(0L)
    private val snapshotSeq = AtomicLong(1L)
    private val retryCount = AtomicInteger(0)
    @Volatile
    private var lastDaemonPushMs = 0L
    @Volatile
    private var released = false
    @Volatile
    private var yieldedToExternal = true
    @Volatile
    var onActivationRequested: (() -> Unit)? = null

    private fun updateLiveMetadata(token: String, artist: String, title: String) {
        var changed = false
        synchronized(lock) {
            if (!released && !yieldedToExternal && token == activeProxyToken && currentStation != null) {
                val stName = currentStation?.name ?: ""
                liveArtist = artist.ifBlank { stName }
                liveTitle = title
                changed = true
            }
        }
        if (changed) {
            emitSnapshot(forceDaemon = true)
        }
    }

    private val proxy = RadioStreamProxy { token, artist, title ->
        updateLiveMetadata(token, artist, title)
    }

    private val ticker = object : Runnable {
        override fun run() {
            if (released || yieldedToExternal) return
            val playingNow = synchronized(lock) { isPlaying && !isPaused }
            if (playingNow) {
                emitSnapshot(forceDaemon = false)
                mainHandler.postDelayed(this, 3000L)
            }
        }
    }

    private val focusListener = AudioManager.OnAudioFocusChangeListener { change ->
        when (change) {
            AudioManager.AUDIOFOCUS_LOSS -> {
                val shouldPause = synchronized(lock) { isPlaying || isBuffering }
                if (shouldPause) pause()
            }
            AudioManager.AUDIOFOCUS_LOSS_TRANSIENT -> {
                val wasPlaying = synchronized(lock) { isPlaying && !isPaused }
                if (wasPlaying) {
                    synchronized(lock) { pausedByTransientFocus = true }
                    pause()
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
                if (resumeAfter) resume()
            }
        }
    }

    init {
        setupMediaSession()
    }

    private fun setupMediaSession() {
        try {
            val ms = MediaSession(context, "OpenStationRadio")
            ms.setCallback(object : MediaSession.Callback() {
                override fun onPlay() { resume() }
                override fun onPause() { pause() }
                override fun onStop() { stop() }
                override fun onSkipToNext() { onTransportAction("NEXT") }
                override fun onSkipToPrevious() { onTransportAction("PREV") }
                override fun onFastForward() { onTransportAction("NEXT") }
                override fun onRewind() { onTransportAction("PREV") }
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

    fun currentStationId(): String = synchronized(lock) {
        if (yieldedToExternal) "" else (currentStation?.id ?: "")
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
        mediaPlayer?.let { mp ->
            try {
                mp.setVolume(g, g)
            } catch (_: Throwable) {}
        }
        aacPlayer?.let { aac ->
            try {
                aac.setVolume(g)
            } catch (_: Throwable) {}
        }
    }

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

    fun playStation(station: Station) {
        retryCount.set(0)
        startStationInternal(station)
    }

    private fun startStationInternal(station: Station) {
        yieldedToExternal = false
        onActivationRequested?.invoke()
        val gen = playGen.incrementAndGet()
        stopTicker()
        submitWorker {
            if (released || playGen.get() != gen) return@submitWorker
            synchronized(lock) {
                releaseMediaPlayerLocked()
                proxy.invalidateStreams()
                currentStation = station
                activeProxyToken = ""
                liveArtist = station.name
                liveTitle = "Подключение к эфиру..."
                isBuffering = true
                isPlaying = false
                isPaused = false
                pausedByTransientFocus = false
                userStoppedOrPaused = false
                lastError = ""
                updateMediaSessionLocked()
            }
            emitSnapshot(forceDaemon = true)

            submitNet {
                if (released || playGen.get() != gen) return@submitNet
                try {
                    val prepared = proxy.prepareStream(station.url, station.name)
                    if (released || playGen.get() != gen) return@submitNet

                    var startAac: AdtsAacStreamPlayer? = null
                    synchronized(lock) {
                        if (released || playGen.get() != gen) return@submitNet
                        activeProxyToken = prepared.token
                        requestFocusLocked()

                        if (prepared.isAac) {
                            val token = prepared.token
                            val aac = AdtsAacStreamPlayer(
                                context = context,
                                stationName = station.name,
                                upstreamUrl = prepared.upstreamUrl.ifBlank { prepared.playableUrl },
                                onPrepared = {
                                    if (released || playGen.get() != gen) return@AdtsAacStreamPlayer
                                    retryCount.set(0)
                                    synchronized(lock) {
                                        if (released || playGen.get() != gen) return@synchronized
                                        markStreamPreparedLocked(station)
                                    }
                                    startTicker()
                                    emitSnapshot(forceDaemon = true)
                                },
                                onMetadata = { artist, title ->
                                    if (released || playGen.get() != gen) return@AdtsAacStreamPlayer
                                    updateLiveMetadata(token, artist, title)
                                },
                                onEndedOrError = { reason ->
                                    if (released || playGen.get() != gen) return@AdtsAacStreamPlayer
                                    handleUnexpectedDrop(station, gen, reason)
                                }
                            )
                            aac.setVolume(currentGainLocked())
                            aacPlayer = aac
                            startAac = aac
                        } else {
                            val mp = MediaPlayer()
                            mp.setAudioAttributes(
                                AudioAttributes.Builder()
                                    .setUsage(AudioAttributes.USAGE_MEDIA)
                                    .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                                    .build()
                            )
                            mp.setWakeMode(context, PowerManager.PARTIAL_WAKE_LOCK)
                            mp.setOnPreparedListener { readyMp ->
                                if (released || playGen.get() != gen) {
                                    try { readyMp.release() } catch (_: Throwable) {}
                                    return@setOnPreparedListener
                                }
                                retryCount.set(0)
                                synchronized(lock) {
                                    if (released || playGen.get() != gen) {
                                        try { readyMp.release() } catch (_: Throwable) {}
                                        return@synchronized
                                    }
                                    markStreamPreparedLocked(station)
                                    readyMp.start()
                                }
                                startTicker()
                                emitSnapshot(forceDaemon = true)
                            }
                            mp.setOnCompletionListener {
                                if (released || playGen.get() != gen) return@setOnCompletionListener
                                handleUnexpectedDrop(station, gen, "Поток прервался")
                            }
                            mp.setOnErrorListener { _, what, extra ->
                                Log.w(TAG, "MediaPlayer radio error what=$what extra=$extra url=${station.url}")
                                if (released || playGen.get() != gen) return@setOnErrorListener true
                                handleUnexpectedDrop(station, gen, "Ошибка потока (код $what)")
                                true
                            }
                            mediaPlayer = mp
                            mp.setDataSource(prepared.playableUrl)
                            mp.prepareAsync()
                        }
                    }
                    startAac?.start()
                } catch (t: Throwable) {
                    Log.w(TAG, "Radio prepare failed (${station.name}): ${t.message}")
                    if (playGen.get() == gen) {
                        handleUnexpectedDrop(station, gen, t.message ?: "Не удалось подключиться к радио")
                    }
                }
            }
        }
    }

    private fun markStreamPreparedLocked(station: Station) {
        isBuffering = false
        isPlaying = true
        isPaused = false
        lastError = ""
        streamStartedElapsed = SystemClock.elapsedRealtime()
        if (liveTitle == "Подключение к эфиру...") {
            liveArtist = station.name
            liveTitle = if (station.genre.isNotBlank()) "Прямой эфир · ${station.genre}" else "Прямой эфир"
        }
        applyVolumeLocked()
        updateMediaSessionLocked()
    }

    private fun handleUnexpectedDrop(station: Station, gen: Long, fallbackError: String) {
        val stopRetry = synchronized(lock) { userStoppedOrPaused || released || yieldedToExternal }
        if (stopRetry) return
        val attempt = retryCount.incrementAndGet()
        if (attempt <= 2) {
            val delayMs = attempt * 1500L
            Log.i(TAG, "Reconnecting radio ${station.name} (attempt $attempt) in ${delayMs}ms")
            synchronized(lock) {
                releaseMediaPlayerLocked()
                isPlaying = false
                isBuffering = true
                liveTitle = "Переподключение..."
                updateMediaSessionLocked()
            }
            emitSnapshot(forceDaemon = true)
            mainHandler.postDelayed({
                if (!released && !userStoppedOrPaused && playGen.get() == gen) {
                    startStationInternal(station)
                }
            }, delayMs)
            return
        }
        synchronized(lock) {
            releaseMediaPlayerLocked()
            abandonFocusLocked()
            proxy.invalidateStreams()
            isBuffering = false
            isPlaying = false
            isPaused = false
            lastError = fallbackError
            liveTitle = station.name
            updateMediaSessionLocked()
        }
        stopTicker()
        emitSnapshot(forceDaemon = true)
    }

    fun pause() {
        val hadStation = synchronized(lock) { currentStation != null && !yieldedToExternal }
        if (!hadStation) return
        playGen.incrementAndGet()
        stopTicker()
        submitWorker {
            synchronized(lock) {
                userStoppedOrPaused = true
                releaseMediaPlayerLocked()
                abandonFocusLocked()
                proxy.invalidateStreams()
                isPlaying = false
                isBuffering = false
                isPaused = currentStation != null
                pausedByTransientFocus = false
                if (liveTitle == "Подключение к эфиру..." || liveTitle == "Переподключение...") {
                    liveTitle = "На паузе"
                }
                updateMediaSessionLocked()
            }
            emitSnapshot(forceDaemon = true)
        }
    }

    fun resume() {
        val st = synchronized(lock) { currentStation } ?: return
        playStation(st)
    }

    fun togglePlayPause() {
        val playing = synchronized(lock) { (isPlaying || isBuffering) && !isPaused }
        if (playing) pause() else resume()
    }

    fun stop() {
        playGen.incrementAndGet()
        stopTicker()
        submitWorker {
            synchronized(lock) {
                userStoppedOrPaused = true
                releaseMediaPlayerLocked()
                abandonFocusLocked()
                proxy.invalidateStreams()
                isPlaying = false
                isPaused = false
                isBuffering = false
                pausedByTransientFocus = false
                activeProxyToken = ""
                liveTitle = ""
                liveArtist = ""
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
            userStoppedOrPaused = true
            releaseMediaPlayerLocked()
            abandonFocusLocked()
            proxy.invalidateStreams()
            isPlaying = false
            isPaused = false
            isBuffering = false
            pausedByTransientFocus = false
            activeProxyToken = ""
            mediaSession?.isActive = false
            updateMediaSessionLocked()
        }
    }

    fun updateFavoriteState(stationId: String, favorite: Boolean) {
        var changed = false
        synchronized(lock) {
            val st = currentStation
            if (st != null && st.id == stationId && st.favorite != favorite) {
                currentStation = st.copy(favorite = favorite)
                changed = !yieldedToExternal
            }
        }
        if (changed) emitSnapshot(forceDaemon = true)
    }

    fun getSnapshot(): YmPlayerSnapshot = synchronized(lock) {
        val st = currentStation
        val codecStr = if (st != null) {
            if (st.bitrate > 0) "${st.codec} ${st.bitrate}" else st.codec
        } else ""
        val tr = if (st != null) {
            YmTrack(
                id = "radio:${st.id}",
                realId = st.id,
                title = liveTitle.ifBlank { if (st.genre.isNotBlank()) "Прямой эфир · ${st.genre}" else "Прямой эфир" },
                artists = liveArtist.ifBlank { st.name },
                album = st.genre,
                albumId = "",
                coverUri = "",
                durationMs = 0L,
                liked = st.favorite
            )
        } else null

        val posMs = if (isPlaying && !isPaused && streamStartedElapsed > 0L) {
            (SystemClock.elapsedRealtime() - streamStartedElapsed).coerceAtLeast(0L)
        } else 0L

        YmPlayerSnapshot(
            playing = isPlaying && !isPaused,
            paused = isPaused,
            buffering = isBuffering,
            ducked = assistantDucked || focusDucked,
            sourceType = "radio",
            sourceLabel = st?.name ?: "Интернет-радио",
            waveMood = st?.genre ?: "",
            quality = st?.codec ?: "STREAM",
            codecLabel = codecStr,
            currentTrack = tr,
            positionMs = posMs,
            durationMs = 0L,
            account = YmAccount(loggedIn = true, login = "radio", fullName = "Радио"),
            lastError = lastError,
            seq = snapshotSeq.get()
        )
    }

    fun emitSnapshot(forceDaemon: Boolean) {
        if (released || yieldedToExternal) return
        snapshotSeq.incrementAndGet()
        val snap = getSnapshot()
        val jsonStr = snap.toJson().toString()
        try {
            context.sendBroadcast(IntentCompatPackageBroadcast(jsonStr))
        } catch (_: Throwable) {}
        val now = SystemClock.elapsedRealtime()
        if (forceDaemon || (now - lastDaemonPushMs) >= 3000L) {
            lastDaemonPushMs = now
            submitNet { postJsonToDaemon("http://127.0.0.1:8080/api/music/state", jsonStr) }
        }
    }

    private fun IntentCompatPackageBroadcast(jsonStr: String) =
        android.content.Intent(YandexMusicPlayer.ACTION_MUSIC_STATE).apply {
            setPackage(context.packageName)
            putExtra(YandexMusicPlayer.EXTRA_SNAPSHOT_JSON, jsonStr)
        }

    private fun updateMediaSessionLocked() {
        val ms = mediaSession ?: return
        try {
            val stCode = when {
                yieldedToExternal -> PlaybackState.STATE_STOPPED
                isBuffering -> PlaybackState.STATE_BUFFERING
                isPlaying && !isPaused -> PlaybackState.STATE_PLAYING
                isPaused -> PlaybackState.STATE_PAUSED
                else -> PlaybackState.STATE_STOPPED
            }
            val pb = PlaybackState.Builder()
                .setActions(
                    PlaybackState.ACTION_PLAY or
                        PlaybackState.ACTION_PAUSE or
                        PlaybackState.ACTION_PLAY_PAUSE or
                        PlaybackState.ACTION_SKIP_TO_NEXT or
                        PlaybackState.ACTION_SKIP_TO_PREVIOUS or
                        PlaybackState.ACTION_STOP
                )
                .setState(stCode, 0L, if (stCode == PlaybackState.STATE_PLAYING) 1.0f else 0f)
                .build()
            ms.setPlaybackState(pb)
            ms.isActive = (!yieldedToExternal && stCode != PlaybackState.STATE_STOPPED)
            val st = currentStation
            if (st != null && !yieldedToExternal) {
                ms.setMetadata(
                    MediaMetadata.Builder()
                        .putString(MediaMetadata.METADATA_KEY_TITLE, liveTitle.ifBlank { st.name })
                        .putString(MediaMetadata.METADATA_KEY_ARTIST, liveArtist.ifBlank { st.name })
                        .putString(MediaMetadata.METADATA_KEY_ALBUM, st.genre)
                        .build()
                )
            }
        } catch (_: Throwable) {}
    }

    private fun startTicker() {
        mainHandler.removeCallbacks(ticker)
        if (!released && !yieldedToExternal) mainHandler.postDelayed(ticker, 3000L)
    }

    private fun stopTicker() {
        mainHandler.removeCallbacks(ticker)
    }

    private fun releaseMediaPlayerLocked() {
        val aac = aacPlayer
        aacPlayer = null
        if (aac != null) {
            try { aac.stop() } catch (_: Throwable) {}
        }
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
                connectTimeout = 500
                readTimeout = 600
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
