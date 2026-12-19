package com.openstation.launcher

import android.app.Activity
import android.app.PendingIntent
import android.app.SearchManager
import android.content.Intent
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.speech.RecognizerIntent
import android.util.TypedValue
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.TextView
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledExecutorService
import java.util.concurrent.ScheduledFuture
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Handles `android.speech.action.RECOGNIZE_SPEECH` and `WEB_SEARCH` for Android TV apps
 * (NUM, Lampa, Leanback search bars, browsers) using the station's local microphone & Sherpa ASR.
 */
class VoiceSearchActivity : Activity() {

    private val handler = Handler(Looper.getMainLooper())
    private val io: ScheduledExecutorService = Executors.newSingleThreadScheduledExecutor()

    private lateinit var orbRing: View
    private lateinit var levelBar: ProgressBar
    private lateinit var tvPrompt: TextView
    private lateinit var tvStatus: TextView
    private lateinit var tvTranscript: TextView
    private lateinit var btnDone: TextView
    private lateinit var btnRetry: TextView
    private lateinit var btnCancel: TextView

    @Volatile private var sessionId = ""
    @Volatile private var finishedResult = false
    private var pollFuture: ScheduledFuture<*>? = null
    private val finishingEarly = AtomicBoolean(false)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        StationAudioService.ensureStarted(this)
        buildUi()
        startSession()
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        if (keyCode == KeyEvent.KEYCODE_BACK || keyCode == KeyEvent.KEYCODE_ESCAPE) {
            cancelAndClose()
            return true
        }
        return super.onKeyDown(keyCode, event)
    }

    override fun onDestroy() {
        pollFuture?.cancel(false)
        val sid = sessionId
        if (!finishedResult && sid.isNotBlank()) {
            Thread { DictationHttpClient.cancel(sid) }.start()
        }
        io.shutdownNow()
        super.onDestroy()
    }

    private fun dp(v: Int): Int = (v * resources.displayMetrics.density).toInt()

    private fun buildUi() {
        val root = FrameLayout(this).apply {
            setBackgroundColor(Color.parseColor("#B8030711"))
            setOnClickListener { cancelAndClose() }
        }

        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            setBackgroundResource(R.drawable.bg_card_bork_hero)
            setPadding(dp(28), dp(24), dp(28), dp(22))
            isClickable = true
            layoutParams = FrameLayout.LayoutParams(dp(560), ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER)
        }

        val micBox = FrameLayout(this).apply {
            layoutParams = LinearLayout.LayoutParams(dp(74), dp(74)).apply { bottomMargin = dp(14) }
        }
        orbRing = View(this).apply {
            background = GradientDrawable().apply {
                shape = GradientDrawable.OVAL
                setColor(Color.parseColor("#2E00D4FF"))
                setStroke(dp(2), Color.parseColor("#38BDF8"))
            }
            layoutParams = FrameLayout.LayoutParams(dp(74), dp(74), Gravity.CENTER)
        }
        val ivMic = ImageView(this).apply {
            setImageResource(R.drawable.ic_hw_mic_on)
            setColorFilter(Color.parseColor("#38BDF8"))
            scaleType = ImageView.ScaleType.FIT_CENTER
            layoutParams = FrameLayout.LayoutParams(dp(34), dp(34), Gravity.CENTER)
        }
        micBox.addView(orbRing)
        micBox.addView(ivMic)
        card.addView(micBox)

        tvPrompt = TextView(this).apply {
            text = SpeechSearchPolicy.parsePromptText(intent?.getStringExtra(RecognizerIntent.EXTRA_PROMPT))
            setTextColor(UiTokens.TEXT_PRIMARY)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 19f)
            typeface = Typeface.create("sans-serif-medium", Typeface.BOLD)
            gravity = Gravity.CENTER
        }
        card.addView(tvPrompt)

        tvStatus = TextView(this).apply {
            text = "Подключение к микрофону..."
            setTextColor(Color.parseColor("#38BDF8"))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f)
            gravity = Gravity.CENTER
            setPadding(0, dp(6), 0, dp(14))
        }
        card.addView(tvStatus)

        levelBar = ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply {
            max = 100
            progress = 8
            progressDrawable = getDrawable(R.drawable.bg_progress_gold)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(6)).apply {
                bottomMargin = dp(14)
            }
        }
        card.addView(levelBar)

        tvTranscript = TextView(this).apply {
            text = ""
            hint = "Распознанный текст появится здесь"
            setHintTextColor(Color.parseColor("#64748B"))
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 16.5f)
            gravity = Gravity.CENTER
            minHeight = dp(52)
            setPadding(dp(16), dp(12), dp(16), dp(12))
            background = GradientDrawable().apply {
                setColor(Color.parseColor("#3D0B1324"))
                setStroke(dp(1), Color.parseColor("#2B7DD3FC"))
                cornerRadius = dp(14).toFloat()
            }
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = dp(18)
            }
        }
        card.addView(tvTranscript)

        val btnRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
        }
        btnCancel = makeButton("Отмена", gold = false) { cancelAndClose() }.apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(40)).apply {
                marginEnd = dp(10)
            }
        }
        btnRetry = makeButton("Повторить", gold = false) { startSession() }.apply {
            visibility = View.GONE
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(40)).apply {
                marginEnd = dp(10)
            }
        }
        btnDone = makeButton("Готово", gold = true) { finishSessionEarly() }.apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(40))
        }
        btnRow.addView(btnCancel)
        btnRow.addView(btnRetry)
        btnRow.addView(btnDone)
        card.addView(btnRow)

        root.addView(card)
        setContentView(root)
        btnDone.requestFocus()
    }

    private fun makeButton(title: String, gold: Boolean, onClick: () -> Unit): TextView =
        TextView(this).apply {
            text = title
            setTextColor(Color.parseColor(if (gold) "#0B0F17" else "#E2E8F0"))
            textSize = 13f
            typeface = Typeface.DEFAULT_BOLD
            gravity = Gravity.CENTER
            setPadding(dp(20), 0, dp(20), 0)
            setBackgroundResource(if (gold) R.drawable.bg_pill_gold else R.drawable.bg_pill)
            isFocusable = true
            isClickable = true
            setOnClickListener { onClick() }
            setOnFocusChangeListener { v, hasFocus ->
                v.animate().scaleX(if (hasFocus) 1.07f else 1f).scaleY(if (hasFocus) 1.07f else 1f).setDuration(110).start()
            }
        }

    private fun startSession() {
        pollFuture?.cancel(false)
        finishingEarly.set(false)
        val sid = "vs_${System.currentTimeMillis()}"
        sessionId = sid

        handler.post {
            btnRetry.visibility = View.GONE
            btnDone.visibility = View.VISIBLE
            btnDone.isEnabled = true
            tvTranscript.text = ""
            tvStatus.setTextColor(Color.parseColor("#38BDF8"))
            tvStatus.text = "Запуск распознавания..."
            levelBar.progress = 8
            btnDone.requestFocus()
        }

        io.execute {
            val res = DictationHttpClient.start(sid)
            if (sessionId != sid) return@execute
            if (!res.ok) {
                handler.post { showErrorState(res.error) }
                return@execute
            }
            pollFuture = io.scheduleWithFixedDelay({
                if (sessionId != sid) return@scheduleWithFixedDelay
                val snap = DictationHttpClient.status(sid) ?: return@scheduleWithFixedDelay
                if (sessionId != sid) return@scheduleWithFixedDelay
                handler.post { renderSnapshot(sid, snap) }
            }, 60L, 80L, TimeUnit.MILLISECONDS)
        }
    }

    private fun renderSnapshot(sid: String, snap: DictationStatusSnapshot) {
        if (sessionId != sid || finishedResult) return
        when (snap.state) {
            "starting", "loading" -> {
                tvStatus.text = if (snap.state == "loading" || snap.modelLoading) {
                    "Загружаю модель речи..."
                } else {
                    "Подготовка микрофона..."
                }
            }
            "listening" -> {
                tvStatus.setTextColor(Color.parseColor("#34D399"))
                tvStatus.text = "Слушаю — говорите"
                val normLvl = snap.level.coerceIn(0f, 1f)
                levelBar.progress = (8 + (normLvl * 92f).toInt()).coerceIn(8, 100)
                val s = 1f + normLvl * 0.24f
                orbRing.scaleX = s
                orbRing.scaleY = s
                val clean = SpeechSearchPolicy.normalizeRecognizedQuery(snap.text)
                if (clean.isNotEmpty()) tvTranscript.text = clean
            }
            "final" -> {
                pollFuture?.cancel(false)
                val clean = SpeechSearchPolicy.normalizeRecognizedQuery(snap.text)
                if (clean.isEmpty()) {
                    showErrorState("Речь не распознана — попробуйте сказать чуть громче")
                } else {
                    returnSuccess(clean)
                }
            }
            "error" -> {
                pollFuture?.cancel(false)
                showErrorState(snap.error.ifBlank { "Распознавание речи недоступно" })
            }
            "cancelled", "idle" -> {
                pollFuture?.cancel(false)
                showErrorState("Голосовой ввод отменён")
            }
        }
    }

    private fun finishSessionEarly() {
        val sid = sessionId
        if (sid.isBlank() || finishedResult || !finishingEarly.compareAndSet(false, true)) return
        tvStatus.text = "Завершаю..."
        btnDone.isEnabled = false
        try {
            io.execute {
                val res = DictationHttpClient.stop(sid)
                if (sessionId != sid) return@execute
                handler.post {
                    if (finishedResult || isFinishing || isDestroyed) return@post
                    val clean = SpeechSearchPolicy.normalizeRecognizedQuery(res.text)
                    if (res.ok && clean.isNotEmpty()) {
                        returnSuccess(clean)
                    } else {
                        showErrorState("Речь не распознана")
                    }
                }
            }
        } catch (_: Throwable) {}
    }

    private fun showErrorState(msg: String) {
        pollFuture?.cancel(false)
        finishingEarly.set(false)
        orbRing.scaleX = 1f
        orbRing.scaleY = 1f
        levelBar.progress = 0
        tvStatus.setTextColor(Color.parseColor("#FCA5A5"))
        tvStatus.text = msg
        btnDone.visibility = View.GONE
        btnRetry.visibility = View.VISIBLE
        btnRetry.requestFocus()
    }

    private fun returnSuccess(query: String) {
        if (finishedResult) return
        finishedResult = true
        pollFuture?.cancel(false)
        val maxResults = intent?.getIntExtra(RecognizerIntent.EXTRA_MAX_RESULTS, 5) ?: 5
        val results = SpeechSearchPolicy.buildResultsList(query, maxResults)
        val outIntent = Intent().apply {
            putStringArrayListExtra(RecognizerIntent.EXTRA_RESULTS, results)
            putExtra(RecognizerIntent.EXTRA_CONFIDENCE_SCORES, SpeechSearchPolicy.buildConfidenceArray(results.size))
        }
        val pi = intent?.getParcelableExtra<PendingIntent>(RecognizerIntent.EXTRA_RESULTS_PENDINGINTENT)
        if (pi != null) {
            try {
                val fill = Intent(outIntent)
                intent?.getBundleExtra(RecognizerIntent.EXTRA_RESULTS_PENDINGINTENT_BUNDLE)?.let {
                    fill.putExtras(it)
                }
                fill.putExtra(SearchManager.QUERY, query)
                pi.send(this, Activity.RESULT_OK, fill)
            } catch (_: Throwable) {}
        }
        setResult(Activity.RESULT_OK, outIntent)
        finish()
        overridePendingTransition(android.R.anim.fade_in, android.R.anim.fade_out)
    }

    private fun cancelAndClose() {
        if (finishedResult) return
        finishedResult = true
        pollFuture?.cancel(false)
        val sid = sessionId
        sessionId = ""
        if (sid.isNotBlank()) Thread { DictationHttpClient.cancel(sid) }.start()
        setResult(Activity.RESULT_CANCELED)
        finish()
        overridePendingTransition(android.R.anim.fade_in, android.R.anim.fade_out)
    }
}
