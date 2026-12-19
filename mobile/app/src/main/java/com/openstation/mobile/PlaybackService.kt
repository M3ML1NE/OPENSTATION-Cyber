package com.openstation.mobile

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.drawable.Icon
import android.media.MediaMetadata
import android.media.session.MediaSession
import android.media.session.PlaybackState
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.SystemClock
import android.util.Log
import okhttp3.Call
import okhttp3.Callback
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.Response
import java.io.IOException
import java.util.concurrent.TimeUnit

/**
 * Keeps the station player visible in the Android notification shade.
 *
 * This is a native MediaSession, not AndroidX Media3: the project keeps
 * android.useAndroidX=false and only needs the platform media APIs (API 21+).
 * The session is a remote control for the station, so no audio is played here.
 */
class PlaybackService : Service(), StationMediaClient.Listener {

    private lateinit var session: MediaSession
    private lateinit var notifications: NotificationManager
    private lateinit var client: StationMediaClient
    private lateinit var handler: Handler
    private val imageClient = OkHttpClient.Builder()
        .connectTimeout(5, TimeUnit.SECONDS)
        .readTimeout(8, TimeUnit.SECONDS)
        .build()

    private var baseUrl: String = ""
    private var music = StationMusic()
    private var assistant = StationAssistant()
    private var connected = false
    private var foregroundStarted = false
    private var stopScheduled = false
    private var lastStateAt = SystemClock.elapsedRealtime()
    private var coverUrl: String = ""
    private var cover: Bitmap? = null
    private var lastMetadataKey = ""
    private var lastNotificationKey = ""
    private var hint: String? = null
    @Volatile private var destroyed = false

    private val idleRunnable = Runnable {
        if (!music.isActive && !assistant.isBusy) hidePlayer()
    }
    private val stopRunnable = Runnable {
        if (!music.isActive && !assistant.isBusy && !foregroundStarted) {
            stopSelf()
        }
    }

    override fun onCreate() {
        super.onCreate()
        handler = Handler(Looper.getMainLooper())
        notifications = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        createChannel()

        session = MediaSession(this, "OpenStationMobile")
        session.setFlags(
            MediaSession.FLAG_HANDLES_MEDIA_BUTTONS or
                MediaSession.FLAG_HANDLES_TRANSPORT_CONTROLS
        )
        session.setCallback(object : MediaSession.Callback() {
            override fun onPlay() = ensurePlaying()
            override fun onPause() {
                if (music.playing) client.sendMusicAction("PLAY_PAUSE")
            }
            override fun onSkipToNext() = client.sendMusicAction("NEXT")
            override fun onSkipToPrevious() = client.sendMusicAction("PREV")
            override fun onStop() {
                if (music.playing) client.sendMusicAction("PLAY_PAUSE")
            }
        })
        session.isActive = false
        client = StationMediaClient(this)
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val requestedUrl = intent?.getStringExtra(EXTRA_BASE_URL)
            ?: StationStore(this).current()?.baseUrl.orEmpty()
        if (requestedUrl.isNotBlank() && requestedUrl != baseUrl) {
            baseUrl = requestedUrl
            client.connect(baseUrl)
        }
        // The activity calls start() on resume: keep the bridge alive while the
        // app is open even if playback is currently idle.
        stopScheduled = false
        handler.removeCallbacks(stopRunnable)

        when (intent?.action) {
            ACTION_PLAY_PAUSE -> ensurePlaying()
            ACTION_PREV -> client.sendMusicAction("PREV")
            ACTION_NEXT -> client.sendMusicAction("NEXT")
            ACTION_LIKE -> client.toggleLike()
            ACTION_ALICE -> toggleAssistant()
        }
        return START_STICKY
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onDestroy() {
        destroyed = true
        handler.removeCallbacksAndMessages(null)
        client.disconnect()
        session.isActive = false
        session.release()
        super.onDestroy()
    }

    // --- StationMediaClient.Listener -------------------------------------

    override fun onStationState(music: StationMusic, assistant: StationAssistant?) {
        if (destroyed) return
        val activeBefore = this.music.isActive
        this.music = music
        lastStateAt = SystemClock.elapsedRealtime()
        if (assistant != null) this.assistant = assistant
        if (music.coverUrl != coverUrl) loadCover(music.coverUrl)

        if (music.isActive) {
            stopScheduled = false
            handler.removeCallbacks(idleRunnable)
            handler.removeCallbacks(stopRunnable)
            if (!foregroundStarted) {
                publish()
                startForegroundSafely()
            } else {
                publish()
            }
        } else if (activeBefore) {
            publish()
            handler.removeCallbacks(idleRunnable)
            handler.postDelayed(idleRunnable, 3_000)
        }
    }

    override fun onConnectionChanged(connected: Boolean) {
        if (destroyed || this.connected == connected) return
        this.connected = connected
        if (foregroundStarted) rebuildNotification()
    }

    override fun onAssistantEvent(state: String, text: String?) {
        if (destroyed) return
        assistant = StationAssistant(state, state != "idle" && state != "error")
        if (state == "error" && !text.isNullOrBlank()) {
            hint = text
            handler.postDelayed({ hint = null; if (foregroundStarted) rebuildNotification() }, 4_000)
        }
        if (foregroundStarted) rebuildNotification()
    }

    override fun onCommandResult(command: String, ok: Boolean) {
        if (destroyed || ok) return
        hint = if (command == "assistant") {
            getString(R.string.notif_assistant_unavailable)
        } else {
            getString(R.string.notif_no_connection)
        }
        if (foregroundStarted) rebuildNotification()
        handler.postDelayed({
            hint = null
            if (foregroundStarted) rebuildNotification()
        }, 4_000)
    }

    // --- Actions ---------------------------------------------------------

    private fun ensurePlaying() {
        when {
            music.playing -> Unit
            music.paused -> client.sendMusicAction("PLAY_PAUSE")
            else -> client.playMyWave()
        }
    }

    private fun toggleAssistant() {
        if (assistant.isBusy) {
            client.stopAssistant()
        } else {
            client.startAssistant()
        }
    }

    // --- Publishing state ------------------------------------------------

    private fun publish() {
        if (!music.isActive) return
        session.isActive = true
        val metadataKey = "${music.trackId}|${music.title}|${music.artist}|" +
            "${music.album}|${music.durationMs}|${cover != null}"
        if (metadataKey != lastMetadataKey) {
            session.setMetadata(buildMetadata())
            lastMetadataKey = metadataKey
        }
        session.setPlaybackState(buildPlaybackState())
        if (foregroundStarted) {
            rebuildNotification()
        }
    }

    private fun buildMetadata(): MediaMetadata {
        val builder = MediaMetadata.Builder()
            .putString(MediaMetadata.METADATA_KEY_TITLE, music.displayTitle)
            .putString(MediaMetadata.METADATA_KEY_ARTIST, music.displayArtist)
            .putString(MediaMetadata.METADATA_KEY_ALBUM, music.album)
            .putLong(MediaMetadata.METADATA_KEY_DURATION, music.durationMs)
            .putString(MediaMetadata.METADATA_KEY_MEDIA_ID, music.trackId)
        cover?.let { builder.putBitmap(MediaMetadata.METADATA_KEY_ALBUM_ART, it) }
        return builder.build()
    }

    private fun buildPlaybackState(): PlaybackState {
        val state = when {
            music.buffering -> PlaybackState.STATE_BUFFERING
            music.playing -> PlaybackState.STATE_PLAYING
            music.paused -> PlaybackState.STATE_PAUSED
            else -> PlaybackState.STATE_NONE
        }
        var position = music.positionMs
        if (music.playing) {
            position += SystemClock.elapsedRealtime() - lastStateAt
        }
        if (music.durationMs > 0) position = position.coerceIn(0L, music.durationMs)
        val actions = PlaybackState.ACTION_PLAY or
            PlaybackState.ACTION_PAUSE or
            PlaybackState.ACTION_PLAY_PAUSE or
            PlaybackState.ACTION_SKIP_TO_NEXT or
            PlaybackState.ACTION_SKIP_TO_PREVIOUS or
            PlaybackState.ACTION_STOP
        return PlaybackState.Builder()
            .setActions(actions)
            .setState(state, position, if (music.playing) 1f else 0f)
            .build()
    }

    private fun startForegroundSafely() {
        if (foregroundStarted) return
        val notification = buildNotification()
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                startForeground(
                    NOTIFICATION_ID,
                    notification,
                    ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK,
                )
            } else {
                startForeground(NOTIFICATION_ID, notification)
            }
            foregroundStarted = true
        } catch (e: Exception) {
            // Android 12+ can refuse a foreground start from the background.
            // The media card still works while the process is alive; the next
            // user interaction (opening the app) promotes the service again.
            Log.w(TAG, "startForeground refused", e)
            notifications.notify(NOTIFICATION_ID, notification)
            // Remember that a notification is visible so the next telemetry
            // tick does not retry startForeground in a loop.
            foregroundStarted = true
        }
    }

    private fun rebuildNotification() {
        if (!foregroundStarted) return
        val key = "${music.trackId}|${music.playing}|${music.liked}|" +
            "${assistant.isBusy}|$connected|${hint.orEmpty()}|${cover != null}"
        if (key == lastNotificationKey) return
        lastNotificationKey = key
        notifications.notify(NOTIFICATION_ID, buildNotification())
    }

    private fun hidePlayer() {
        if (music.isActive || assistant.isBusy) return
        session.isActive = false
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.N) {
            stopForeground(STOP_FOREGROUND_REMOVE)
        } else {
            @Suppress("DEPRECATION")
            stopForeground(true)
        }
        foregroundStarted = false
        lastNotificationKey = ""
        notifications.cancel(NOTIFICATION_ID)
        if (!stopScheduled) {
            stopScheduled = true
            handler.postDelayed(stopRunnable, STOP_DELAY_MS)
        }
    }

    private fun buildNotification(): Notification {
        val contentIntent = PendingIntent.getActivity(
            this,
            REQUEST_CONTENT,
            Intent(this, MainActivity::class.java).apply {
                putExtra(IntentKeys.EXTRA_BASE_URL, baseUrl)
                flags = Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_CLEAR_TOP
            },
            pendingFlags(),
        )
        session.setSessionActivity(contentIntent)

        val builder = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            Notification.Builder(this, CHANNEL_ID)
        } else {
            @Suppress("DEPRECATION")
            Notification.Builder(this)
        }
        builder
            .setSmallIcon(R.drawable.ic_stat_station)
            .setContentTitle(music.displayTitle)
            .setContentText(contentText())
            .setSubText(subText())
            .setContentIntent(contentIntent)
            .setVisibility(Notification.VISIBILITY_PUBLIC)
            .setCategory(Notification.CATEGORY_TRANSPORT)
            .setOnlyAlertOnce(true)
            .setShowWhen(false)
            .setOngoing(music.playing)
            .setStyle(
                Notification.MediaStyle()
                    .setMediaSession(session.sessionToken)
                    // Compact view: prev / play-pause / next, as in the
                    // reference media card. Like and Alice stay in the
                    // expanded view.
                    .setShowActionsInCompactView(1, 2, 3)
            )

        cover?.let { builder.setLargeIcon(it) }

        builder.addAction(action(
            if (music.liked) R.drawable.ic_like_filled else R.drawable.ic_like,
            getString(if (music.liked) R.string.action_unlike else R.string.action_like),
            ACTION_LIKE,
            REQUEST_LIKE,
        ))
        builder.addAction(action(
            R.drawable.ic_prev,
            getString(R.string.action_previous),
            ACTION_PREV,
            REQUEST_PREV,
        ))
        builder.addAction(action(
            if (music.playing) R.drawable.ic_pause else R.drawable.ic_play,
            getString(if (music.playing) R.string.action_pause else R.string.action_play),
            ACTION_PLAY_PAUSE,
            REQUEST_PLAY,
        ))
        builder.addAction(action(
            R.drawable.ic_next,
            getString(R.string.action_next),
            ACTION_NEXT,
            REQUEST_NEXT,
        ))
        builder.addAction(action(
            if (assistant.isBusy) R.drawable.ic_stop else R.drawable.ic_mic,
            getString(if (assistant.isBusy) R.string.action_stop_alice else R.string.action_alice),
            ACTION_ALICE,
            REQUEST_ALICE,
        ))
        return builder.build()
    }

    private fun contentText(): String = when {
        hint != null -> hint!!
        !connected -> getString(R.string.notif_no_connection)
        else -> music.displayArtist.ifBlank {
            music.album.ifBlank { getString(R.string.notif_music_fallback) }
        }
    }

    private fun subText(): String? = when (assistant.state) {
        "listening" -> getString(R.string.notif_alice_listening)
        "thinking" -> getString(R.string.notif_alice_thinking)
        "speaking" -> getString(R.string.notif_alice_speaking)
        "connecting" -> getString(R.string.notif_alice_connecting)
        else -> null
    }

    private fun action(icon: Int, title: String, action: String, request: Int): Notification.Action {
        val intent = Intent(this, PlaybackService::class.java).setAction(action)
        val pending = PendingIntent.getService(this, request, intent, pendingFlags())
        return Notification.Action.Builder(
            Icon.createWithResource(this, icon),
            title,
            pending,
        ).build()
    }

    private fun pendingFlags(): Int =
        PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE

    private fun createChannel() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return
        val channel = NotificationChannel(
            CHANNEL_ID,
            getString(R.string.notif_channel_music),
            NotificationManager.IMPORTANCE_LOW,
        ).apply {
            description = getString(R.string.notif_channel_music_desc)
            setShowBadge(false)
            setSound(null, null)
            enableVibration(false)
            lockscreenVisibility = Notification.VISIBILITY_PUBLIC
        }
        notifications.createNotificationChannel(channel)
    }

    private fun loadCover(url: String) {
        coverUrl = url
        cover = null
        lastMetadataKey = ""
        if (url.isBlank()) {
            if (foregroundStarted) rebuildNotification()
            return
        }
        val resolved = when {
            url.startsWith("//") -> "https:$url"
            url.startsWith("/") -> baseUrl + url
            else -> url
        }
        val request = try {
            Request.Builder().url(resolved).build()
        } catch (_: Exception) {
            return
        }
        imageClient.newCall(request).enqueue(object : Callback {
            override fun onFailure(call: Call, e: IOException) {
                Log.d(TAG, "Cover failed: ${e.message}")
            }

            override fun onResponse(call: Call, response: Response) {
                response.use {
                    if (!it.isSuccessful) return
                    val bytes = it.body?.bytes() ?: return
                    val bitmap = decodeCover(bytes) ?: return
                    handler.post {
                        if (coverUrl == url) {
                            cover = bitmap
                            lastMetadataKey = ""
                            if (music.isActive) publish()
                        }
                    }
                }
            }
        })
    }

    private fun decodeCover(bytes: ByteArray): Bitmap? {
        return try {
            val options = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeByteArray(bytes, 0, bytes.size, options)
            var sample = 1
            while (options.outWidth / sample > MAX_COVER_PX ||
                options.outHeight / sample > MAX_COVER_PX
            ) {
                sample *= 2
            }
            val decodeOptions = BitmapFactory.Options().apply { inSampleSize = sample }
            BitmapFactory.decodeByteArray(bytes, 0, bytes.size, decodeOptions)
        } catch (e: OutOfMemoryError) {
            Log.w(TAG, "Cover too large", e)
            null
        } catch (e: Exception) {
            Log.w(TAG, "Cover decode failed", e)
            null
        }
    }

    companion object {
        private const val TAG = "PlaybackService"
        private const val CHANNEL_ID = "openstation_music"
        private const val NOTIFICATION_ID = 0x51A7
        private const val STOP_DELAY_MS = 5 * 60 * 1000L
        private const val MAX_COVER_PX = 320

        private const val EXTRA_BASE_URL = "base_url"

        private const val ACTION_PLAY_PAUSE = "com.openstation.mobile.PLAY_PAUSE"
        private const val ACTION_PREV = "com.openstation.mobile.PREV"
        private const val ACTION_NEXT = "com.openstation.mobile.NEXT"
        private const val ACTION_LIKE = "com.openstation.mobile.LIKE"
        private const val ACTION_ALICE = "com.openstation.mobile.ALICE"

        private const val REQUEST_CONTENT = 100
        private const val REQUEST_LIKE = 101
        private const val REQUEST_PREV = 102
        private const val REQUEST_PLAY = 103
        private const val REQUEST_NEXT = 104
        private const val REQUEST_ALICE = 105

        fun start(context: Context, baseUrl: String) {
            try {
                context.startService(
                    Intent(context, PlaybackService::class.java)
                        .putExtra(EXTRA_BASE_URL, baseUrl)
                )
            } catch (e: Exception) {
                Log.w(TAG, "Cannot start playback service", e)
            }
        }
    }
}
