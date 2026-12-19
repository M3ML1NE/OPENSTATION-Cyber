package com.openstation.launcher

import android.annotation.SuppressLint
import android.app.Activity
import android.app.AlertDialog
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.net.ConnectivityManager
import android.net.http.SslError
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.text.InputType
import android.text.TextUtils
import android.util.TypedValue
import android.util.Base64
import android.util.Log
import android.view.Gravity
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputMethodManager
import android.webkit.ConsoleMessage
import android.webkit.CookieManager
import android.webkit.SslErrorHandler
import android.webkit.WebChromeClient
import android.webkit.WebResourceError
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.EditText
import android.widget.BaseAdapter
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ListView
import android.widget.ProgressBar
import android.widget.HorizontalScrollView
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.net.HttpURLConnection
import java.net.URL
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.concurrent.thread
import kotlin.math.max
import kotlin.math.min

class YandexMusicActivity : Activity() {

    companion object {
        private const val TAG = "YandexMusicAct"
        private const val MUSIC_API = "http://127.0.0.1:8080/api/music/provider"
        const val ACTION_MUSIC_CMD = "com.openstation.launcher.MUSIC_CMD"
    }

    private data class IconBtnViews(
        val root: FrameLayout,
        val icon: ImageView
    )

    private val handler = Handler(Looper.getMainLooper())
    private val providerWorker = Executors.newSingleThreadExecutor()
    private lateinit var yandexProvider: TextView
    private lateinit var soundcloudProvider: TextView
    private lateinit var spotifyProvider: TextView
    private lateinit var yandexBody: View
    private lateinit var providerContent: LinearLayout
    private var spotifyView: WebView? = null
    private var soundcloudView: WebView? = null
    private var scLoginDialog: AlertDialog? = null
    private var selectedProvider = "yandex"
    private var providerChange = 0
    private var explicitYandex = false
    private var activeTab = "wave" // "wave", "search", "collection", "auth"
    private var collectionMode = "likes" // "likes", "playlists", "chart"
    private lateinit var btnColPlaylists: View

    private lateinit var tvAcctBadge: TextView
    private lateinit var tabWave: LinearLayout
    private lateinit var tabSearch: LinearLayout
    private lateinit var tabCollection: LinearLayout
    private lateinit var tabAuth: LinearLayout

    // Hero player views (cover, track, transport)
    private lateinit var ivCover: ImageView
    private lateinit var viewCoverRim: View
    private var passportDialog: AlertDialog? = null
    private lateinit var tvSourceBadge: TextView
    private lateinit var tvCodecBadge: TextView
    private lateinit var tvTrackTitle: TextView
    private lateinit var tvTrackArtist: TextView
    private lateinit var progressTrack: ProgressBar
    private lateinit var tvTimePos: TextView
    private lateinit var tvTimeDur: TextView
    private lateinit var btnPrev: IconBtnViews
    private lateinit var btnPlayPause: IconBtnViews
    private lateinit var btnNext: IconBtnViews
    private lateinit var btnLike: IconBtnViews
    private lateinit var btnDislike: IconBtnViews
    private lateinit var btnShuffle: IconBtnViews
    private lateinit var btnMyWaveHero: LinearLayout
    private lateinit var tvErrorLine: TextView

    // Right column containers
    private lateinit var rightContainer: FrameLayout
    private lateinit var viewWave: LinearLayout
    private lateinit var viewSearch: LinearLayout
    private lateinit var viewCollection: LinearLayout
    private lateinit var viewAuth: ScrollView

    // Wave tab views
    private val moodBtns = LinkedHashMap<String, LinearLayout>()
    private lateinit var waveQueueList: LinearLayout
    private lateinit var tvWaveStatus: TextView

    // Search tab views
    private lateinit var etSearch: EditText
    private lateinit var searchList: LinearLayout
    private lateinit var tvSearchStatus: TextView

    // Collection tab views
    private lateinit var btnColLikes: LinearLayout
    private lateinit var btnColChart: LinearLayout
    private lateinit var btnColPlayAll: LinearLayout
    private lateinit var collectionList: ListView
    private var collectionRequestId = 0
    private lateinit var tvColStatus: TextView

    // Auth & settings tab views
    private lateinit var tvAuthSummary: TextView
    private lateinit var btnAuthLogout: LinearLayout
    private lateinit var btnQualityNormal: TextView
    private lateinit var ivWebQr: ImageView
    private lateinit var tvWebHint: TextView

    private var lastRenderedCoverUrl = ""
    private var lastQueueSignature = ""
    private var collectionTracks: List<YmTrack> = emptyList()
    private var searchTracks: List<YmTrack> = emptyList()
    private var lastSnapshot: YmPlayerSnapshot = YmPlayerSnapshot()

    private val stateReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            val jsonStr = intent?.getStringExtra(YandexMusicPlayer.EXTRA_SNAPSHOT_JSON) ?: return
            try {
                val snap = YmPlayerSnapshot.fromJson(org.json.JSONObject(jsonStr))
                renderSnapshot(snap)
            } catch (_: Throwable) {}
        }
    }

    private val networkReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            if (::ivWebQr.isInitialized && ::tvWebHint.isInitialized) updateWebQrInfo()
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        StationAudioService.ensureStarted(this)

        buildUi()
        handleIntentExtras(intent)

        try {
            registerReceiverCompat(stateReceiver, IntentFilter(YandexMusicPlayer.ACTION_MUSIC_STATE), exported = false)
        } catch (_: Throwable) {}
        try {
            registerReceiverCompat(networkReceiver, IntentFilter(ConnectivityManager.CONNECTIVITY_ACTION), exported = true)
        } catch (_: Throwable) {}

        refreshFromService()
    }

    override fun onNewIntent(intent: Intent?) {
        super.onNewIntent(intent)
        handleIntentExtras(intent)
        if (!explicitYandex) refreshProvider()
    }

    override fun onResume() {
        super.onResume()
        StationAudioService.ensureStarted(this)
        refreshFromService()
        if (!explicitYandex) refreshProvider()
        if (selectedProvider == "spotify") {
            spotifyView?.onResume()
            spotifyView?.evaluateJavascript("window.spotifyVisible && window.spotifyVisible(true)", null)
        } else if (selectedProvider == "soundcloud") {
            soundcloudView?.onResume()
            soundcloudView?.evaluateJavascript("window.scVisible && window.scVisible(true)", null)
        }
    }

    override fun onPause() {
        spotifyView?.evaluateJavascript("window.spotifyVisible && window.spotifyVisible(false)", null)
        spotifyView?.onPause()
        soundcloudView?.evaluateJavascript("window.scVisible && window.scVisible(false)", null)
        soundcloudView?.onPause()
        super.onPause()
    }

    override fun onDestroy() {
        handler.removeCallbacksAndMessages(null)
        providerWorker.shutdownNow()
        spotifyView?.let { view ->
            providerContent.removeView(view)
            view.destroy()
        }
        spotifyView = null
        soundcloudView?.let { view ->
            providerContent.removeView(view)
            view.destroy()
        }
        soundcloudView = null
        scLoginDialog?.dismiss()
        passportDialog?.dismiss()
        qrAuthDialog?.dismiss()
        try { unregisterReceiver(stateReceiver) } catch (_: Throwable) {}
        try { unregisterReceiver(networkReceiver) } catch (_: Throwable) {}
        super.onDestroy()
    }

    private fun handleIntentExtras(intent: Intent?) {
        val tok = intent?.getStringExtra("oauth_token")
        if (!tok.isNullOrBlank()) {
            player()?.setOAuthToken(tok, autoResumeMyWave = false)
        }
        val tab = intent?.getStringExtra("tab")
        val explicitProvider = intent?.getStringExtra("provider")?.trim()?.lowercase()
        val hasProv = explicitProvider == "yandex" || explicitProvider == "soundcloud" || explicitProvider == "spotify"
        val openScLogin = intent?.getBooleanExtra("open_sc_login", false) == true
        explicitYandex = hasProv || openScLogin || !tok.isNullOrBlank() || !tab.isNullOrBlank() || intent?.getBooleanExtra("open_login", false) == true
        if (hasProv) {
            selectProvider(explicitProvider!!, persist = true)
        } else if (openScLogin) {
            selectProvider("soundcloud", persist = false)
        } else if (explicitYandex) {
            selectProvider("yandex", persist = false)
        }
        if (!tab.isNullOrBlank() && tab in listOf("wave", "search", "collection", "auth")) {
            switchTab(tab)
        }
        if (intent?.getBooleanExtra("open_login", false) == true) {
            intent.removeExtra("open_login")
            switchTab("auth")
            openQrDeviceAuthDialog()
        }
        if (openScLogin) {
            intent?.removeExtra("open_sc_login")
            handler.post { openSoundCloudLoginDialog() }
        }
    }

    private fun player(): YandexMusicPlayer? = StationAudioService.instance?.musicPlayer

    private fun refreshFromService() {
        val p = player()
        if (p != null) {
            renderSnapshot(p.getSnapshot())
        } else {
            handler.postDelayed({
                player()?.let { renderSnapshot(it.getSnapshot()) }
            }, 350L)
        }
    }

    private fun sendServiceCmd(cmd: String, extras: (Intent.() -> Unit)? = null) {
        val i = Intent(this, StationAudioService::class.java).apply {
            action = StationAudioService.ACTION_MUSIC_CMD
            putExtra("cmd", cmd)
            extras?.invoke(this)
        }
        try {
            startForegroundService(i)
        } catch (_: Throwable) {}
    }

    private fun dp(v: Int): Int =
        TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v.toFloat(), resources.displayMetrics).toInt()

    private fun providerRequest(value: String? = null): JSONObject {
        val connection = (URL(MUSIC_API).openConnection() as HttpURLConnection).apply {
            connectTimeout = 3000
            readTimeout = 3000
            if (value != null) {
                requestMethod = "POST"
                setRequestProperty("Content-Type", "application/json")
                doOutput = true
            }
        }
        try {
            if (value != null) {
                connection.outputStream.use { stream ->
                    stream.write(JSONObject().put("provider", value).toString().toByteArray(Charsets.UTF_8))
                }
            }
            return connection.inputStream.bufferedReader().use { JSONObject(it.readText()) }
        } finally {
            connection.disconnect()
        }
    }

    private fun refreshProvider() {
        val change = providerChange
        providerWorker.execute {
            val current = runCatching { providerRequest().optString("provider", "yandex") }.getOrNull()
            handler.post {
                if (!isDestroyed && !explicitYandex && change == providerChange && current != null)
                    selectProvider(current, persist = false)
            }
        }
    }

    private fun selectProvider(value: String, persist: Boolean) {
        val nextProv = when (value.trim().lowercase()) {
            "spotify" -> "spotify"
            "soundcloud" -> "soundcloud"
            else -> "yandex"
        }
        selectedProvider = nextProv
        val isYandex = nextProv == "yandex"
        val isSpotify = nextProv == "spotify"
        val isSc = nextProv == "soundcloud"
        yandexProvider.isSelected = isYandex
        soundcloudProvider.isSelected = isSc
        spotifyProvider.isSelected = isSpotify
        yandexBody.visibility = if (isYandex) View.VISIBLE else View.GONE
        for (view in listOf(tabWave, tabSearch, tabCollection, tabAuth, tvAcctBadge))
            view.visibility = if (isYandex) View.VISIBLE else View.GONE
        if (isSpotify) {
            if (spotifyView == null) spotifyView = createSpotifyView()
            spotifyView?.visibility = View.VISIBLE
            spotifyView?.onResume()
            spotifyView?.evaluateJavascript("window.spotifyVisible && window.spotifyVisible(true)", null)
        } else {
            spotifyView?.evaluateJavascript("window.spotifyVisible && window.spotifyVisible(false)", null)
            spotifyView?.onPause()
            spotifyView?.visibility = View.GONE
        }
        if (isSc) {
            if (soundcloudView == null) soundcloudView = createSoundCloudView()
            soundcloudView?.visibility = View.VISIBLE
            soundcloudView?.onResume()
            soundcloudView?.evaluateJavascript("window.scVisible && window.scVisible(true)", null)
        } else {
            soundcloudView?.evaluateJavascript("window.scVisible && window.scVisible(false)", null)
            soundcloudView?.onPause()
            soundcloudView?.visibility = View.GONE
        }
        if (!persist) return
        explicitYandex = false
        val choice = ++providerChange
        val provider = selectedProvider
        providerWorker.execute {
            if (runCatching { providerRequest(provider) }.isFailure) {
                handler.post {
                    if (!isDestroyed && choice == providerChange)
                        Toast.makeText(this, "Не удалось сохранить выбор сервиса", Toast.LENGTH_SHORT).show()
                }
            }
        }
    }

    @SuppressLint("SetJavaScriptEnabled")
    private fun createSpotifyView(): WebView = WebView(this).apply {
        setBackgroundColor(Color.TRANSPARENT)
        settings.javaScriptEnabled = true
        settings.allowFileAccess = false
        settings.allowContentAccess = false
        isFocusable = true
        webViewClient = object : WebViewClient() {
            override fun shouldOverrideUrlLoading(view: WebView, request: WebResourceRequest): Boolean {
                val uri = request.url
                if (uri.scheme == "http" && uri.host == "127.0.0.1" && uri.port == 8080) return false
                if (uri.scheme == "https" && uri.host in setOf("open.spotify.com", "developer.spotify.com")) {
                    runCatching { startActivity(Intent(Intent.ACTION_VIEW, uri)) }.onFailure {
                        Toast.makeText(this@YandexMusicActivity, "Откройте эту ссылку в веб-пульте", Toast.LENGTH_SHORT).show()
                    }
                }
                return true
            }

            override fun onPageFinished(view: WebView, url: String) {
                val home = SetupAddress.webUrl(detectLocalIp()) ?: return
                val link = "$home/?music=spotify"
                val image = QrGenerator.generateBitmap(link, dp(152)) ?: return
                val buffer = ByteArrayOutputStream()
                image.compress(Bitmap.CompressFormat.PNG, 100, buffer)
                val png = Base64.encodeToString(buffer.toByteArray(), Base64.NO_WRAP)
                view.evaluateJavascript("window.setSpotifySetupQr && window.setSpotifySetupQr(${JSONObject.quote(link)},${JSONObject.quote(png)})", null)
            }
        }
        providerContent.addView(this, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
        loadUrl("http://127.0.0.1:8080/spotify.html?tv=1")
    }

    private fun clearScCookies() {
        val cm = CookieManager.getInstance()
        val exp = "oauth_token=; Expires=Thu, 01 Jan 1970 00:00:00 GMT; Path=/"
        for (dom in listOf(
            "https://soundcloud.com",
            "https://m.soundcloud.com",
            "https://secure.soundcloud.com",
            "https://api-v2.soundcloud.com"
        )) {
            cm.setCookie(dom, exp)
            cm.setCookie(dom, "$exp; Domain=.soundcloud.com")
        }
        cm.flush()
    }

    private inner class OpenStationScBridge {
        @android.webkit.JavascriptInterface
        fun openSignIn() {
            handler.post { openSoundCloudLoginDialog() }
        }

        @android.webkit.JavascriptInterface
        fun onSignOut() {
            handler.post {
                clearScCookies()
                StationAudioService.instance?.soundCloudPlayer?.refreshAccountAsync()
            }
        }
    }

    @SuppressLint("SetJavaScriptEnabled")
    private fun createSoundCloudView(): WebView = WebView(this).apply {
        setBackgroundColor(Color.TRANSPARENT)
        settings.javaScriptEnabled = true
        settings.domStorageEnabled = true
        settings.allowFileAccess = false
        settings.allowContentAccess = false
        isFocusable = true
        addJavascriptInterface(OpenStationScBridge(), "OpenStationScBridge")
        webChromeClient = object : WebChromeClient() {
            override fun onConsoleMessage(cm: ConsoleMessage): Boolean {
                if (cm.messageLevel() == ConsoleMessage.MessageLevel.ERROR || cm.messageLevel() == ConsoleMessage.MessageLevel.WARNING) {
                    Log.w("SCWebView", "console ${cm.messageLevel()}: ${cm.message()} (${cm.sourceId()}:${cm.lineNumber()})")
                }
                return super.onConsoleMessage(cm)
            }
        }
        webViewClient = object : WebViewClient() {
            override fun onReceivedError(view: WebView, request: WebResourceRequest, error: WebResourceError) {
                Log.w("SCWebView", "err ${error.errorCode} ${error.description} url=${request.url}")
                super.onReceivedError(view, request, error)
            }

            override fun onReceivedHttpError(view: WebView, request: WebResourceRequest, errorResponse: WebResourceResponse) {
                Log.w("SCWebView", "http ${errorResponse.statusCode} ${errorResponse.reasonPhrase} url=${request.url}")
                super.onReceivedHttpError(view, request, errorResponse)
            }

            override fun onReceivedSslError(view: WebView, handler: SslErrorHandler, error: SslError) {
                Log.w("SCWebView", "ssl err=${error.primaryError} url=${error.url} cert=${error.certificate}")
                super.onReceivedSslError(view, handler, error)
            }

            override fun shouldOverrideUrlLoading(view: WebView, request: WebResourceRequest): Boolean {
                val uri = request.url
                if (uri.scheme == "http" && uri.host == "127.0.0.1" && uri.port == 8080) return false
                if (uri.scheme == "https" && (uri.host?.endsWith("soundcloud.com") == true)) {
                    runCatching { startActivity(Intent(Intent.ACTION_VIEW, uri)) }.onFailure {
                        Toast.makeText(this@YandexMusicActivity, "Откройте ссылку в веб-панели", Toast.LENGTH_SHORT).show()
                    }
                }
                return true
            }

            override fun onPageFinished(view: WebView, url: String) {
                view.evaluateJavascript(
                    "window.scVisible && window.scVisible(${selectedProvider == "soundcloud"})",
                    null
                )
            }
        }
        providerContent.addView(this, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
        loadUrl("http://127.0.0.1:8080/soundcloud.html?tv=1")
    }

    private fun buildUi() {
        val rootFrame = FrameLayout(this)

        // Wallpaper Backdrop + subtle dark acoustic scrim
        val ivBg = ImageView(this).apply {
            LiquidGlassKit.ensureInitialized(this@YandexMusicActivity)
            val wall = LiquidGlassKit.sharpWallpaper
            if (wall != null && !wall.isRecycled) {
                setImageBitmap(wall)
            } else {
                setImageResource(R.drawable.wall_alpine_twilight)
            }
            scaleType = ImageView.ScaleType.CENTER_CROP
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        val scrim = View(this).apply {
            background = GradientDrawable(
                GradientDrawable.Orientation.TOP_BOTTOM,
                intArrayOf(
                    Color.parseColor("#66050811"),
                    Color.parseColor("#2A050811"),
                    Color.parseColor("#77050811")
                )
            )
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        rootFrame.addView(ivBg)
        rootFrame.addView(scrim)

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(24), dp(14), dp(24), dp(16))
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        providerContent = root
        rootFrame.addView(root)

        // ===== 1. TOP BAR =====
        val topBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, 0, 0, dp(12))
        }

        val brandCol = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        yandexProvider = makeTextPill("Яндекс Музыка") { selectProvider("yandex", persist = true) }.apply {
            isSelected = true
        }
        soundcloudProvider = makeTextPill("SoundCloud") { selectProvider("soundcloud", persist = true) }
        spotifyProvider = makeTextPill("Spotify") { selectProvider("spotify", persist = true) }
        val radioProvider = makeTextPill("Радио") {
            try {
                startActivity(Intent(this, RadioActivity::class.java).apply {
                    addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP)
                })
                finish()
            } catch (_: Throwable) {}
        }
        tvAcctBadge = makeTextPill("Проверка...") { switchTab("auth") }.apply {
            textSize = 11.5f
            setPadding(dp(10), dp(4), dp(10), dp(4))
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                marginEnd = dp(6)
            }
        }
        listOf(yandexProvider, soundcloudProvider, spotifyProvider, radioProvider).forEach {
            it.setPadding(dp(7), dp(7), dp(7), dp(7))
            brandCol.addView(it)
        }
        brandCol.addView(tvAcctBadge)

        val tabsRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        tabWave = makeIconTextPill(R.drawable.ic_wave, "Моя волна", Color.parseColor("#E8C686")) { switchTab("wave") }
        tabSearch = makeIconTextPill(R.drawable.ic_search, "Поиск", Color.parseColor("#38BDF8")) { switchTab("search") }
        tabCollection = makeIconTextPill(R.drawable.ic_heart_filled, "Коллекция", null) { switchTab("collection") }
        tabAuth = makeIconTextPill(R.drawable.ic_settings, "Вход", Color.parseColor("#CBD5E1")) { switchTab("auth") }
        val btnBackHome = makeIconTextPill(R.drawable.ic_home, "Домой", Color.parseColor("#F1F5F9")) { finish() }.apply {
            (layoutParams as LinearLayout.LayoutParams).marginEnd = 0
        }

        listOf(tabWave, tabSearch, tabCollection, tabAuth, btnBackHome).forEach {
            it.setPadding(dp(7), dp(6), dp(7), dp(6))
            tabsRow.addView(it)
        }

        topBar.addView(brandCol)
        topBar.addView(tabsRow)
        root.addView(scrollableTabs(topBar))

        // ===== 2. MAIN TWO-COLUMN CONTENT =====
        val bodyRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
        }
        yandexBody = bodyRow

        // --- LEFT: HERO VINYL PLAYER (BORK x Duo Max) ---
        val heroCardContainer = FrameLayout(this).apply {
            setBackgroundResource(R.drawable.bg_card_bork_hero)
            clipToOutline = true
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 0.42f).apply {
                marginEnd = dp(14)
            }
        }

        val ivWaveHeaderBg = ImageView(this).apply {
            setImageResource(R.drawable.hero_wave_texture)
            scaleType = ImageView.ScaleType.CENTER_CROP
            alpha = 0.28f
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        val heroFade = View(this).apply {
            background = GradientDrawable(
                GradientDrawable.Orientation.TOP_BOTTOM,
                intArrayOf(
                    Color.parseColor("#24080D16"),
                    Color.parseColor("#9A080D16"),
                    Color.parseColor("#E0080D16")
                )
            )
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        heroCardContainer.addView(ivWaveHeaderBg)
        heroCardContainer.addView(heroFade)

        val heroScroll = ScrollView(this).apply {
            isVerticalScrollBarEnabled = false
            isFillViewport = true
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        val heroCard = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(dp(18), dp(16), dp(18), dp(16))
        }

        val badgesRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = dp(12)
            }
        }
        tvSourceBadge = TextView(this).apply {
            text = "МОЯ ВОЛНА"
            gravity = Gravity.CENTER
            maxLines = 2
            ellipsize = TextUtils.TruncateAt.END
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            setTextColor(Color.parseColor("#38BDF8"))
            textSize = 10.5f
            typeface = Typeface.DEFAULT_BOLD
            letterSpacing = 0.05f
            setPadding(dp(10), dp(3), dp(10), dp(3))
            background = GradientDrawable().apply {
                setColor(Color.parseColor("#2238BDF8"))
                setStroke(dp(1), Color.parseColor("#5538BDF8"))
                cornerRadius = dp(999).toFloat()
            }
        }
        tvCodecBadge = TextView(this).apply {
            text = ""
            visibility = View.GONE
            setTextColor(Color.parseColor("#E8C686"))
            textSize = 10.5f
            typeface = Typeface.DEFAULT_BOLD
            setPadding(dp(9), dp(3), dp(9), dp(3))
            background = GradientDrawable().apply {
                setColor(Color.parseColor("#26E8C686"))
                setStroke(dp(1), Color.parseColor("#55E8C686"))
                cornerRadius = dp(999).toFloat()
            }
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                marginStart = dp(6)
            }
        }
        badgesRow.addView(tvSourceBadge)
        badgesRow.addView(tvCodecBadge)

        // Flat cover, same look as the Music home screen (no skeuomorphic vinyl behind it).
        val coverStage = FrameLayout(this).apply {
            elevation = dp(12).toFloat()
            outlineProvider = object : android.view.ViewOutlineProvider() {
                override fun getOutline(view: View, outline: android.graphics.Outline) {
                    outline.setRoundRect(0, 0, view.width, view.height, dp(18).toFloat())
                }
            }
            layoutParams = LinearLayout.LayoutParams(dp(176), dp(176)).apply {
                bottomMargin = dp(14)
            }
        }
        ivCover = ImageView(this).apply {
            setImageResource(R.drawable.cover_placeholder)
            scaleType = ImageView.ScaleType.FIT_XY
            SpatialUiKit.clipRounded(this, 18)
            background = null
            layoutParams = FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
        }
        viewCoverRim = View(this).apply {
            visibility = View.GONE
            background = GradientDrawable().apply {
                setColor(Color.TRANSPARENT)
                setStroke(dp(1), Color.parseColor("#33FFFFFF"))
                cornerRadius = dp(18).toFloat()
            }
            layoutParams = FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
        }
        coverStage.addView(ivCover)
        coverStage.addView(viewCoverRim)

        tvTrackTitle = TextView(this).apply {
            text = "Готово к запуску"
            setTextColor(Color.WHITE)
            textSize = 18.5f
            typeface = Typeface.create("sans-serif-medium", Typeface.BOLD)
            gravity = Gravity.CENTER
            maxLines = 2
            ellipsize = TextUtils.TruncateAt.END
        }
        tvTrackArtist = TextView(this).apply {
            text = "Нажмите «Моя волна» или скажите «${LiveOrbState.effectiveName()}»"
            setTextColor(Color.parseColor("#94A3B8"))
            textSize = 13f
            gravity = Gravity.CENTER
            maxLines = 2
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, dp(3), 0, dp(10))
        }

        progressTrack = ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply {
            max = 1000
            progress = 0
            progressDrawable = getDrawable(R.drawable.bg_progress_gold)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(5)).apply {
                bottomMargin = dp(4)
            }
        }

        val timeRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = dp(12)
            }
        }
        tvTimePos = TextView(this).apply {
            text = "0:00"
            setTextColor(Color.parseColor("#94A3B8"))
            textSize = 11.5f
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        tvTimeDur = TextView(this).apply {
            text = "0:00"
            setTextColor(Color.parseColor("#94A3B8"))
            textSize = 11.5f
            gravity = Gravity.END
        }
        timeRow.addView(tvTimePos)
        timeRow.addView(tvTimeDur)

        val ctrlRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            // The focused control scales to 108% beyond the measured row.
            clipChildren = false
            clipToPadding = false
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = dp(12)
            }
        }
        btnPrev = makeCtrlIconBtn(R.drawable.ic_prev, Color.WHITE) { doPlayerAction("PREV") }
        btnPlayPause = makeCtrlIconBtn(R.drawable.ic_play, Color.parseColor("#E8C686")) { doPlayerAction("PLAY_PAUSE") }
        btnNext = makeCtrlIconBtn(R.drawable.ic_next, Color.WHITE) { doPlayerAction("NEXT") }
        btnLike = makeCtrlIconBtn(R.drawable.ic_heart_outline, null) { doPlayerAction("LIKE") }
        btnDislike = makeCtrlIconBtn(R.drawable.ic_dislike, Color.parseColor("#94A3B8")) { doPlayerAction("DISLIKE") }
        btnShuffle = makeCtrlIconBtn(R.drawable.ic_shuffle, Color.parseColor("#94A3B8")) { doPlayerAction("SHUFFLE") }
        listOf(btnPrev, btnPlayPause, btnNext, btnLike, btnDislike, btnShuffle).forEachIndexed { idx, btn ->
            btn.root.layoutParams = LinearLayout.LayoutParams(dp(42), dp(40)).apply {
                if (idx < 5) marginEnd = dp(6)
            }
            ctrlRow.addView(btn.root)
        }

        btnMyWaveHero = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            setPadding(dp(18), dp(10), dp(18), dp(10))
            setBackgroundResource(R.drawable.bg_pill_gold)
            isFocusable = true
            isClickable = true
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(42))
            setOnFocusChangeListener { v, hasFocus ->
                v.animate().scaleX(if (hasFocus) 1.03f else 1f).scaleY(if (hasFocus) 1.03f else 1f).setDuration(90).start()
            }
            setOnClickListener {
                startMyWave(lastSnapshot.waveMood)
            }
            val ivW = ImageView(this@YandexMusicActivity).apply {
                val d = getDrawable(R.drawable.ic_wave)?.mutate()
                d?.setTint(Color.parseColor("#0B0F17"))
                setImageDrawable(d)
                layoutParams = LinearLayout.LayoutParams(dp(18), dp(18)).apply {
                    marginEnd = dp(8)
                }
            }
            val tvW = TextView(this@YandexMusicActivity).apply {
                text = "МОЯ ВОЛНА"
                setTextColor(Color.parseColor("#0B0F17"))
                textSize = 14f
                typeface = Typeface.DEFAULT_BOLD
                letterSpacing = 0.05f
            }
            addView(ivW)
            addView(tvW)
        }

        tvErrorLine = TextView(this).apply {
            visibility = View.GONE
            setTextColor(Color.parseColor("#FCA5A5"))
            textSize = 11.5f
            gravity = Gravity.CENTER
            setPadding(0, dp(8), 0, 0)
        }

        heroCard.addView(badgesRow)
        heroCard.addView(coverStage)
        heroCard.addView(tvTrackTitle)
        heroCard.addView(tvTrackArtist)
        heroCard.addView(progressTrack)
        heroCard.addView(timeRow)
        heroCard.addView(ctrlRow)
        heroCard.addView(btnMyWaveHero)
        heroCard.addView(tvErrorLine)
        heroScroll.addView(heroCard)
        heroCardContainer.addView(heroScroll)

        // --- RIGHT: TABS CONTENT (Duo Max Frosted Glass Panel) ---
        rightContainer = FrameLayout(this).apply {
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 0.58f)
            setPadding(dp(16), dp(14), dp(16), dp(14))
            setBackgroundResource(R.drawable.bg_card_duo_widget)
        }

        viewWave = buildWaveTab()
        viewSearch = buildSearchTab()
        viewCollection = buildCollectionTab()
        viewAuth = buildAuthTab()

        rightContainer.addView(viewWave)
        rightContainer.addView(viewSearch)
        rightContainer.addView(viewCollection)
        rightContainer.addView(viewAuth)

        bodyRow.addView(heroCardContainer)
        bodyRow.addView(rightContainer)
        root.addView(bodyRow)

        setContentView(rootFrame)
        switchTab(activeTab)
        btnMyWaveHero.post { btnMyWaveHero.requestFocus() }
    }

    private fun buildWaveTab(): LinearLayout {
        val panel = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }

        val moodTitle = TextView(this).apply {
            text = "НАСТРОЕНИЕ ВОЛНЫ"
            setTextColor(Color.parseColor("#8FA3BF"))
            textSize = 11f
            letterSpacing = 0.08f
            typeface = Typeface.DEFAULT_BOLD
            setPadding(dp(2), 0, 0, dp(7))
        }

        // All 5 3D Glass Medallion Mood Cards fit evenly across width without clipping!
        val moodRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                bottomMargin = dp(12)
            }
        }
        // Flat chips: vector icon in the mood's colour + label (no 3D medallions).
        data class Mood(val mood: YmWaveMood, val iconRes: Int, val label: String, val tint: String)
        val moods = listOf(
            Mood(YmWaveMood.ANY, R.drawable.ic_wave, "Моя волна", "#F59E0B"),
            Mood(YmWaveMood.ENERGETIC, R.drawable.ic_sp_bolt, "Бодрая", "#F97316"),
            Mood(YmWaveMood.FUN, R.drawable.ic_mood_fun, "Весёлая", "#EC4899"),
            Mood(YmWaveMood.CALM, R.drawable.ic_mood_calm, "Спокойная", "#38BDF8"),
            Mood(YmWaveMood.SAD, R.drawable.ic_mood_sad, "Грустная", "#818CF8")
        )
        moods.forEachIndexed { idx, (mood, iconRes, shortLabel, tintHex) ->
            val card = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER
                setPadding(dp(6), 0, dp(6), 0)
                setBackgroundResource(R.drawable.bg_pill)
                isFocusable = true
                isClickable = true
                layoutParams = LinearLayout.LayoutParams(0, dp(38), 1f).apply {
                    if (idx < moods.lastIndex) marginEnd = dp(6)
                }
                setOnFocusChangeListener { v, hasFocus ->
                    v.animate().scaleX(if (hasFocus) 1.05f else 1f).scaleY(if (hasFocus) 1.05f else 1f).setDuration(90).start()
                }
                setOnClickListener { startMyWave(mood.key) }

                val iv = ImageView(this@YandexMusicActivity).apply {
                    val d = getDrawable(iconRes)?.mutate()
                    d?.setTint(Color.parseColor(tintHex))
                    setImageDrawable(d)
                    scaleType = ImageView.ScaleType.FIT_CENTER
                    layoutParams = LinearLayout.LayoutParams(dp(15), dp(15)).apply {
                        marginEnd = dp(6)
                    }
                }
                val tv = TextView(this@YandexMusicActivity).apply {
                    text = shortLabel
                    setTextColor(Color.parseColor("#F1F5F9"))
                    textSize = 11f
                    typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                    gravity = Gravity.CENTER
                    maxLines = 1
                    ellipsize = TextUtils.TruncateAt.END
                }
                addView(iv)
                addView(tv)
            }
            moodBtns[mood.key] = card
            moodRow.addView(card)
        }

        val qHeader = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, 0, 0, dp(8))
        }
        tvWaveStatus = TextView(this).apply {
            text = "Очередь воспроизведения"
            setTextColor(Color.WHITE)
            textSize = 14.5f
            typeface = Typeface.DEFAULT_BOLD
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        val btnRestartWave = makeIconTextPill(R.drawable.ic_refresh, "Перезапустить", Color.parseColor("#E8C686")) {
            startMyWave(lastSnapshot.waveMood)
        }.apply {
            (layoutParams as LinearLayout.LayoutParams).marginEnd = 0
        }
        qHeader.addView(tvWaveStatus)
        qHeader.addView(btnRestartWave)

        val scroll = ScrollView(this).apply {
            isVerticalScrollBarEnabled = false
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
        }
        waveQueueList = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        scroll.addView(waveQueueList)

        panel.addView(moodTitle)
        panel.addView(moodRow)
        panel.addView(qHeader)
        panel.addView(scroll)
        return panel
    }

    private fun buildSearchTab(): LinearLayout {
        val panel = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            visibility = View.GONE
        }

        val searchRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, 0, 0, dp(10))
        }
        etSearch = EditText(this).apply {
            hint = "Исполнитель, трек или настроение..."
            setHintTextColor(Color.parseColor("#64748B"))
            setTextColor(Color.WHITE)
            textSize = 14f
            setSingleLine(true)
            imeOptions = EditorInfo.IME_ACTION_SEARCH
            setPadding(dp(12), dp(9), dp(12), dp(9))
            background = GradientDrawable().apply {
                setColor(Color.parseColor("#CC141E30"))
                setStroke(dp(1), Color.parseColor("#44E8C686"))
                cornerRadius = dp(12).toFloat()
            }
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                marginEnd = dp(8)
            }
            setOnEditorActionListener { _, actionId, event ->
                if (actionId == EditorInfo.IME_ACTION_SEARCH ||
                    (event != null && event.keyCode == KeyEvent.KEYCODE_ENTER && event.action == KeyEvent.ACTION_DOWN)
                ) {
                    performSearch()
                    true
                } else {
                    false
                }
            }
        }
        val btnFind = makeIconTextPill(R.drawable.ic_search, "Найти", Color.parseColor("#38BDF8")) { performSearch() }.apply {
            (layoutParams as LinearLayout.LayoutParams).marginEnd = 0
        }
        searchRow.addView(etSearch)
        searchRow.addView(btnFind)

        tvSearchStatus = TextView(this).apply {
            text = "Введите запрос или скажите «${LiveOrbState.effectiveName()}, включи Кино»"
            setTextColor(Color.parseColor("#94A3B8"))
            textSize = 12.5f
            setPadding(0, 0, 0, dp(8))
        }

        val scroll = ScrollView(this).apply {
            isVerticalScrollBarEnabled = false
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
        }
        searchList = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        scroll.addView(searchList)

        panel.addView(searchRow)
        panel.addView(tvSearchStatus)
        panel.addView(scroll)
        return panel
    }

    private fun scrollableTabs(row: LinearLayout) = HorizontalScrollView(this).apply {
        isHorizontalScrollBarEnabled = false
        isFillViewport = true
        clipToPadding = false
        setPadding(dp(3), dp(2), dp(3), 0)
        addView(row, FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT))
    }

    private fun buildCollectionTab(): LinearLayout {
        val panel = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            visibility = View.GONE
        }

        val topRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, 0, 0, dp(10))
        }
        btnColLikes = makeIconTextPill(R.drawable.ic_heart_filled, "Мне нравится", null) {
            collectionMode = "likes"
            loadCollection()
        }
        btnColPlaylists = makeIconTextPill(R.drawable.ic_sp_note, "Плейлисты", null) {
            collectionMode = "playlists"
            loadCollection()
        }
        btnColChart = makeIconTextPill(R.drawable.ic_chart, "Топ Чарт", null) {
            collectionMode = "chart"
            loadCollection()
        }
        btnColPlayAll = makeIconTextPill(R.drawable.ic_play, "Включить список", Color.parseColor("#E8C686")) {
            if (collectionTracks.isNotEmpty() && collectionMode != "playlists") {
                val lbl = if (collectionMode == "chart") "Топ Чарт" else "Мне нравится"
                player()?.playTrackList(collectionTracks, 0, collectionMode, lbl)
                switchTab("wave")
            }
        }.apply {
            (layoutParams as LinearLayout.LayoutParams).marginEnd = 0
        }
        listOf(btnColLikes, btnColPlaylists, btnColChart, btnColPlayAll).forEach {
            it.setPadding(dp(8), dp(6), dp(8), dp(6))
            topRow.addView(it)
        }

        tvColStatus = TextView(this).apply {
            text = "Загрузка..."
            setTextColor(Color.parseColor("#94A3B8"))
            textSize = 12.5f
            setPadding(0, 0, 0, dp(8))
        }

        collectionList = ListView(this).apply {
            divider = null
            dividerHeight = dp(6)
            isVerticalScrollBarEnabled = true
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
        }

        panel.addView(scrollableTabs(topRow))
        panel.addView(tvColStatus)
        panel.addView(collectionList)
        return panel
    }

    private fun buildAuthTab(): ScrollView {
        val scroll = ScrollView(this).apply {
            isVerticalScrollBarEnabled = false
            visibility = View.GONE
        }
        val panel = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }

        val tvH1 = TextView(this).apply {
            text = "АККАУНТ ЯНДЕКС МУЗЫКИ"
            setTextColor(Color.parseColor("#E8C686"))
            textSize = 11f
            letterSpacing = 0.08f
            typeface = Typeface.DEFAULT_BOLD
            setPadding(0, 0, 0, dp(6))
        }
        tvAuthSummary = TextView(this).apply {
            text = "Проверка авторизации..."
            setTextColor(Color.WHITE)
            textSize = 13.5f
            setPadding(0, 0, 0, dp(12))
        }

        val authBtns = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, 0, 0, dp(16))
        }
        val btnQrLogin = makeIconTextPill(R.drawable.ic_open_external, "Войти по QR", Color.parseColor("#38BDF8")) {
            openQrDeviceAuthDialog()
        }
        val btnBrowserLogin = makeIconTextPill(R.drawable.ic_open_external, "Браузер ТВ", null) {
            openPassportOAuthDialog()
        }
        val btnManualToken = makeIconTextPill(R.drawable.ic_key, "OAuth токен", null) {
            promptOAuthTokenDialog()
        }
        btnAuthLogout = makeIconTextPill(R.drawable.ic_hw_mic_off, "Выйти", Color.parseColor("#FCA5A5")) {
            player()?.logout()
            Toast.makeText(this, "Вышли из аккаунта Яндекс Музыки", Toast.LENGTH_SHORT).show()
        }.apply {
            (layoutParams as LinearLayout.LayoutParams).marginEnd = 0
        }
        authBtns.addView(btnQrLogin)
        authBtns.addView(btnBrowserLogin)
        authBtns.addView(btnManualToken)
        authBtns.addView(btnAuthLogout)

        val tvH2 = TextView(this).apply {
            text = "КАЧЕСТВО АУДИО"
            setTextColor(Color.parseColor("#E8C686"))
            textSize = 11f
            letterSpacing = 0.08f
            typeface = Typeface.DEFAULT_BOLD
            setPadding(0, dp(4), 0, dp(6))
        }
        val qualRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, 0, 0, dp(16))
        }
        btnQualityNormal = makeTextPill("Стандарт (MP3/AAC)") {
            player()?.let {
                it.api.setPreferredQuality("normal")
                it.emitSnapshot(forceDaemon = false)
            }
            Toast.makeText(this, "Качество: Стандарт (MP3/AAC)", Toast.LENGTH_SHORT).show()
        }
        qualRow.addView(btnQualityNormal)

        val qrBox = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(14), dp(12), dp(14), dp(12))
            setBackgroundResource(R.drawable.bg_tile)
        }
        val qrWrap = LinearLayout(this).apply {
            setPadding(dp(5), dp(5), dp(5), dp(5))
            background = GradientDrawable().apply {
                setColor(Color.WHITE)
                cornerRadius = dp(8).toFloat()
            }
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                marginEnd = dp(14)
            }
        }
        ivWebQr = ImageView(this).apply {
            layoutParams = LinearLayout.LayoutParams(dp(92), dp(92))
            scaleType = ImageView.ScaleType.FIT_CENTER
        }
        qrWrap.addView(ivWebQr)

        tvWebHint = TextView(this).apply {
            text = "Быстрая отправка токена с телефона:\nОткройте веб-пульт колонки и перейдите на вкладку «Пульт, Музыка & ТВ»."
            setTextColor(Color.parseColor("#CBD5E1"))
            textSize = 12.5f
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        qrBox.addView(qrWrap)
        qrBox.addView(tvWebHint)

        panel.addView(tvH1)
        panel.addView(tvAuthSummary)
        panel.addView(authBtns)
        panel.addView(tvH2)
        panel.addView(qualRow)
        panel.addView(qrBox)
        scroll.addView(panel)

        updateWebQrInfo()
        return scroll
    }

    private fun hideKeyboard() {
        val target = currentFocus ?: etSearch
        etSearch.clearFocus()
        val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager
        imm?.hideSoftInputFromWindow(target.windowToken, 0)
    }

    private fun pluralTracks(count: Int): String {
        val mod100 = kotlin.math.abs(count) % 100
        val mod10 = mod100 % 10
        val word = when {
            mod100 in 11..14 -> "треков"
            mod10 == 1 -> "трек"
            mod10 in 2..4 -> "трека"
            else -> "треков"
        }
        return "$count $word"
    }

    private fun switchTab(tab: String) {
        activeTab = tab
        if (tab != "search") hideKeyboard()
        viewWave.visibility = if (tab == "wave") View.VISIBLE else View.GONE
        viewSearch.visibility = if (tab == "search") View.VISIBLE else View.GONE
        viewCollection.visibility = if (tab == "collection") View.VISIBLE else View.GONE
        viewAuth.visibility = if (tab == "auth") View.VISIBLE else View.GONE

        tabWave.isSelected = (tab == "wave")
        tabSearch.isSelected = (tab == "search")
        tabCollection.isSelected = (tab == "collection")
        tabAuth.isSelected = (tab == "auth")

        when (tab) {
            "collection" -> loadCollection()
            "auth" -> updateWebQrInfo()
            "search" -> etSearch.post { etSearch.requestFocus() }
        }
    }

    private fun startMyWave(moodKey: String) {
        val p = player()
        if (p != null) {
            p.playMyWave(moodKey, "", openUiOnAuthNeeded = false)
        } else {
            sendServiceCmd("play_my_wave") { putExtra("mood", moodKey) }
        }
        switchTab("wave")
    }

    private fun doPlayerAction(act: String) {
        val p = player()
        if (p != null) {
            when (act) {
                "PLAY_PAUSE" -> p.togglePlayPause()
                "NEXT" -> p.next()
                "PREV" -> p.prev()
                "LIKE" -> p.toggleLikeCurrent()
                "DISLIKE" -> p.dislikeCurrent()
                "SHUFFLE" -> p.toggleShuffle()
                "STOP" -> p.stop()
            }
        } else {
            sendServiceCmd("action") { putExtra("action", act) }
        }
    }

    private fun performSearch() {
        val q = etSearch.text?.toString()?.trim() ?: ""
        if (q.isEmpty()) return
        tvSearchStatus.text = "Ищем «$q»..."
        searchList.removeAllViews()
        thread(isDaemon = true) {
            try {
                val api = player()?.api ?: YandexMusicApi(this)
                val res = api.searchTracks(q, limit = 30)
                handler.post {
                    searchTracks = res
                    tvSearchStatus.text = if (res.isEmpty()) "По запросу «$q» ничего не найдено" else "Найдено треков: ${res.size}"
                    renderTrackList(searchList, res, activeTrackId = lastSnapshot.currentTrack?.id) { idx ->
                        val p = player()
                        if (p != null) {
                            p.playTrackList(res, idx, "search", "Поиск: $q")
                        }
                    }
                }
            } catch (t: Throwable) {
                handler.post {
                    tvSearchStatus.text = "Ошибка поиска: ${t.message}"
                }
            }
        }
    }

    private fun loadCollection() {
        val requestedMode = collectionMode
        val requestId = ++collectionRequestId
        btnColLikes.isSelected = (collectionMode == "likes")
        btnColPlaylists.isSelected = (collectionMode == "playlists")
        btnColChart.isSelected = (collectionMode == "chart")
        tvColStatus.text = when (collectionMode) {
            "chart" -> "Загружаем Чарт..."
            "playlists" -> "Загружаем ваши плейлисты..."
            else -> "Загружаем «Мне нравится»..."
        }
        collectionTracks = emptyList()
        collectionList.adapter = null
        if (requestedMode == "playlists") {
            loadPlaylists(requestId)
            return
        }

        thread(isDaemon = true) {
            try {
                val api = player()?.api ?: YandexMusicApi(this)
                val tracks: List<YmTrack>
                val title: String
                if (requestedMode == "chart") {
                    val pair = api.getChartTracks()
                    title = "${pair.first} (${pluralTracks(pair.second.size)})"
                    tracks = pair.second
                } else {
                    if (!api.hasToken()) {
                        handler.post {
                            if (requestId != collectionRequestId) return@post
                            collectionTracks = emptyList()
                            tvColStatus.text = "Войдите в аккаунт во вкладке «Вход», чтобы видеть «Мне нравится» (или откройте Топ Чарт)."
                        }
                        return@thread
                    }
                    var acct = api.getCachedAccount()
                    if (!acct.loggedIn) acct = api.refreshAccount()
                    val collection = api.getLikedCollection(acct.uid)
                    tracks = collection.tracks
                    title = when {
                        collection.total == 0 -> "Список «Мне нравится» пуст"
                        collection.total == null -> "Загружено треков: ${tracks.size}"
                        collection.total == tracks.size -> "Мне нравится · ${pluralTracks(collection.total)}"
                        else -> "Всего: ${collection.total} · загружено: ${tracks.size}"
                    }
                }
                handler.post {
                    if (requestId != collectionRequestId) return@post
                    collectionTracks = tracks
                    tvColStatus.text = title
                    val srcLbl = if (requestedMode == "chart") "Топ Чарт" else "Мне нравится"
                    collectionList.adapter = object : BaseAdapter() {
                        override fun getCount() = tracks.size
                        override fun getItem(position: Int) = tracks[position]
                        override fun getItemId(position: Int) = position.toLong()
                        override fun getView(position: Int, recycled: View?, parent: ViewGroup): View {
                            val row = (recycled as? LinearLayout) ?: LinearLayout(this@YandexMusicActivity).apply {
                                orientation = LinearLayout.VERTICAL
                                setPadding(dp(14), dp(9), dp(14), dp(9))
                                setBackgroundResource(R.drawable.bg_tile)
                                addView(TextView(context).apply {
                                    setTextColor(Color.parseColor("#F8FAFC"))
                                    textSize = 14f
                                    maxLines = 1
                                    ellipsize = TextUtils.TruncateAt.END
                                })
                                addView(TextView(context).apply {
                                    setTextColor(Color.parseColor("#94A3B8"))
                                    textSize = 12f
                                    maxLines = 1
                                    ellipsize = TextUtils.TruncateAt.END
                                })
                            }
                            val track = tracks[position]
                            (row.getChildAt(0) as TextView).text = "${position + 1}. ${track.title}"
                            (row.getChildAt(1) as TextView).text = if (track.album.isBlank()) track.artists else "${track.artists} · ${track.album}"
                            row.isSelected = track.id == lastSnapshot.currentTrack?.id
                            return row
                        }
                    }
                    collectionList.setOnItemClickListener { _, _, idx, _ ->
                        player()?.playTrackList(tracks, idx, requestedMode, srcLbl)
                    }
                }
            } catch (t: Throwable) {
                handler.post {
                    if (requestId != collectionRequestId) return@post
                    tvColStatus.text = "Ошибка: ${t.message}"
                }
            }
        }
    }

    // The account's own playlists; choosing one plays it from the first track.
    private fun loadPlaylists(requestId: Int) {
        thread(isDaemon = true) {
            try {
                val api = player()?.api ?: YandexMusicApi(this)
                if (!api.hasToken()) {
                    handler.post {
                        if (requestId != collectionRequestId) return@post
                        tvColStatus.text = "Войдите в аккаунт во вкладке «Вход», чтобы видеть свои плейлисты."
                    }
                    return@thread
                }
                var acct = api.getCachedAccount()
                if (!acct.loggedIn) acct = api.refreshAccount()
                val lists = api.getUserPlaylists(acct.uid)
                handler.post {
                    if (requestId != collectionRequestId) return@post
                    tvColStatus.text = if (lists.isEmpty()) "Плейлистов пока нет" else "Ваши плейлисты · ${lists.size}"
                    collectionList.adapter = object : BaseAdapter() {
                        override fun getCount() = lists.size
                        override fun getItem(position: Int) = lists[position]
                        override fun getItemId(position: Int) = position.toLong()
                        override fun getView(position: Int, recycled: View?, parent: ViewGroup): View {
                            val row = (recycled as? LinearLayout) ?: LinearLayout(this@YandexMusicActivity).apply {
                                orientation = LinearLayout.VERTICAL
                                setPadding(dp(14), dp(9), dp(14), dp(9))
                                setBackgroundResource(R.drawable.bg_tile)
                                addView(TextView(context).apply {
                                    setTextColor(Color.parseColor("#F8FAFC"))
                                    textSize = 14f
                                    maxLines = 1
                                    ellipsize = TextUtils.TruncateAt.END
                                })
                                addView(TextView(context).apply {
                                    setTextColor(Color.parseColor("#94A3B8"))
                                    textSize = 12f
                                    maxLines = 1
                                })
                            }
                            val pl = lists[position]
                            (row.getChildAt(0) as TextView).text = pl.title
                            (row.getChildAt(1) as TextView).text = pluralTracks(pl.trackCount)
                            return row
                        }
                    }
                    collectionList.setOnItemClickListener { _, _, idx, _ ->
                        val pl = lists[idx]
                        tvColStatus.text = "Загружаем «${pl.title}»..."
                        thread(isDaemon = true) {
                            val tracks = try { api.getPlaylistTracks(pl.uid, pl.kind) } catch (_: Throwable) { emptyList() }
                            handler.post {
                                if (tracks.isEmpty()) {
                                    tvColStatus.text = "В плейлисте «${pl.title}» нет доступных треков"
                                } else {
                                    player()?.playTrackList(tracks, 0, "playlist", pl.title)
                                    switchTab("wave")
                                }
                            }
                        }
                    }
                }
            } catch (t: Throwable) {
                handler.post {
                    if (requestId != collectionRequestId) return@post
                    tvColStatus.text = "Ошибка: ${t.message}"
                }
            }
        }
    }

    private fun setCoverArt(bmp: Bitmap?) {
        if (bmp != null) {
            ivCover.scaleType = ImageView.ScaleType.CENTER_CROP
            ivCover.background = GradientDrawable().apply {
                setColor(Color.parseColor("#111927"))
                cornerRadius = dp(18).toFloat()
            }
            ivCover.setImageBitmap(bmp)
            viewCoverRim.visibility = View.VISIBLE
        } else {
            ivCover.scaleType = ImageView.ScaleType.FIT_XY
            ivCover.background = null
            ivCover.setImageResource(R.drawable.cover_placeholder)
            viewCoverRim.visibility = View.GONE
        }
    }

    private fun renderSnapshot(s: YmPlayerSnapshot) {
        lastSnapshot = s

        when {
            s.account.loggedIn && s.account.login.isNotBlank() ->
                SpriteIcons.setBadge(tvAcctBadge, R.drawable.ic_sp_dot_ok, "@${s.account.login}" + if (s.account.hasPlus) " · Плюс" else "", 10, 6)
            s.account.loggedIn ->
                SpriteIcons.setBadge(tvAcctBadge, R.drawable.ic_sp_dot_ok, "Аккаунт подключён", 10, 6)
            else ->
                SpriteIcons.setBadge(tvAcctBadge, R.drawable.ic_sp_dot_idle, "Войти", 10, 6)
        }
        tvAcctBadge.isSelected = s.account.loggedIn

        tvSourceBadge.text = s.sourceLabel.uppercase()
        if (s.codecLabel.isNotBlank()) {
            tvCodecBadge.text = s.codecLabel
            tvCodecBadge.visibility = View.VISIBLE
        } else {
            tvCodecBadge.visibility = View.GONE
        }

        val tr = s.currentTrack
        if (tr != null) {
            tvTrackTitle.text = tr.title
            tvTrackArtist.text = if (tr.album.isNotBlank()) "${tr.artists} · ${tr.album}" else tr.artists
            val cUrl = tr.coverUrl(400)
            if (cUrl != lastRenderedCoverUrl) {
                lastRenderedCoverUrl = cUrl
                if (cUrl.isBlank()) {
                    setCoverArt(null)
                } else {
                    thread(isDaemon = true) {
                        val bmp = (player()?.api ?: YandexMusicApi(this)).loadCoverBitmap(cUrl, 400)
                        if (bmp != null) {
                            handler.post {
                                if (lastRenderedCoverUrl == cUrl) setCoverArt(bmp)
                            }
                        }
                    }
                }
            }
        } else {
            if (lastRenderedCoverUrl.isNotEmpty()) {
                lastRenderedCoverUrl = ""
                setCoverArt(null)
            }
            tvTrackTitle.text = if (s.buffering) "Загрузка..." else "Готово к воспроизведению"
            tvTrackArtist.text = if (s.account.loggedIn) {
                "Нажмите «Моя волна» или выберите трек"
            } else {
                "Войдите в Яндекс Музыку во вкладке «Вход»"
            }
        }

        val dur = max(0L, s.durationMs)
        val pos = max(0L, s.positionMs).coerceAtMost(max(1L, dur))
        progressTrack.progress = if (dur > 0L) ((pos * 1000L) / dur).toInt().coerceIn(0, 1000) else 0
        tvTimePos.text = formatMs(pos)
        tvTimeDur.text = formatMs(dur)

        val ppIcon = getDrawable(
            when {
                s.buffering -> R.drawable.ic_refresh
                s.playing -> R.drawable.ic_pause
                else -> R.drawable.ic_play
            }
        )?.mutate()?.apply {
            setTint(Color.parseColor("#E8C686"))
        }
        btnPlayPause.icon.setImageDrawable(ppIcon)

        val liked = (tr?.liked == true)
        btnLike.icon.setImageDrawable(getDrawable(if (liked) R.drawable.ic_heart_filled else R.drawable.ic_heart_outline))
        btnLike.root.isSelected = liked

        btnShuffle.root.isSelected = s.shuffle
        val shIcon = getDrawable(R.drawable.ic_shuffle)?.mutate()?.apply {
            setTint(Color.parseColor(if (s.shuffle) "#E8C686" else "#94A3B8"))
        }
        btnShuffle.icon.setImageDrawable(shIcon)

        if (s.lastError.isNotBlank()) {
            tvErrorLine.text = s.lastError.removePrefix("AUTH_REQUIRED:").trim()
            tvErrorLine.visibility = View.VISIBLE
        } else {
            tvErrorLine.visibility = View.GONE
        }

        for ((k, pill) in moodBtns) {
            pill.isSelected = (s.sourceType == "my_wave" && s.waveMood == k)
        }

        val qSig = "${s.currentIndex}|${tr?.id}|${s.queuePreview.joinToString(",") { it.id }}"
        if (qSig != lastQueueSignature) {
            lastQueueSignature = qSig
            tvWaveStatus.text = if (s.queuePreview.isEmpty()) {
                "Очередь пуста — нажмите «Моя волна»"
            } else {
                "${s.sourceLabel} · в очереди ${pluralTracks(s.queueSize)}"
            }
            renderTrackList(waveQueueList, s.queuePreview, activeTrackId = tr?.id) { idx ->
                val globalIdx = max(0, s.currentIndex) + idx
                player()?.playQueueIndex(globalIdx)
            }
        }

        // Auth tab summary & quality buttons
        tvAuthSummary.text = if (s.account.loggedIn) {
            "Вход выполнен: ${s.account.fullName.ifBlank { s.account.login }} (@${s.account.login}, uid=${s.account.uid})" +
                if (s.account.hasPlus) "\nСтатус: Яндекс Плюс активен (доступна Моя волна и полные треки)" else "\nСтатус: Базовый аккаунт"
        } else {
            "Аккаунт не подключён.\nЧтобы работала персональная «Моя волна» и «Мне нравится», войдите через Яндекс (QR/пароль) или вставьте OAuth-токен."
        }
        btnAuthLogout.visibility = if (s.account.loggedIn) View.VISIBLE else View.GONE
        btnQualityNormal.isSelected = true
    }

    private fun renderTrackList(
        container: LinearLayout,
        tracks: List<YmTrack>,
        activeTrackId: String?,
        onSelect: (Int) -> Unit
    ) {
        container.removeAllViews()
        tracks.forEachIndexed { idx, tr ->
            val isActive = (tr.id == activeTrackId)
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                setPadding(dp(12), dp(9), dp(12), dp(9))
                setBackgroundResource(R.drawable.bg_tile)
                isSelected = isActive
                isFocusable = true
                isClickable = true
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply {
                    bottomMargin = dp(6)
                }
                setOnClickListener { onSelect(idx) }
            }

            if (isActive) {
                val ivPlay = ImageView(this).apply {
                    val d = getDrawable(R.drawable.ic_play)?.mutate()
                    d?.setTint(Color.parseColor("#E8C686"))
                    setImageDrawable(d)
                    layoutParams = LinearLayout.LayoutParams(dp(16), dp(16)).apply {
                        marginStart = dp(6)
                        marginEnd = dp(12)
                    }
                }
                row.addView(ivPlay)
            } else {
                val tvIdx = TextView(this).apply {
                    text = "${idx + 1}"
                    setTextColor(Color.parseColor("#64748B"))
                    textSize = 13f
                    typeface = Typeface.DEFAULT_BOLD
                    gravity = Gravity.CENTER
                    layoutParams = LinearLayout.LayoutParams(dp(26), ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                        marginEnd = dp(8)
                    }
                }
                row.addView(tvIdx)
            }

            val txtCol = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            }
            val tvT = TextView(this).apply {
                text = tr.title
                setTextColor(Color.parseColor(if (isActive) "#E8C686" else "#F8FAFC"))
                textSize = 14f
                typeface = if (isActive) Typeface.DEFAULT_BOLD else Typeface.DEFAULT
                maxLines = 1
                ellipsize = TextUtils.TruncateAt.END
            }
            val tvA = TextView(this).apply {
                text = if (tr.album.isNotBlank()) "${tr.artists} · ${tr.album}" else tr.artists
                setTextColor(Color.parseColor("#94A3B8"))
                textSize = 12f
                maxLines = 1
                ellipsize = TextUtils.TruncateAt.END
            }
            txtCol.addView(tvT)
            txtCol.addView(tvA)
            row.addView(txtCol)

            if (tr.liked) {
                val ivH = ImageView(this).apply {
                    setImageResource(R.drawable.ic_heart_filled)
                    layoutParams = LinearLayout.LayoutParams(dp(14), dp(14)).apply {
                        marginEnd = dp(6)
                    }
                }
                row.addView(ivH)
            }

            val tvDur = TextView(this).apply {
                text = formatMs(tr.durationMs)
                setTextColor(Color.parseColor(if (tr.liked) "#F472B6" else "#94A3B8"))
                textSize = 12f
            }
            row.addView(tvDur)
            container.addView(row)
        }
    }

    private fun promptOAuthTokenDialog() {
        val et = EditText(this).apply {
            hint = "Вставьте токен (y0_...) или URL после входа"
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD
            setSingleLine(true)
        }
        AlertDialog.Builder(this)
            .setTitle("Вход по OAuth токену Яндекс Музыки")
            .setMessage("Вставьте OAuth-токен (можно также отправить с телефона через Веб-пульт колонки).")
            .setView(et)
            .setPositiveButton("Войти") { _, _ ->
                val raw = et.text?.toString()?.trim() ?: ""
                if (raw.isNotEmpty()) {
                    val p = player()
                    if (p != null) {
                        p.setOAuthToken(raw, autoResumeMyWave = false)
                    } else {
                        sendServiceCmd("oauth") { putExtra("token", raw) }
                    }
                    Toast.makeText(this, "Проверяем токен...", Toast.LENGTH_SHORT).show()
                }
            }
            .setNegativeButton("Отмена", null)
            .show()
    }

    private var qrAuthDialog: AlertDialog? = null

    private fun openQrDeviceAuthDialog() {
        if (qrAuthDialog?.isShowing == true) return
        val cancelled = AtomicBoolean(false)
        val dlgHolder = arrayOfNulls<AlertDialog>(1)

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(26), dp(22), dp(26), dp(22))
            background = GradientDrawable().apply {
                setColor(Color.parseColor("#F00E1624"))
                cornerRadius = dp(18).toFloat()
                setStroke(dp(1), Color.parseColor("#336EE7FF"))
            }
        }

        val qrBox = LinearLayout(this).apply {
            gravity = Gravity.CENTER
            setPadding(dp(10), dp(10), dp(10), dp(10))
            background = GradientDrawable().apply {
                setColor(Color.WHITE)
                cornerRadius = dp(12).toFloat()
            }
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply { marginEnd = dp(22) }
        }
        val ivQr = ImageView(this).apply {
            layoutParams = LinearLayout.LayoutParams(dp(196), dp(196))
            scaleType = ImageView.ScaleType.FIT_CENTER
        }
        qrBox.addView(ivQr)
        root.addView(qrBox)

        val right = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        val tvTitle = TextView(this).apply {
            text = "Вход в Яндекс Музыку по QR"
            setTextColor(Color.WHITE)
            textSize = 20f
            typeface = Typeface.create("sans-serif-medium", Typeface.BOLD)
            setPadding(0, 0, 0, dp(8))
        }
        val tvSteps = TextView(this).apply {
            text = "1. Наведите камеру телефона на QR-код (или откройте ya.ru/device)\n2. Введите код подтверждения и нажмите «Разрешить»"
            setTextColor(Color.parseColor("#CBD5E1"))
            textSize = 13.5f
            setLineSpacing(dp(3).toFloat(), 1f)
            setPadding(0, 0, 0, dp(12))
        }
        val tvCode = TextView(this).apply {
            text = "Запрос кода..."
            setTextColor(Color.parseColor("#F5D08A"))
            textSize = 28f
            typeface = Typeface.MONOSPACE
            gravity = Gravity.CENTER
            setPadding(dp(16), dp(10), dp(16), dp(10))
            background = GradientDrawable().apply {
                setColor(Color.parseColor("#CC162238"))
                cornerRadius = dp(12).toFloat()
                setStroke(dp(1), Color.parseColor("#55E8C686"))
            }
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply { bottomMargin = dp(10) }
        }
        val tvStatus = TextView(this).apply {
            text = "Подключаемся к oauth.yandex.ru..."
            setTextColor(Color.parseColor("#7DD3FC"))
            textSize = 13f
            setPadding(0, 0, 0, dp(14))
        }

        val btnRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }

        fun formatUserCode(raw: String): String {
            val c = raw.trim()
            return if (c.length == 8) "${c.substring(0, 4)} ${c.substring(4)}" else c
        }

        val flowGen = java.util.concurrent.atomic.AtomicInteger(0)
        fun startDeviceFlow() {
            val myGen = flowGen.incrementAndGet()
            tvCode.text = "Загрузка..."
            tvStatus.text = "Запрашиваем одноразовый QR-код..."
            tvStatus.setTextColor(Color.parseColor("#7DD3FC"))
            ivQr.setImageDrawable(null)
            thread(name = "ym-qr-auth", isDaemon = true) {
                val api = player()?.api ?: YandexMusicApi(this@YandexMusicActivity)
                val res = api.requestDeviceCode()
                if (cancelled.get() || flowGen.get() != myGen) return@thread
                val sess = res.getOrNull()
                if (sess == null) {
                    val errMsg = res.exceptionOrNull()?.message ?: "нет связи с oauth.yandex.ru"
                    handler.post {
                        if (cancelled.get() || flowGen.get() != myGen || isFinishing || isDestroyed) return@post
                        tvCode.text = "Ошибка"
                        tvStatus.text = "Не удалось получить код: $errMsg"
                        tvStatus.setTextColor(Color.parseColor("#FCA5A5"))
                    }
                    return@thread
                }
                val bmp = QrGenerator.generateBitmap(sess.verificationUrl, dp(196))
                handler.post {
                    if (cancelled.get() || flowGen.get() != myGen || isFinishing || isDestroyed) return@post
                    ivQr.setImageBitmap(bmp)
                    tvCode.text = formatUserCode(sess.userCode)
                    tvStatus.text = "Ожидаем подтверждения на телефоне (${sess.expiresInSec} с)..."
                    tvStatus.setTextColor(Color.parseColor("#7DD3FC"))
                }

                var intervalSec = sess.intervalSec.coerceAtLeast(3)
                var transientErrors = 0
                var terminalHandled = false
                val deadlineMs = SystemClock.elapsedRealtime() + sess.expiresInSec * 1000L
                while (!cancelled.get() && flowGen.get() == myGen &&
                    SystemClock.elapsedRealtime() < deadlineMs && !isFinishing && !isDestroyed) {
                    try {
                        Thread.sleep(intervalSec * 1000L)
                    } catch (_: InterruptedException) {
                        break
                    }
                    if (cancelled.get() || flowGen.get() != myGen) break
                    when (val r = api.pollDeviceToken(sess.deviceCode)) {
                        is YandexMusicApi.DevicePollResult.Pending -> {
                            transientErrors = 0
                        }
                        is YandexMusicApi.DevicePollResult.SlowDown -> {
                            transientErrors = 0
                            intervalSec = (intervalSec + 2).coerceAtMost(20)
                        }
                        is YandexMusicApi.DevicePollResult.Expired -> {
                            terminalHandled = true
                            handler.post {
                                if (!cancelled.get() && flowGen.get() == myGen && !isFinishing && !isDestroyed) {
                                    tvStatus.text = "${r.message}. Нажмите «Новый код»."
                                    tvStatus.setTextColor(Color.parseColor("#FCD34D"))
                                }
                            }
                            break
                        }
                        is YandexMusicApi.DevicePollResult.Error -> {
                            val fatal = r.message.contains("access_denied", ignoreCase = true) ||
                                r.message.contains("отклон", ignoreCase = true) ||
                                r.message.contains("invalid_client", ignoreCase = true)
                            if (!fatal && ++transientErrors <= 5) {
                                continue
                            }
                            terminalHandled = true
                            handler.post {
                                if (!cancelled.get() && flowGen.get() == myGen && !isFinishing && !isDestroyed) {
                                    tvStatus.text = r.message
                                    tvStatus.setTextColor(Color.parseColor("#FCA5A5"))
                                }
                            }
                            break
                        }
                        is YandexMusicApi.DevicePollResult.Authorized -> {
                            terminalHandled = true
                            val tok = r.accessToken
                            val p = player()
                            if (p != null) {
                                p.setOAuthToken(tok, autoResumeMyWave = false)
                            } else {
                                sendServiceCmd("oauth") { putExtra("token", tok) }
                            }
                            handler.post {
                                if (!cancelled.get() && flowGen.get() == myGen && !isFinishing && !isDestroyed) {
                                    Toast.makeText(
                                        this@YandexMusicActivity,
                                        "Вход в Яндекс Музыку выполнен!",
                                        Toast.LENGTH_SHORT
                                    ).show()
                                    dlgHolder[0]?.dismiss()
                                    switchTab("wave")
                                }
                            }
                            break
                        }
                    }
                }
                if (!terminalHandled && !cancelled.get() && flowGen.get() == myGen && !isFinishing && !isDestroyed) {
                    handler.post {
                        if (!cancelled.get() && flowGen.get() == myGen && !isFinishing && !isDestroyed) {
                            tvStatus.text = "Срок действия кода истёк. Нажмите «Новый код»."
                            tvStatus.setTextColor(Color.parseColor("#FCD34D"))
                        }
                    }
                }
            }
        }

        val btnRefresh = makeTextPill("Новый код") { startDeviceFlow() }
        val btnWebFallback = makeTextPill("Браузер ТВ") {
            dlgHolder[0]?.dismiss()
            openPassportOAuthDialog()
        }
        val btnCancel = makeTextPill("Закрыть") { dlgHolder[0]?.dismiss() }.apply {
            (layoutParams as LinearLayout.LayoutParams).marginEnd = 0
        }
        btnRow.addView(btnRefresh)
        btnRow.addView(btnWebFallback)
        btnRow.addView(btnCancel)

        right.addView(tvTitle)
        right.addView(tvSteps)
        right.addView(tvCode)
        right.addView(tvStatus)
        right.addView(btnRow)
        root.addView(right)

        val dlg = AlertDialog.Builder(this)
            .setView(root)
            .setOnDismissListener {
                cancelled.set(true)
                qrAuthDialog = null
            }
            .create()
        dlg.window?.setBackgroundDrawableResource(android.R.color.transparent)
        dlgHolder[0] = dlg
        qrAuthDialog = dlg
        dlg.show()
        dlg.window?.setLayout(dp(740), ViewGroup.LayoutParams.WRAP_CONTENT)
        btnRefresh.requestFocus()
        startDeviceFlow()
    }

    @SuppressLint("SetJavaScriptEnabled")
    private fun openPassportOAuthDialog() {
        if (passportDialog?.isShowing == true) return
        val dlgHolder = arrayOfNulls<AlertDialog>(1)
        val root = FrameLayout(this).apply {
            setBackgroundColor(Color.parseColor("#0B0F17"))
        }

        val wv = WebView(this).apply {
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        val cursorView = CursorOverlayView(this).apply {
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        var cursorEnabled = true
        var cx = 480f
        var cy = 270f
        var downTime = 0L

        val cm = CookieManager.getInstance()
        cm.setAcceptCookie(true)
        cm.setAcceptThirdPartyCookies(wv, true)
        wv.setInitialScale(66)
        wv.settings.apply {
            javaScriptEnabled = true
            domStorageEnabled = true
            databaseEnabled = true
            useWideViewPort = true
            loadWithOverviewMode = true
            userAgentString =
                "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 " +
                "(KHTML, like Gecko) Chrome/126.0.0.0 Safari/537.36"
            setSupportZoom(true)
            builtInZoomControls = true
            displayZoomControls = false
            textZoom = 78
        }

        fun tryExtractToken(urlStr: String?): Boolean {
            if (urlStr.isNullOrBlank()) return false
            if (urlStr.contains("access_token=")) {
                val tok = YandexMusicApi.normalizeOAuthToken(urlStr)
                if (tok.isNotEmpty()) {
                    try { CookieManager.getInstance().flush() } catch (_: Throwable) {}
                    player()?.setOAuthToken(tok, autoResumeMyWave = false)
                    handler.post {
                        Toast.makeText(this, "Авторизация Яндекс Музыки успешна!", Toast.LENGTH_SHORT).show()
                        dlgHolder[0]?.dismiss()
                    }
                    return true
                }
            }
            return false
        }

        wv.webChromeClient = WebChromeClient()
        wv.webViewClient = object : WebViewClient() {
            override fun shouldOverrideUrlLoading(view: WebView?, request: WebResourceRequest?): Boolean {
                val u = request?.url?.toString() ?: return false
                if (tryExtractToken(u)) return true
                return u.lowercase().startsWith(YandexMusicApi.OAUTH_REDIRECT_PREFIX)
            }

            @Deprecated("Deprecated in Java")
            override fun shouldOverrideUrlLoading(view: WebView?, url: String?): Boolean {
                if (tryExtractToken(url)) return true
                return url?.lowercase()?.startsWith(YandexMusicApi.OAUTH_REDIRECT_PREFIX) == true
            }

            override fun onPageStarted(view: WebView?, url: String?, favicon: Bitmap?) {
                super.onPageStarted(view, url, favicon)
                tryExtractToken(url)
            }

            override fun onPageFinished(view: WebView?, url: String?) {
                super.onPageFinished(view, url)
                tryExtractToken(url)
                view?.evaluateJavascript(
                    "(function(){try{var m=document.querySelector('meta[name=viewport]');if(!m){m=document.createElement('meta');m.name='viewport';document.head.appendChild(m);}m.content='width=1120,initial-scale=0.66,minimum-scale=0.4,maximum-scale=2.0,user-scalable=yes';if(!window.__osZoom){window.__osZoom=0.76;}document.documentElement.style.zoom=String(window.__osZoom);}catch(e){}})();",
                    null
                )
            }
        }

        root.addView(wv)
        root.addView(cursorView)

        val topOverlay = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(10), dp(6), dp(10), dp(6))
            background = GradientDrawable().apply {
                setColor(Color.parseColor("#CC0F172A"))
                cornerRadius = dp(10).toFloat()
            }
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.TOP or Gravity.END
            ).apply {
                topMargin = dp(8)
                marginEnd = dp(8)
            }
        }
        val tvCursorHint = TextView(this).apply {
            text = "MENU: курсор  ·  BACK: закрыть"
            setTextColor(Color.parseColor("#CBD5E1"))
            textSize = 11.5f
            setPadding(0, 0, dp(8), 0)
        }
        val btnZoomOut = android.widget.ImageButton(this).apply {
            setImageResource(R.drawable.ic_sp_zoom_out)
            scaleType = ImageView.ScaleType.FIT_CENTER
            contentDescription = "Уменьшить масштаб"
            setPadding(dp(8), dp(5), dp(8), dp(5))
            setBackgroundResource(R.drawable.bg_pill)
            setOnClickListener {
                wv.evaluateJavascript(
                    "(function(){window.__osZoom=Math.max(0.45,(window.__osZoom||0.76)-0.1);document.documentElement.style.zoom=String(window.__osZoom);})();",
                    null
                )
            }
        }
        val btnZoomIn = android.widget.ImageButton(this).apply {
            setImageResource(R.drawable.ic_sp_zoom_in)
            scaleType = ImageView.ScaleType.FIT_CENTER
            contentDescription = "Увеличить масштаб"
            setPadding(dp(8), dp(5), dp(8), dp(5))
            setBackgroundResource(R.drawable.bg_pill)
            setOnClickListener {
                wv.evaluateJavascript(
                    "(function(){window.__osZoom=Math.min(1.3,(window.__osZoom||0.76)+0.1);document.documentElement.style.zoom=String(window.__osZoom);})();",
                    null
                )
            }
        }
        val btnClose = TextView(this).apply {
            text = "Закрыть"
            setTextColor(Color.WHITE)
            textSize = 12f
            setPadding(dp(10), dp(4), dp(10), dp(4))
            setBackgroundResource(R.drawable.bg_pill)
            setOnClickListener { dlgHolder[0]?.dismiss() }
        }
        topOverlay.addView(tvCursorHint)
        topOverlay.addView(btnZoomOut)
        topOverlay.addView(btnZoomIn)
        topOverlay.addView(btnClose)
        root.addView(topOverlay)

        root.post {
            cx = root.width * 0.5f
            cy = root.height * 0.5f
            cursorView.updatePos(cx, cy, cursorEnabled)
        }

        val dlg = AlertDialog.Builder(this, android.R.style.Theme_Black_NoTitleBar_Fullscreen)
            .setView(root)
            .setOnDismissListener {
                passportDialog = null
                try {
                    wv.stopLoading()
                    (wv.parent as? ViewGroup)?.removeView(wv)
                    wv.destroy()
                } catch (_: Throwable) {}
            }
            .create()

        dlg.setOnKeyListener { _, keyCode, event ->
            val act = event.action
            if (keyCode == KeyEvent.KEYCODE_MENU && act == KeyEvent.ACTION_DOWN && event.repeatCount == 0) {
                cursorEnabled = !cursorEnabled
                cursorView.updatePos(cx, cy, cursorEnabled)
                Toast.makeText(this, if (cursorEnabled) "Курсор: ВКЛ" else "Режим ввода: ВКЛ", Toast.LENGTH_SHORT).show()
                return@setOnKeyListener true
            }
            if (cursorEnabled) {
                val w = max(1f, root.width.toFloat())
                val h = max(1f, root.height.toFloat())
                val step = dp(if (event.repeatCount > 2) 34 else if (event.repeatCount > 0) 22 else 14).toFloat()
                when (keyCode) {
                    KeyEvent.KEYCODE_DPAD_LEFT -> {
                        if (act == KeyEvent.ACTION_DOWN) { cx = max(4f, cx - step); cursorView.updatePos(cx, cy, true) }
                        return@setOnKeyListener true
                    }
                    KeyEvent.KEYCODE_DPAD_RIGHT -> {
                        if (act == KeyEvent.ACTION_DOWN) { cx = min(w - 4f, cx + step); cursorView.updatePos(cx, cy, true) }
                        return@setOnKeyListener true
                    }
                    KeyEvent.KEYCODE_DPAD_UP -> {
                        if (act == KeyEvent.ACTION_DOWN) { cy = max(4f, cy - step); cursorView.updatePos(cx, cy, true) }
                        return@setOnKeyListener true
                    }
                    KeyEvent.KEYCODE_DPAD_DOWN -> {
                        if (act == KeyEvent.ACTION_DOWN) { cy = min(h - 4f, cy + step); cursorView.updatePos(cx, cy, true) }
                        return@setOnKeyListener true
                    }
                    KeyEvent.KEYCODE_DPAD_CENTER, KeyEvent.KEYCODE_ENTER -> {
                        if (act == KeyEvent.ACTION_DOWN && event.repeatCount == 0) {
                            downTime = SystemClock.uptimeMillis()
                            val ev = MotionEvent.obtain(downTime, downTime, MotionEvent.ACTION_DOWN, cx, cy, 0)
                            wv.dispatchTouchEvent(ev)
                            ev.recycle()
                        } else if (act == KeyEvent.ACTION_UP) {
                            val ev = MotionEvent.obtain(downTime, SystemClock.uptimeMillis(), MotionEvent.ACTION_UP, cx, cy, 0)
                            wv.dispatchTouchEvent(ev)
                            ev.recycle()
                        }
                        return@setOnKeyListener true
                    }
                }
            }
            false
        }

        dlgHolder[0] = dlg
        passportDialog = dlg
        dlg.show()
        wv.loadUrl(YandexMusicApi.OAUTH_AUTHORIZE_URL)
    }

    @SuppressLint("SetJavaScriptEnabled")
    private fun openSoundCloudLoginDialog() {
        if (scLoginDialog?.isShowing == true) return
        val cm = CookieManager.getInstance()
        cm.setAcceptCookie(true)
        // Always start from a clean cookie jar so switching accounts or re-signing after logout
        // never auto-captures an evicted or previously logged-out session cookie.
        clearScCookies()

        val root = FrameLayout(this).apply {
            setBackgroundColor(Color.parseColor("#0B0F17"))
        }
        val cursorView = CursorOverlayView(this).apply {
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }

        val wv = WebView(this)
        cm.setAcceptThirdPartyCookies(wv, true)
        wv.layoutParams = FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT,
            ViewGroup.LayoutParams.MATCH_PARENT
        )
        wv.settings.apply {
            javaScriptEnabled = true
            domStorageEnabled = true
            databaseEnabled = true
            useWideViewPort = true
            loadWithOverviewMode = true
            setSupportZoom(true)
            builtInZoomControls = true
            displayZoomControls = false
            userAgentString = "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/126.0.0.0 Safari/537.36"
        }

        var cx = 640f
        var cy = 360f
        var cursorEnabled = true
        var downTime = 0L
        var tokenSubmitted = false
        val failedTokens = HashSet<String>()
        val dlgHolder = arrayOfNulls<AlertDialog>(1)

        fun tryExtractScCookie() {
            if (tokenSubmitted || scLoginDialog?.isShowing != true) return
            val allCookies = listOf(
                cm.getCookie("https://m.soundcloud.com"),
                cm.getCookie("https://soundcloud.com"),
                cm.getCookie("https://secure.soundcloud.com"),
                cm.getCookie("https://api-v2.soundcloud.com")
            ).filterNotNull().joinToString("; ")
            val tok = Regex("""oauth_token=([^;\s]+)""").findAll(allCookies)
                .map { it.groupValues[1].trim().trim('"', '\'') }
                .firstOrNull { cand ->
                    cand.length >= 10 &&
                        !cand.equals("deleted", ignoreCase = true) &&
                        !failedTokens.contains(cand)
                } ?: return
            tokenSubmitted = true
            Toast.makeText(this, "Проверяем аккаунт SoundCloud...", Toast.LENGTH_SHORT).show()
            providerWorker.execute {
                val errMsg = runCatching {
                    val conn = (URL("http://127.0.0.1:8080/api/music/soundcloud/auth").openConnection() as HttpURLConnection).apply {
                        requestMethod = "POST"
                        doOutput = true
                        connectTimeout = 4000
                        readTimeout = 10000
                        setRequestProperty("Content-Type", "application/json")
                    }
                    val body = JSONObject().put("oauthToken", tok).toString()
                    conn.outputStream.use { it.write(body.toByteArray(Charsets.UTF_8)) }
                    val code = conn.responseCode
                    val raw = (if (code < 400) conn.inputStream else conn.errorStream)
                        ?.bufferedReader()?.use { it.readText() } ?: ""
                    conn.disconnect()
                    if (code != 200) JSONObject(raw).optString("error", "Ошибка входа SoundCloud") else null
                }.getOrElse { it.message ?: "Ошибка соединения" }
                handler.post {
                    if (errMsg == null) {
                        Toast.makeText(this, "Аккаунт SoundCloud подключён!", Toast.LENGTH_SHORT).show()
                        dlgHolder[0]?.dismiss()
                        StationAudioService.instance?.soundCloudPlayer?.refreshAccountAsync()
                        soundcloudView?.evaluateJavascript("window.scRefresh && window.scRefresh(true)", null)
                    } else {
                        failedTokens.add(tok)
                        tokenSubmitted = false
                        Toast.makeText(this, errMsg, Toast.LENGTH_LONG).show()
                    }
                }
            }
        }

        val pollRunnable = object : Runnable {
            override fun run() {
                if (scLoginDialog?.isShowing == true) {
                    tryExtractScCookie()
                    handler.postDelayed(this, 1000L)
                }
            }
        }

        wv.webViewClient = object : WebViewClient() {
            override fun shouldOverrideUrlLoading(view: WebView?, request: WebResourceRequest?): Boolean {
                tryExtractScCookie()
                return false
            }

            override fun onPageStarted(view: WebView?, url: String?, favicon: Bitmap?) {
                super.onPageStarted(view, url, favicon)
                tryExtractScCookie()
            }

            override fun onPageFinished(view: WebView?, url: String?) {
                super.onPageFinished(view, url)
                tryExtractScCookie()
                view?.evaluateJavascript(
                    "(function(){try{var m=document.querySelector('meta[name=viewport]');if(!m){m=document.createElement('meta');m.name='viewport';document.head.appendChild(m);}m.content='width=1120,initial-scale=0.66,minimum-scale=0.4,maximum-scale=2.0,user-scalable=yes';}catch(e){}})();",
                    null
                )
            }
        }

        root.addView(wv)
        root.addView(cursorView)

        val topOverlay = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(10), dp(6), dp(10), dp(6))
            background = GradientDrawable().apply {
                setColor(Color.parseColor("#CC0F172A"))
                cornerRadius = dp(10).toFloat()
            }
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.TOP or Gravity.END
            ).apply {
                topMargin = dp(8)
                marginEnd = dp(8)
            }
        }
        val tvHint = TextView(this).apply {
            text = "MENU: курсор  ·  BACK: закрыть"
            setTextColor(Color.parseColor("#CBD5E1"))
            textSize = 11.5f
            setPadding(0, 0, dp(8), 0)
        }
        val btnClose = TextView(this).apply {
            text = "Закрыть"
            setTextColor(Color.WHITE)
            textSize = 12f
            setPadding(dp(10), dp(4), dp(10), dp(4))
            setBackgroundResource(R.drawable.bg_pill)
            setOnClickListener { dlgHolder[0]?.dismiss() }
        }
        topOverlay.addView(tvHint)
        topOverlay.addView(btnClose)
        root.addView(topOverlay)

        root.post {
            cx = root.width * 0.5f
            cy = root.height * 0.5f
            cursorView.updatePos(cx, cy, cursorEnabled)
        }

        val dlg = AlertDialog.Builder(this, android.R.style.Theme_Black_NoTitleBar_Fullscreen)
            .setView(root)
            .setOnDismissListener {
                handler.removeCallbacks(pollRunnable)
                scLoginDialog = null
                try {
                    wv.stopLoading()
                    (wv.parent as? ViewGroup)?.removeView(wv)
                    wv.destroy()
                } catch (_: Throwable) {}
            }
            .create()

        dlg.setOnKeyListener { _, keyCode, event ->
            val act = event.action
            if (keyCode == KeyEvent.KEYCODE_MENU && act == KeyEvent.ACTION_DOWN && event.repeatCount == 0) {
                cursorEnabled = !cursorEnabled
                cursorView.updatePos(cx, cy, cursorEnabled)
                Toast.makeText(this, if (cursorEnabled) "Курсор: ВКЛ" else "Режим ввода: ВКЛ", Toast.LENGTH_SHORT).show()
                return@setOnKeyListener true
            }
            if (cursorEnabled) {
                val w = max(1f, root.width.toFloat())
                val h = max(1f, root.height.toFloat())
                val step = dp(if (event.repeatCount > 2) 34 else if (event.repeatCount > 0) 22 else 14).toFloat()
                when (keyCode) {
                    KeyEvent.KEYCODE_DPAD_LEFT -> {
                        if (act == KeyEvent.ACTION_DOWN) { cx = max(4f, cx - step); cursorView.updatePos(cx, cy, true) }
                        return@setOnKeyListener true
                    }
                    KeyEvent.KEYCODE_DPAD_RIGHT -> {
                        if (act == KeyEvent.ACTION_DOWN) { cx = min(w - 4f, cx + step); cursorView.updatePos(cx, cy, true) }
                        return@setOnKeyListener true
                    }
                    KeyEvent.KEYCODE_DPAD_UP -> {
                        if (act == KeyEvent.ACTION_DOWN) { cy = max(4f, cy - step); cursorView.updatePos(cx, cy, true) }
                        return@setOnKeyListener true
                    }
                    KeyEvent.KEYCODE_DPAD_DOWN -> {
                        if (act == KeyEvent.ACTION_DOWN) { cy = min(h - 4f, cy + step); cursorView.updatePos(cx, cy, true) }
                        return@setOnKeyListener true
                    }
                    KeyEvent.KEYCODE_DPAD_CENTER, KeyEvent.KEYCODE_ENTER -> {
                        if (act == KeyEvent.ACTION_DOWN && event.repeatCount == 0) {
                            downTime = SystemClock.uptimeMillis()
                            val ev = MotionEvent.obtain(downTime, downTime, MotionEvent.ACTION_DOWN, cx, cy, 0)
                            wv.dispatchTouchEvent(ev)
                            ev.recycle()
                        } else if (act == KeyEvent.ACTION_UP) {
                            val ev = MotionEvent.obtain(downTime, SystemClock.uptimeMillis(), MotionEvent.ACTION_UP, cx, cy, 0)
                            wv.dispatchTouchEvent(ev)
                            ev.recycle()
                        }
                        return@setOnKeyListener true
                    }
                }
            }
            false
        }

        dlgHolder[0] = dlg
        scLoginDialog = dlg
        dlg.show()
        handler.postDelayed(pollRunnable, 1000L)
        wv.loadUrl("https://m.soundcloud.com/signin")
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (event.action == KeyEvent.ACTION_DOWN && event.repeatCount == 0) {
            val scActive = StationAudioService.instance?.soundCloudPlayer?.isActiveOwner() == true
            if (scActive || selectedProvider == "soundcloud") {
                val scAct = when (event.keyCode) {
                    KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE -> "PLAY_PAUSE"
                    KeyEvent.KEYCODE_MEDIA_PLAY -> "RESUME"
                    KeyEvent.KEYCODE_MEDIA_PAUSE -> "PAUSE"
                    KeyEvent.KEYCODE_MEDIA_STOP -> "STOP"
                    KeyEvent.KEYCODE_MEDIA_NEXT, KeyEvent.KEYCODE_MEDIA_FAST_FORWARD -> "NEXT"
                    KeyEvent.KEYCODE_MEDIA_PREVIOUS, KeyEvent.KEYCODE_MEDIA_REWIND -> "PREV"
                    else -> null
                }
                if (scAct != null) {
                    StationAudioService.instance?.soundCloudPlayer?.handleAction(scAct)
                    return true
                }
                return super.dispatchKeyEvent(event)
            }
            if (selectedProvider == "spotify") {
                val transport = when (event.keyCode) {
                    KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE -> "toggle"
                    KeyEvent.KEYCODE_MEDIA_PLAY -> "resume"
                    KeyEvent.KEYCODE_MEDIA_STOP, KeyEvent.KEYCODE_MEDIA_PAUSE -> "pause"
                    KeyEvent.KEYCODE_MEDIA_NEXT, KeyEvent.KEYCODE_MEDIA_FAST_FORWARD -> "next"
                    KeyEvent.KEYCODE_MEDIA_PREVIOUS, KeyEvent.KEYCODE_MEDIA_REWIND -> "previous"
                    else -> null
                }
                if (transport != null) {
                    spotifyView?.evaluateJavascript("window.spotifyTransport && window.spotifyTransport('$transport')", null)
                    return true
                }
                return super.dispatchKeyEvent(event)
            }
            when (event.keyCode) {
                KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE, KeyEvent.KEYCODE_MEDIA_PLAY, KeyEvent.KEYCODE_MEDIA_PAUSE -> {
                    doPlayerAction("PLAY_PAUSE")
                    return true
                }
                KeyEvent.KEYCODE_MEDIA_NEXT, KeyEvent.KEYCODE_MEDIA_FAST_FORWARD -> {
                    doPlayerAction("NEXT")
                    return true
                }
                KeyEvent.KEYCODE_MEDIA_PREVIOUS, KeyEvent.KEYCODE_MEDIA_REWIND -> {
                    doPlayerAction("PREV")
                    return true
                }
                KeyEvent.KEYCODE_MEDIA_STOP -> {
                    doPlayerAction("STOP")
                    return true
                }
            }
        }
        return super.dispatchKeyEvent(event)
    }

    private fun updateWebQrInfo() {
        val ip = detectLocalIp()
        val url = SetupAddress.webUrl(ip)
        (ivWebQr.parent as? View)?.visibility = if (url == null) View.GONE else View.VISIBLE
        if (url == null) {
            ivWebQr.setImageDrawable(null)
            tvWebHint.text = "Подключите станцию к сети, чтобы открыть веб-пульт на телефоне или ПК."
        } else {
            tvWebHint.text = "Быстрый вход через веб-пульт ($url):\nНа телефоне или ПК откройте вкладку «Пульт, Музыка & ТВ» и вставьте OAuth-токен — плеер сразу подхватит аккаунт."
            ivWebQr.setImageBitmap(QrGenerator.generateBitmap(url, dp(92)))
        }
    }

    private fun detectLocalIp(): String {
        return LocalNetworkAddress.find(this)
    }

    private fun makeTextPill(label: String, onClick: () -> Unit): TextView = TextView(this).apply {
        text = label
        setTextColor(Color.parseColor("#F1F5F9"))
        textSize = 12.5f
        typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        setPadding(dp(12), dp(7), dp(12), dp(7))
        setBackgroundResource(R.drawable.bg_pill)
        isFocusable = true
        isClickable = true
        layoutParams = LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT,
            ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply {
            marginEnd = dp(6)
        }
        setOnFocusChangeListener { v, hasFocus ->
            v.animate().scaleX(if (hasFocus) 1.05f else 1f).scaleY(if (hasFocus) 1.05f else 1f).setDuration(90).start()
        }
        setOnClickListener { onClick() }
    }

    private fun makeIconTextPill(iconRes: Int, label: String, iconTint: Int?, onClick: () -> Unit): LinearLayout =
        LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            setPadding(dp(12), dp(6), dp(13), dp(6))
            setBackgroundResource(R.drawable.bg_pill)
            isFocusable = true
            isClickable = true
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                marginEnd = dp(6)
            }
            setOnFocusChangeListener { v, hasFocus ->
                v.animate().scaleX(if (hasFocus) 1.05f else 1f).scaleY(if (hasFocus) 1.05f else 1f).setDuration(90).start()
            }
            setOnClickListener { onClick() }

            val iv = ImageView(this@YandexMusicActivity).apply {
                val d = getDrawable(iconRes)?.mutate()
                if (d != null && iconTint != null) d.setTint(iconTint)
                setImageDrawable(d)
                scaleType = ImageView.ScaleType.FIT_CENTER
                layoutParams = LinearLayout.LayoutParams(dp(15), dp(15)).apply {
                    marginEnd = dp(6)
                }
            }
            val tv = TextView(this@YandexMusicActivity).apply {
                text = label
                setTextColor(Color.parseColor("#F1F5F9"))
                textSize = 12.5f
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                maxLines = 1
            }
            addView(iv)
            addView(tv)
        }

    private fun makeCtrlIconBtn(iconRes: Int, tintColor: Int?, onClick: () -> Unit): IconBtnViews {
        val root = FrameLayout(this).apply {
            setBackgroundResource(R.drawable.bg_pill)
            isFocusable = true
            isClickable = true
            setOnFocusChangeListener { v, hasFocus ->
                v.animate().scaleX(if (hasFocus) 1.08f else 1f).scaleY(if (hasFocus) 1.08f else 1f).setDuration(90).start()
            }
            setOnClickListener { onClick() }
        }
        val iv = ImageView(this).apply {
            val d = getDrawable(iconRes)?.mutate()
            if (d != null && tintColor != null) d.setTint(tintColor)
            setImageDrawable(d)
            scaleType = ImageView.ScaleType.FIT_CENTER
            layoutParams = FrameLayout.LayoutParams(dp(19), dp(19), Gravity.CENTER)
        }
        root.addView(iv)
        return IconBtnViews(root, iv)
    }

    private fun formatMs(ms: Long): String {
        val tot = max(0L, ms / 1000L)
        val m = tot / 60L
        val s = tot % 60L
        return "%d:%02d".format(m, s)
    }

    private class CursorOverlayView(ctx: Context) : View(ctx) {
        private var cx = 0f
        private var cy = 0f
        private var show = false
        private val outer = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.parseColor("#CCE8C686")
            style = Paint.Style.STROKE
            strokeWidth = 4f
        }
        private val inner = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.WHITE
            style = Paint.Style.FILL
        }

        init {
            isFocusable = false
            isClickable = false
        }

        fun updatePos(x: Float, y: Float, visible: Boolean) {
            cx = x
            cy = y
            show = visible
            invalidate()
        }

        override fun onDraw(canvas: Canvas) {
            super.onDraw(canvas)
            if (!show) return
            canvas.drawCircle(cx, cy, 11f, outer)
            canvas.drawCircle(cx, cy, 4.5f, inner)
        }
    }
}
