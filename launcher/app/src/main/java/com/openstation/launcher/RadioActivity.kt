package com.openstation.launcher

import android.animation.ObjectAnimator
import android.animation.ValueAnimator
import android.app.Activity
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.text.TextUtils
import android.util.TypedValue
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.view.animation.AccelerateDecelerateInterpolator
import android.view.inputmethod.EditorInfo
import android.widget.BaseAdapter
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ListView
import android.widget.TextView
import android.widget.Toast
import org.json.JSONArray
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.util.Locale
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException

class RadioActivity : Activity() {

    companion object {
        private const val API_BASE = "http://127.0.0.1:8080"
    }

    private data class StationItem(
        val id: String,
        val name: String,
        val genre: String,
        val url: String,
        val codec: String,
        val bitrate: Int,
        val custom: Boolean,
        val favorite: Boolean,
        val country: String = ""
    )

    private data class FilterDef(val key: String, val label: String)

    private val filters = listOf(
        FilterDef("all", "Все"),
        FilterDef("fav", "Избранное"),
        FilterDef("Поп", "Поп"),
        FilterDef("Рок", "Рок"),
        FilterDef("Электроника", "Электроника"),
        FilterDef("Джаз", "Джаз"),
        FilterDef("Чилл", "Чилл"),
        FilterDef("Ретро", "Ретро"),
        FilterDef("Шансон", "Шансон"),
        FilterDef("Новости", "Новости"),
        FilterDef("Свои", "Свои"),
        FilterDef("online", "Поиск в мире")
    )

    private val handler = Handler(Looper.getMainLooper())
    private val worker = Executors.newSingleThreadExecutor()

    private lateinit var ivRadioPulse: ImageView
    private var pulseAnim: ObjectAnimator? = null
    private lateinit var tvHeroBadge: TextView
    private lateinit var tvCodecBadge: TextView
    private lateinit var tvStatusBadge: TextView
    private lateinit var tvHeroStation: TextView
    private lateinit var tvHeroTrack: TextView
    private lateinit var tvHeroArtist: TextView
    private lateinit var tvWebHint: TextView

    private lateinit var btnPrev: ImageView
    private lateinit var btnPlayPause: ImageView
    private lateinit var btnNext: ImageView
    private lateinit var btnStop: ImageView
    private lateinit var btnFav: ImageView

    private val filterPills = LinkedHashMap<String, TextView>()
    private lateinit var searchBarRow: LinearLayout
    private lateinit var etOnlineSearch: EditText
    private lateinit var listView: StationListView
    private lateinit var tvListStatus: TextView

    private var activeFilter = "all"
    private var allStations: List<StationItem> = emptyList()
    private var onlineStations: List<StationItem> = emptyList()
    private var visibleStations: List<StationItem> = emptyList()
    private var lastSnapshot = YmPlayerSnapshot()
    private var adapter: StationAdapter? = null

    private val stateReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            val raw = intent?.getStringExtra(YandexMusicPlayer.EXTRA_SNAPSHOT_JSON) ?: return
            try {
                val snap = YmPlayerSnapshot.fromJson(JSONObject(raw))
                renderSnapshot(snap)
            } catch (_: Throwable) {}
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        StationAudioService.ensureStarted(this)
        buildUi()
        try {
            registerReceiverCompat(stateReceiver, IntentFilter(YandexMusicPlayer.ACTION_MUSIC_STATE), exported = false)
        } catch (_: Throwable) {}

        val svc = StationAudioService.instance
        if (svc != null && svc.radioPlayer.isActiveOwner()) {
            renderSnapshot(svc.radioPlayer.getSnapshot())
        }
        loadRadioState()
    }

    override fun onResume() {
        super.onResume()
        val svc = StationAudioService.instance
        if (svc != null && svc.radioPlayer.isActiveOwner()) {
            renderSnapshot(svc.radioPlayer.getSnapshot())
        }
        loadRadioState()
    }

    override fun onDestroy() {
        try { pulseAnim?.cancel() } catch (_: Throwable) {}
        try { unregisterReceiver(stateReceiver) } catch (_: Throwable) {}
        worker.shutdownNow()
        super.onDestroy()
    }

    private fun dp(v: Int): Int =
        TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v.toFloat(), resources.displayMetrics).toInt()

    private fun submitIo(block: () -> Unit) {
        if (isFinishing || isDestroyed) return
        try {
            worker.execute { block() }
        } catch (_: RejectedExecutionException) {}
    }

    private fun buildUi() {
        val rootFrame = FrameLayout(this)
        LiquidGlassKit.ensureInitialized(this)
        rootFrame.addView(ImageView(this).apply {
            val wall = LiquidGlassKit.sharpWallpaper
            if (wall != null && !wall.isRecycled) setImageBitmap(wall) else setImageResource(R.drawable.wall_alpine_twilight)
            scaleType = ImageView.ScaleType.CENTER_CROP
            layoutParams = FrameLayout.LayoutParams(-1, -1)
        })
        rootFrame.addView(View(this).apply {
            background = GradientDrawable(
                GradientDrawable.Orientation.TOP_BOTTOM,
                intArrayOf(
                    Color.parseColor("#66050811"),
                    Color.parseColor("#2A050811"),
                    Color.parseColor("#77050811")
                )
            )
            layoutParams = FrameLayout.LayoutParams(-1, -1)
        })
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(24), dp(14), dp(24), dp(16))
            layoutParams = FrameLayout.LayoutParams(-1, -1)
        }
        rootFrame.addView(root)

        // ===== TOP BAR =====
        val topBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, 0, 0, dp(12))
        }
        val brandRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, -2, 1f)
        }
        brandRow.addView(makeNavPill("Яндекс Музыка", selected = false) { openMusicProvider("yandex") })
        brandRow.addView(makeNavPill("SoundCloud", selected = false) { openMusicProvider("soundcloud") })
        brandRow.addView(makeNavPill("Spotify", selected = false) { openMusicProvider("spotify") })
        brandRow.addView(makeNavPill("Радио", selected = true) { loadRadioState() })

        val btnHome = makeNavPill("Домой", selected = false) { finish() }.apply {
            (layoutParams as LinearLayout.LayoutParams).marginEnd = 0
        }
        topBar.addView(brandRow)
        topBar.addView(btnHome)
        root.addView(topBar)

        // ===== BODY TWO-COLUMN =====
        val bodyRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            layoutParams = LinearLayout.LayoutParams(-1, 0, 1f)
        }

        // --- LEFT HERO PLAYER ---
        val heroCard = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(dp(20), dp(18), dp(20), dp(16))
            layoutParams = LinearLayout.LayoutParams(0, -1, 0.40f).apply { marginEnd = dp(14) }
        }
        LiquidGlassKit.applyGlass(
            heroCard,
            radiusDp = 22f,
            baseTint = Color.parseColor("#C80B1324"),
            focusTint = Color.parseColor("#D4121D36"),
            normalStroke = Color.parseColor("#2AFFFFFF"),
            focusStroke = Color.parseColor("#6638BDF8"),
            refractStrength = 1.0f
        )

        val badgeRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            layoutParams = LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(12) }
        }
        tvHeroBadge = makeBadge("РАДИО ЭФИР", "#38BDF8", "#1A38BDF8")
        tvCodecBadge = makeBadge("LIVE", "#CBD5E1", "#1EFFFFFF").apply {
            layoutParams = LinearLayout.LayoutParams(-2, -2).apply { marginStart = dp(8) }
        }
        tvStatusBadge = TextView(this).apply {
            text = "Готово"
            textSize = 11.5f
            setTextColor(Color.parseColor("#94A3B8"))
            gravity = Gravity.END
            layoutParams = LinearLayout.LayoutParams(0, -2, 1f)
        }
        badgeRow.addView(tvHeroBadge)
        badgeRow.addView(tvCodecBadge)
        badgeRow.addView(tvStatusBadge)
        heroCard.addView(badgeRow)

        ivRadioPulse = ImageView(this).apply {
            setImageResource(R.drawable.ic_radio_app)
            scaleType = ImageView.ScaleType.FIT_CENTER
            layoutParams = LinearLayout.LayoutParams(dp(118), dp(118)).apply {
                topMargin = dp(6)
                bottomMargin = dp(14)
            }
        }
        heroCard.addView(ivRadioPulse)

        tvHeroStation = TextView(this).apply {
            text = "Интернет-радио"
            textSize = 21f
            setTextColor(Color.WHITE)
            typeface = Typeface.create("sans-serif-medium", Typeface.BOLD)
            gravity = Gravity.CENTER
            maxLines = 2
            ellipsize = TextUtils.TruncateAt.END
            layoutParams = LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(6) }
        }
        heroCard.addView(tvHeroStation)

        tvHeroTrack = TextView(this).apply {
            text = "Выберите станцию справа"
            textSize = 15f
            setTextColor(Color.parseColor("#BAE6FD"))
            gravity = Gravity.CENTER
            maxLines = 2
            ellipsize = TextUtils.TruncateAt.END
            layoutParams = LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(4) }
        }
        heroCard.addView(tvHeroTrack)

        tvHeroArtist = TextView(this).apply {
            text = "Русское и мировое онлайн-радио"
            textSize = 13f
            setTextColor(Color.parseColor("#94A3B8"))
            gravity = Gravity.CENTER
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            layoutParams = LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(16) }
        }
        heroCard.addView(tvHeroArtist)

        val controlsRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            layoutParams = LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(12) }
        }
        btnPrev = makeControlBtn(R.drawable.ic_prev, 44) { sendRadioCommand("prev") }
        btnPlayPause = makeControlBtn(R.drawable.ic_play, 56, accent = true) { sendRadioCommand("toggle") }
        btnNext = makeControlBtn(R.drawable.ic_next, 44) { sendRadioCommand("next") }
        btnStop = makeControlBtn(R.drawable.ic_sp_cross, 40) { sendRadioCommand("stop") }
        btnFav = makeControlBtn(R.drawable.ic_heart_outline, 40) { toggleActiveFavorite() }.apply {
            (layoutParams as LinearLayout.LayoutParams).marginEnd = 0
        }
        listOf(btnPrev, btnPlayPause, btnNext, btnStop, btnFav).forEach { controlsRow.addView(it) }
        heroCard.addView(controlsRow)

        val spacer = View(this).apply { layoutParams = LinearLayout.LayoutParams(-1, 0, 1f) }
        heroCard.addView(spacer)

        tvWebHint = TextView(this).apply {
            val ip = LocalNetworkAddress.find(this@RadioActivity).ifBlank { "station-max.local" }
            text = "Голосом: «Алиса, включи радио Маяк» · Добавить URL: http://$ip:8080"
            textSize = 11.5f
            setTextColor(Color.parseColor("#64748B"))
            gravity = Gravity.CENTER
        }
        heroCard.addView(tvWebHint)
        bodyRow.addView(heroCard)

        // --- RIGHT BROWSER COLUMN ---
        val rightCard = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(14), dp(16), dp(14))
            layoutParams = LinearLayout.LayoutParams(0, -1, 0.60f)
        }
        LiquidGlassKit.applyGlass(
            rightCard,
            radiusDp = 22f,
            baseTint = Color.parseColor("#B8080E1C"),
            focusTint = Color.parseColor("#C80F182D"),
            normalStroke = Color.parseColor("#22FFFFFF"),
            focusStroke = Color.parseColor("#5538BDF8"),
            refractStrength = 1.0f
        )

        val filterScroll = HorizontalScrollView(this).apply {
            isHorizontalScrollBarEnabled = false
            isHorizontalFadingEdgeEnabled = true
            setFadingEdgeLength(dp(24))
            clipToPadding = false
            layoutParams = LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(10) }
        }
        val filterRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, 0, dp(16), 0)
        }
        for (f in filters) {
            val pill = makeFilterPill(f.label, selected = (f.key == activeFilter)) {
                selectFilter(f.key)
            }
            filterPills[f.key] = pill
            filterRow.addView(pill)
        }
        filterScroll.addView(filterRow)
        rightCard.addView(filterScroll)

        searchBarRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            visibility = View.GONE
            layoutParams = LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(10) }
        }
        etOnlineSearch = EditText(this).apply {
            hint = "Название станции или жанр (напр. jazz, рекорд, маяк)..."
            setHintTextColor(Color.parseColor("#64748B"))
            setTextColor(Color.WHITE)
            textSize = 14f
            isSingleLine = true
            imeOptions = EditorInfo.IME_ACTION_SEARCH
            setPadding(dp(12), dp(8), dp(12), dp(8))
            background = GradientDrawable().apply {
                cornerRadius = dp(10).toFloat()
                setColor(Color.parseColor("#24FFFFFF"))
                setStroke(dp(1), Color.parseColor("#33FFFFFF"))
            }
            layoutParams = LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = dp(8) }
            setOnEditorActionListener { _, actionId, ev ->
                if (actionId == EditorInfo.IME_ACTION_SEARCH ||
                    (ev != null && ev.keyCode == KeyEvent.KEYCODE_ENTER && ev.action == KeyEvent.ACTION_UP)
                ) {
                    runOnlineSearch()
                    true
                } else false
            }
        }
        val btnSearchGo = makeFilterPill("Найти", selected = true) { runOnlineSearch() }.apply {
            (layoutParams as LinearLayout.LayoutParams).marginEnd = 0
        }
        searchBarRow.addView(etOnlineSearch)
        searchBarRow.addView(btnSearchGo)
        rightCard.addView(searchBarRow)

        tvListStatus = TextView(this).apply {
            text = "Загрузка списка станций..."
            textSize = 12f
            setTextColor(Color.parseColor("#94A3B8"))
            layoutParams = LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(6) }
        }
        rightCard.addView(tvListStatus)

        listView = StationListView(this).apply {
            dividerHeight = dp(6)
            divider = null
            itemsCanFocus = true
            layoutParams = LinearLayout.LayoutParams(-1, 0, 1f)
        }
        adapter = StationAdapter()
        listView.adapter = adapter
        listView.setOnItemClickListener { _, _, position, _ ->
            val st = visibleStations.getOrNull(position) ?: return@setOnItemClickListener
            playStationItem(st)
        }
        rightCard.addView(listView)

        bodyRow.addView(rightCard)
        root.addView(bodyRow)
        setContentView(rootFrame)
    }

    private fun makeNavPill(title: String, selected: Boolean, onClick: () -> Unit): TextView =
        TextView(this).apply {
            text = title
            textSize = 12.5f
            setTextColor(Color.parseColor("#F1F5F9"))
            typeface = Typeface.create("sans-serif-medium", if (selected) Typeface.BOLD else Typeface.NORMAL)
            isFocusable = true
            isClickable = true
            isSelected = selected
            setPadding(dp(12), dp(7), dp(12), dp(7))
            setBackgroundResource(R.drawable.bg_pill)
            setOnFocusChangeListener { v, hasFocus ->
                v.animate().scaleX(if (hasFocus) 1.05f else 1f).scaleY(if (hasFocus) 1.05f else 1f).setDuration(90).start()
            }
            layoutParams = LinearLayout.LayoutParams(-2, -2).apply { marginEnd = dp(6) }
            setOnClickListener { onClick() }
        }

    private fun makeFilterPill(title: String, selected: Boolean, onClick: () -> Unit): TextView =
        TextView(this).apply {
            text = title
            textSize = 12f
            setPadding(dp(10), dp(6), dp(10), dp(6))
            isFocusable = true
            isClickable = true
            isSelected = selected
            applyFilterStyle(this, selected, hasFocus = false)
            setOnFocusChangeListener { v, hasFocus ->
                applyFilterStyle(v as TextView, v.isSelected, hasFocus)
            }
            layoutParams = LinearLayout.LayoutParams(-2, -2).apply { marginEnd = dp(6) }
            setOnClickListener { onClick() }
        }

    private fun applyFilterStyle(tv: TextView, selected: Boolean, hasFocus: Boolean) {
        tv.setTextColor(if (selected) Color.parseColor("#08101E") else Color.parseColor("#E2E8F0"))
        tv.background = GradientDrawable().apply {
            cornerRadius = dp(16).toFloat()
            setColor(Color.parseColor(if (selected) "#38BDF8" else "#19FFFFFF"))
            setStroke(
                dp(if (hasFocus) 2 else 1),
                Color.parseColor(if (hasFocus) "#FFFFFF" else if (selected) "#7DD3FC" else "#22FFFFFF")
            )
        }
    }

    private fun makeBadge(label: String, textHex: String, bgHex: String): TextView =
        TextView(this).apply {
            text = label
            textSize = 11f
            setTextColor(Color.parseColor(textHex))
            typeface = Typeface.create("sans-serif-medium", Typeface.BOLD)
            setPadding(dp(8), dp(3), dp(8), dp(3))
            background = GradientDrawable().apply {
                cornerRadius = dp(8).toFloat()
                setColor(Color.parseColor(bgHex))
            }
        }

    private fun makeControlBtn(resId: Int, sizeDp: Int, accent: Boolean = false, onClick: () -> Unit): ImageView =
        ImageView(this).apply {
            setImageResource(resId)
            setColorFilter(Color.WHITE)
            scaleType = ImageView.ScaleType.CENTER_INSIDE
            isFocusable = true
            isClickable = true
            val pad = dp(if (accent) 14 else 10)
            setPadding(pad, pad, pad, pad)
            fun updateBg(focused: Boolean) {
                background = GradientDrawable().apply {
                    shape = GradientDrawable.OVAL
                    setColor(Color.parseColor(if (accent) "#2D8DF6" else "#22FFFFFF"))
                    setStroke(dp(if (focused) 2 else 1), Color.parseColor(if (focused) "#FFFFFF" else "#33FFFFFF"))
                }
            }
            updateBg(false)
            setOnFocusChangeListener { _, hasFocus -> updateBg(hasFocus) }
            layoutParams = LinearLayout.LayoutParams(dp(sizeDp), dp(sizeDp)).apply { marginEnd = dp(10) }
            setOnClickListener { onClick() }
        }

    private fun openMusicProvider(provider: String) {
        try {
            startActivity(Intent(this, YandexMusicActivity::class.java).apply {
                addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP)
                putExtra("provider", provider)
            })
            finish()
        } catch (t: Throwable) {
            Toast.makeText(this, "Не удалось открыть: ${t.message}", Toast.LENGTH_SHORT).show()
        }
    }

    private fun selectFilter(key: String) {
        activeFilter = key
        for ((k, tv) in filterPills) {
            tv.isSelected = (k == key)
            applyFilterStyle(tv, k == key, tv.hasFocus())
        }
        searchBarRow.visibility = if (key == "online") View.VISIBLE else View.GONE
        if (key == "online" && onlineStations.isEmpty()) {
            runOnlineSearch()
        } else {
            refreshVisibleStations()
        }
    }

    private fun refreshVisibleStations() {
        visibleStations = when (activeFilter) {
            "all" -> allStations
            "fav" -> allStations.filter { it.favorite }
            "online" -> onlineStations
            else -> allStations.filter { it.genre.equals(activeFilter, ignoreCase = true) }
        }
        tvListStatus.text = when {
            activeFilter == "online" -> if (visibleStations.isEmpty()) "Введите запрос для поиска в Radio-Browser" else "Найдено в мире: ${visibleStations.size}"
            visibleStations.isEmpty() -> "В этой категории пока нет станций"
            else -> "Станций: ${visibleStations.size}"
        }
        listView.clearPendingFocus()
        adapter?.notifyDataSetChanged()
    }

    private fun parseStationsArray(arr: JSONArray?): List<StationItem> {
        if (arr == null) return emptyList()
        val list = ArrayList<StationItem>(arr.length())
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            val url = o.optString("url", "")
            val name = o.optString("name", "")
            if (url.isBlank() || name.isBlank()) continue
            list.add(
                StationItem(
                    id = o.optString("id", ""),
                    name = name,
                    genre = o.optString("genre", "Эфир"),
                    url = url,
                    codec = o.optString("codec", "STREAM"),
                    bitrate = o.optInt("bitrate", 0),
                    custom = o.optBoolean("custom", false),
                    favorite = o.optBoolean("favorite", false),
                    country = o.optString("country", "")
                )
            )
        }
        return list
    }

    private fun loadRadioState() {
        submitIo {
            try {
                val resp = httpJson("$API_BASE/api/radio/state", method = "GET", body = null)
                val list = parseStationsArray(resp.optJSONArray("stations"))
                val musicObj = resp.optJSONObject("music")
                handler.post {
                    if (isFinishing || isDestroyed) return@post
                    allStations = list
                    if (musicObj != null && musicObj.optString("sourceType") == "radio") {
                        renderSnapshot(YmPlayerSnapshot.fromJson(musicObj))
                    }
                    if (activeFilter != "online") refreshVisibleStations()
                }
            } catch (t: Throwable) {
                handler.post {
                    if (!isFinishing && !isDestroyed) {
                        tvListStatus.text = "Нет связи с сервисом радио"
                    }
                }
            }
        }
    }

    private fun runOnlineSearch() {
        val q = etOnlineSearch.text.toString().trim()
        tvListStatus.text = "Поиск в Radio-Browser..."
        submitIo {
            try {
                val enc = URLEncoder.encode(q, "UTF-8")
                val resp = httpJson("$API_BASE/api/radio/search?q=$enc&limit=30", method = "GET", body = null)
                val list = parseStationsArray(resp.optJSONArray("stations"))
                handler.post {
                    if (isFinishing || isDestroyed) return@post
                    onlineStations = list
                    if (activeFilter == "online") refreshVisibleStations()
                }
            } catch (t: Throwable) {
                handler.post {
                    if (!isFinishing && !isDestroyed) {
                        tvListStatus.text = "Ошибка поиска: ${t.message}"
                    }
                }
            }
        }
    }

    private fun playStationItem(st: StationItem) {
        val payload = JSONObject()
            .put("id", st.id)
            .put("url", st.url)
            .put("name", st.name)
            .put("genre", st.genre)
        submitIo {
            try {
                httpJson("$API_BASE/api/radio/play", method = "POST", body = payload.toString())
            } catch (t: Throwable) {
                handler.post {
                    Toast.makeText(this, "Не удалось запустить радио: ${t.message}", Toast.LENGTH_SHORT).show()
                }
            }
        }
    }

    private fun sendRadioCommand(action: String) {
        submitIo {
            try {
                httpJson("$API_BASE/api/radio/command", method = "POST", body = JSONObject().put("action", action).toString())
            } catch (_: Throwable) {}
        }
    }

    private fun toggleFavoriteStation(st: StationItem, addIfOnline: Boolean) {
        submitIo {
            try {
                val body = if (addIfOnline) {
                    JSONObject()
                        .put("action", "add")
                        .put("name", st.name)
                        .put("url", st.url)
                        .put("genre", st.genre)
                        .put("codec", st.codec)
                        .put("bitrate", st.bitrate)
                        .put("favorite", true)
                } else {
                    JSONObject()
                        .put("action", "favorite")
                        .put("id", st.id)
                        .put("favorite", !st.favorite)
                }
                val resp = httpJson("$API_BASE/api/radio/stations", method = "POST", body = body.toString())
                val updated = parseStationsArray(resp.optJSONArray("stations"))
                val nextFav = if (addIfOnline) true else !st.favorite
                StationAudioService.instance?.radioPlayer?.updateFavoriteState(st.id, nextFav)
                handler.post {
                    if (isFinishing || isDestroyed) return@post
                    allStations = updated
                    if (activeFilter != "online") refreshVisibleStations()
                    Toast.makeText(
                        this,
                        if (nextFav) "Добавлено в избранное: ${st.name}" else "Убрано из избранного",
                        Toast.LENGTH_SHORT
                    ).show()
                }
            } catch (t: Throwable) {
                handler.post {
                    Toast.makeText(this, "Ошибка: ${t.message}", Toast.LENGTH_SHORT).show()
                }
            }
        }
    }

    private fun toggleActiveFavorite() {
        val tid = lastSnapshot.currentTrack?.id ?: ""
        val sid = if (tid.startsWith("radio:")) tid.removePrefix("radio:") else ""
        val st = allStations.firstOrNull { it.id == sid } ?: onlineStations.firstOrNull { it.id == sid }
        if (st != null) {
            toggleFavoriteStation(st, addIfOnline = !allStations.any { it.id == st.id })
        } else if (allStations.isNotEmpty()) {
            sendRadioCommand("toggle")
        }
    }

    private fun renderSnapshot(snap: YmPlayerSnapshot) {
        if (snap.sourceType != "radio") return
        lastSnapshot = snap
        val tr = snap.currentTrack
        tvHeroStation.text = snap.sourceLabel.ifBlank { "Интернет-радио" }
        tvHeroTrack.text = when {
            snap.lastError.isNotBlank() -> snap.lastError
            snap.buffering -> "Подключение к потоку..."
            tr != null && tr.title.isNotBlank() -> tr.title
            else -> "Прямой эфир"
        }
        tvHeroArtist.text = if (tr != null && tr.artists.isNotBlank()) tr.artists else snap.waveMood.ifBlank { "Онлайн-вещание" }
        tvCodecBadge.text = snap.codecLabel.ifBlank { "LIVE" }.uppercase(Locale.US)
        tvStatusBadge.text = when {
            snap.lastError.isNotBlank() -> "Ошибка"
            snap.buffering -> "Буферизация..."
            snap.playing -> "В эфире"
            snap.paused -> "Пауза"
            else -> "Готово"
        }
        tvStatusBadge.setTextColor(
            Color.parseColor(
                when {
                    snap.lastError.isNotBlank() -> "#FCA5A5"
                    snap.playing -> "#86EFAC"
                    snap.buffering -> "#FCD34D"
                    else -> "#94A3B8"
                }
            )
        )
        btnPlayPause.setImageResource(
            when {
                snap.buffering -> R.drawable.ic_refresh
                snap.playing -> R.drawable.ic_pause
                else -> R.drawable.ic_play
            }
        )
        val liked = tr?.liked ?: false
        btnFav.setImageResource(if (liked) R.drawable.ic_heart_filled else R.drawable.ic_heart_outline)
        btnFav.setColorFilter(if (liked) Color.parseColor("#FB7185") else Color.WHITE)
        updatePulseAnimation(snap.playing)
        adapter?.notifyDataSetChanged()
    }

    private fun updatePulseAnimation(playing: Boolean) {
        if (playing) {
            if (pulseAnim == null) {
                pulseAnim = ObjectAnimator.ofFloat(ivRadioPulse, "alpha", 1f, 0.72f).apply {
                    duration = 1100L
                    repeatMode = ValueAnimator.REVERSE
                    repeatCount = ValueAnimator.INFINITE
                    interpolator = AccelerateDecelerateInterpolator()
                }
            }
            if (pulseAnim?.isStarted != true) pulseAnim?.start()
        } else {
            pulseAnim?.cancel()
            ivRadioPulse.alpha = 1f
        }
    }

    private fun httpJson(urlStr: String, method: String, body: String?): JSONObject {
        val conn = (URL(urlStr).openConnection() as HttpURLConnection).apply {
            requestMethod = method
            connectTimeout = 4000
            readTimeout = 8000
            if (body != null) {
                doOutput = true
                setRequestProperty("Content-Type", "application/json")
            }
        }
        try {
            if (body != null) {
                conn.outputStream.use { it.write(body.toByteArray(Charsets.UTF_8)) }
            }
            val stream = if (conn.responseCode in 200..299) conn.inputStream else conn.errorStream
            val txt = stream?.bufferedReader()?.use { it.readText() } ?: "{}"
            return JSONObject(txt)
        } finally {
            conn.disconnect()
        }
    }

    private class RowHolder(
        val titleCol: LinearLayout,
        val tvTitle: TextView,
        val tvSub: TextView,
        val btnStar: TextView
    ) {
        var station: StationItem? = null
        var isOnline: Boolean = false
    }

    private inner class StationListView(context: Context) : ListView(context) {
        private var pendingFocusPos: Int = -1
        private var pendingFocusStar: Boolean = false
        private var holdingFocusForRelayout: Boolean = false

        fun clearPendingFocus() {
            pendingFocusPos = -1
            if (holdingFocusForRelayout) {
                holdingFocusForRelayout = false
                isFocusable = false
                descendantFocusability = ViewGroup.FOCUS_AFTER_DESCENDANTS
            }
        }

        private fun holderOf(row: View?): RowHolder? = row?.tag as? RowHolder

        private fun isStarView(focused: View?): Boolean {
            if (focused == null) return false
            val pos = try {
                getPositionForView(focused)
            } catch (_: Throwable) {
                INVALID_POSITION
            }
            if (pos == INVALID_POSITION) return false
            val row = getChildAt(pos - firstVisiblePosition) ?: return false
            return holderOf(row)?.btnStar === focused
        }

        private fun resolveCurrentPos(): Int {
            if (pendingFocusPos in 0 until count) return pendingFocusPos
            val focused = findFocus() ?: return INVALID_POSITION
            return try {
                getPositionForView(focused)
            } catch (_: Throwable) {
                INVALID_POSITION
            }
        }

        private fun focusRowChild(pos: Int, wantStar: Boolean): Boolean {
            val childIdx = pos - firstVisiblePosition
            val row = getChildAt(childIdx) ?: return false
            val holder = holderOf(row) ?: return false
            val target = if (wantStar) holder.btnStar else holder.titleCol
            return target.requestFocus()
        }

        override fun layoutChildren() {
            super.layoutChildren()
            val pos = pendingFocusPos
            val wantStar = pendingFocusStar
            if (holdingFocusForRelayout) {
                holdingFocusForRelayout = false
                isFocusable = false
                descendantFocusability = ViewGroup.FOCUS_AFTER_DESCENDANTS
            }
            if (pos in 0 until count) {
                pendingFocusPos = -1
                focusRowChild(pos, wantStar)
            }
        }

        override fun dispatchKeyEvent(event: KeyEvent): Boolean {
            if (event.action == KeyEvent.ACTION_DOWN) {
                val countNow = count
                if (countNow > 0 && hasFocus()) {
                    val curFocused = findFocus()
                    val wantStar = if (pendingFocusPos in 0 until countNow) pendingFocusStar else isStarView(curFocused)
                    val curPos = resolveCurrentPos()
                    when (event.keyCode) {
                        KeyEvent.KEYCODE_DPAD_DOWN -> {
                            if (curPos in 0 until countNow) {
                                if (curPos >= countNow - 1) return true
                                moveVerticalTo(curPos + 1, goingDown = true, wantStar = wantStar)
                                return true
                            }
                        }
                        KeyEvent.KEYCODE_DPAD_UP -> {
                            if (curPos in 1 until countNow) {
                                moveVerticalTo(curPos - 1, goingDown = false, wantStar = wantStar)
                                return true
                            }
                        }
                    }
                }
            }
            return super.dispatchKeyEvent(event)
        }

        private fun moveVerticalTo(targetPos: Int, goingDown: Boolean, wantStar: Boolean) {
            val childIdx = targetPos - firstVisiblePosition
            val existing = if (childIdx in 0 until childCount) getChildAt(childIdx) else null
            val viewTop = paddingTop
            val viewBottom = height - paddingBottom
            if (existing != null && existing.top >= viewTop && existing.bottom <= viewBottom) {
                pendingFocusPos = -1
                if (focusRowChild(targetPos, wantStar)) return
            }

            // Target row is not attached yet or is partially clipped at top/bottom.
            // Pre-position it cleanly inside the viewport and focus its child once laid out,
            // so each D-pad press advances strictly 1 station without double-press edge stalls.
            pendingFocusPos = targetPos
            pendingFocusStar = wantStar
            val rowHeight = (existing?.height ?: getChildAt(0)?.height ?: dp(68)).coerceAtLeast(1)
            val desiredTop = if (goingDown) {
                (viewBottom - rowHeight).coerceAtLeast(viewTop)
            } else {
                viewTop
            }
            setSelectionFromTop(targetPos, desiredTop)
            holdingFocusForRelayout = true
            descendantFocusability = ViewGroup.FOCUS_BEFORE_DESCENDANTS
            isFocusable = true
            if (!isFocused) requestFocus()
        }
    }

    private fun applyRowChildFocusStyle(view: View, hasFocus: Boolean, normalColor: String, focusedColor: String) {
        val bg = view.background as? GradientDrawable ?: return
        bg.setStroke(dp(if (hasFocus) 2 else 0), Color.parseColor(if (hasFocus) "#FFFFFF" else "#00000000"))
        bg.setColor(Color.parseColor(if (hasFocus) focusedColor else normalColor))
    }

    private inner class StationAdapter : BaseAdapter() {
        override fun getCount(): Int = visibleStations.size
        override fun getItem(position: Int): Any = visibleStations[position]
        override fun getItemId(position: Int): Long = position.toLong()

        override fun getView(position: Int, convertView: View?, parent: ViewGroup?): View {
            val st = visibleStations[position]
            val activeTid = "radio:${st.id}"
            val isCurrent = (lastSnapshot.sourceType == "radio" && lastSnapshot.currentTrack?.id == activeTid)
            val isOnlineSearch = (activeFilter == "online")

            val row: LinearLayout
            val holder: RowHolder
            if (convertView is LinearLayout && convertView.tag is RowHolder) {
                row = convertView
                holder = convertView.tag as RowHolder
            } else {
                row = LinearLayout(this@RadioActivity).apply {
                    orientation = LinearLayout.HORIZONTAL
                    gravity = Gravity.CENTER_VERTICAL
                    setPadding(dp(12), dp(10), dp(12), dp(10))
                    layoutParams = ViewGroup.LayoutParams(-1, -2)
                }
                val tvTitle = TextView(this@RadioActivity).apply {
                    textSize = 15f
                    setTextColor(Color.WHITE)
                    maxLines = 1
                    ellipsize = TextUtils.TruncateAt.END
                }
                val tvSub = TextView(this@RadioActivity).apply {
                    textSize = 12f
                    maxLines = 1
                    ellipsize = TextUtils.TruncateAt.END
                }
                val titleCol = LinearLayout(this@RadioActivity).apply {
                    orientation = LinearLayout.VERTICAL
                    isFocusable = true
                    isClickable = true
                    setPadding(dp(4), dp(2), dp(8), dp(2))
                    background = GradientDrawable().apply {
                        cornerRadius = dp(10).toFloat()
                        setColor(Color.TRANSPARENT)
                    }
                    layoutParams = LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = dp(8) }
                    addView(tvTitle)
                    addView(tvSub)
                }
                val btnStar = TextView(this@RadioActivity).apply {
                    setPadding(dp(10), dp(6), dp(10), dp(6))
                    isFocusable = true
                    isClickable = true
                    background = GradientDrawable().apply {
                        cornerRadius = dp(10).toFloat()
                        setColor(Color.parseColor("#18FFFFFF"))
                    }
                }
                row.addView(titleCol)
                row.addView(btnStar)

                holder = RowHolder(titleCol, tvTitle, tvSub, btnStar)
                row.tag = holder

                titleCol.setOnFocusChangeListener { v, hasFocus ->
                    applyRowChildFocusStyle(v, hasFocus, "#00000000", "#1AFFFFFF")
                }
                titleCol.setOnClickListener {
                    holder.station?.let { playStationItem(it) }
                }
                btnStar.setOnFocusChangeListener { v, hasFocus ->
                    applyRowChildFocusStyle(v, hasFocus, "#18FFFFFF", "#2EFFFFFF")
                }
                btnStar.setOnClickListener {
                    val item = holder.station ?: return@setOnClickListener
                    toggleFavoriteStation(item, addIfOnline = holder.isOnline)
                }
            }

            holder.station = st
            holder.isOnline = isOnlineSearch

            (row.background as? GradientDrawable ?: GradientDrawable().also {
                it.cornerRadius = dp(14).toFloat()
                row.background = it
            }).apply {
                setColor(Color.parseColor(if (isCurrent) "#2B38BDF8" else "#16FFFFFF"))
                setStroke(dp(1), Color.parseColor(if (isCurrent) "#7DD3FC" else "#1EFFFFFF"))
            }

            val star = if (st.favorite) "★ " else ""
            holder.tvTitle.text = star + st.name
            holder.tvTitle.typeface = Typeface.create("sans-serif-medium", if (isCurrent) Typeface.BOLD else Typeface.NORMAL)

            val subParts = ArrayList<String>()
            if (st.genre.isNotBlank()) subParts.add(st.genre)
            if (st.codec.isNotBlank()) {
                subParts.add(if (st.bitrate > 0) "${st.codec} ${st.bitrate} kbps" else st.codec)
            }
            if (st.country.isNotBlank()) subParts.add(st.country)
            if (isCurrent && lastSnapshot.playing) subParts.add("● В ЭФИРЕ")
            holder.tvSub.text = subParts.joinToString(" · ")
            holder.tvSub.setTextColor(Color.parseColor(if (isCurrent) "#7DD3FC" else "#94A3B8"))

            holder.btnStar.text = if (isOnlineSearch) "+ В мои" else if (st.favorite) "★" else "☆"
            holder.btnStar.textSize = if (isOnlineSearch) 12f else 18f
            holder.btnStar.setTextColor(Color.parseColor(if (st.favorite || isOnlineSearch) "#FBBF24" else "#94A3B8"))

            applyRowChildFocusStyle(holder.titleCol, holder.titleCol.hasFocus(), "#00000000", "#1AFFFFFF")
            applyRowChildFocusStyle(holder.btnStar, holder.btnStar.hasFocus(), "#18FFFFFF", "#2EFFFFFF")
            return row
        }
    }
}
