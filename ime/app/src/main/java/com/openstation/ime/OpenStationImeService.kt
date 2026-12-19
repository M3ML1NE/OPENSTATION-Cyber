package com.openstation.ime

import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.StateListDrawable
import android.inputmethodservice.InputMethodService
import android.os.Handler
import android.os.Looper
import android.text.InputType
import android.text.TextUtils
import android.util.TypedValue
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.inputmethod.EditorInfo
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import org.json.JSONObject
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.HttpURLConnection
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.URL
import java.util.concurrent.Executors
import kotlin.concurrent.thread

class OpenStationImeService : InputMethodService() {

    private enum class LayoutMode { RU, EN, SYM }

    // Voice input: the station microphones record, the daemon recognises speech locally and streams
    // the running text back over UDP; the text is shown as composing text until it is final.
    private enum class DictState { IDLE, STARTING, LISTENING, FINISHING }

    private val mainHandler = Handler(Looper.getMainLooper())
    private val daemonIo = Executors.newSingleThreadExecutor()
    private var rootLayout: LinearLayout? = null
    private var keysContainer: LinearLayout? = null
    private var langBadge: TextView? = null
    private var titleView: TextView? = null
    private var levelTrack: FrameLayout? = null
    private var levelFill: View? = null
    private var micButton: Button? = null
    private var mode = LayoutMode.RU
    private var shifted = false

    private var dictState = DictState.IDLE
    private var dictSession = ""
    private var dictPrefix = ""
    private var dictCapitalize = false
    private var dictShown = ""
    private var dictSeq = 0
    private var statusMessage: String? = null
    private var statusIsError = false
    private val clearStatus = Runnable {
        statusMessage = null
        updateDictationUi()
    }

    @Volatile private var running = false
    private var udpSocket: DatagramSocket? = null

    private val gridButtons = ArrayList<List<Button>>()
    private var curRow = 0
    private var curCol = 0
    private val pendingKeyUpSwallow = HashSet<Int>()
    private val seenSeqs = ArrayDeque<String>(16)

    private val ruRows = listOf(
        listOf("й", "ц", "у", "к", "е", "н", "г", "ш", "щ", "з", "х", "ъ"),
        listOf("ф", "ы", "в", "а", "п", "р", "о", "л", "д", "ж", "э", "ё"),
        listOf("⇧", "я", "ч", "с", "м", "и", "т", "ь", "б", "ю", ".", "⌫"),
        listOf("123", "RU/EN", MIC_KEY, ",", "Пробел", "-", "_", "⏎")
    )

    private val enRows = listOf(
        listOf("q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "-", "_"),
        listOf("a", "s", "d", "f", "g", "h", "j", "k", "l", ";", "'", "/"),
        listOf("⇧", "z", "x", "c", "v", "b", "n", "m", ",", ".", "?", "⌫"),
        listOf("123", "RU/EN", MIC_KEY, "@", "Пробел", ":", "!", "⏎")
    )

    private val symRows = listOf(
        listOf("1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "+", "="),
        listOf("@", "#", "$", "%", "&", "*", "(", ")", "[", "]", "{", "}"),
        listOf("/", "\\", "|", "~", "<", ">", "\"", "'", ":", ";", "?", "⌫"),
        listOf("АБВ", "ABC", MIC_KEY, ",", "Пробел", ".", "-", "⏎")
    )

    override fun onCreate() {
        super.onCreate()
        running = true
        startUdpListener()
    }

    override fun onDestroy() {
        running = false
        if (dictState != DictState.IDLE) endDictationLocal(null)
        postDaemon("/api/dictation/keyboard", JSONObject().put("shown", false))
        mainHandler.removeCallbacksAndMessages(null)
        try { udpSocket?.close() } catch (_: Exception) {}
        daemonIo.shutdown()
        super.onDestroy()
    }

    override fun onEvaluateFullscreenMode(): Boolean = false

    override fun onEvaluateInputViewShown(): Boolean {
        super.onEvaluateInputViewShown()
        return true
    }

    override fun onCreateInputView(): View {
        val outer = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.parseColor("#EE0B0E14"))
            val padH = dp(28)
            val padV = dp(12)
            setPadding(padH, padV, padH, padV)
        }

        val header = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(4), 0, dp(4), dp(6))
        }
        val title = TextView(this).apply {
            text = DEFAULT_TITLE
            setTextColor(Color.parseColor("#94A3B8"))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.START
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply {
                marginEnd = dp(12)
            }
        }
        titleView = title
        val badge = TextView(this).apply {
            setTextColor(Color.parseColor("#00D4FF"))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            typeface = Typeface.DEFAULT_BOLD
        }
        langBadge = badge
        header.addView(title)
        header.addView(badge)
        outer.addView(header)

        // Microphone level while dictating: a thin bar that follows the voice.
        val track = FrameLayout(this).apply {
            layoutParams = LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(3)).apply {
                bottomMargin = dp(6)
                leftMargin = dp(4)
                rightMargin = dp(4)
            }
            background = GradientDrawable().apply {
                setColor(Color.parseColor("#1E293B"))
                cornerRadius = dp(2).toFloat()
            }
            alpha = 0f
        }
        val fill = View(this).apply {
            layoutParams = FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT)
            background = GradientDrawable(
                GradientDrawable.Orientation.LEFT_RIGHT,
                intArrayOf(Color.parseColor("#00D4FF"), Color.parseColor("#7C3AED"), Color.parseColor("#F43F5E"))
            ).apply { cornerRadius = dp(2).toFloat() }
            pivotX = 0f
            scaleX = 0f
        }
        track.addView(fill)
        levelTrack = track
        levelFill = fill
        outer.addView(track)

        val container = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
        }
        outer.addView(container)
        rootLayout = outer
        keysContainer = container
        rebuildKeys(null)
        updateDictationUi()
        return outer
    }

    private val dictWatchdog = Runnable {
        if (dictState != DictState.IDLE) {
            endDictationLocal("Время ожидания голосового ввода истекло")
        }
    }

    override fun onStartInputView(info: EditorInfo?, restarting: Boolean) {
        super.onStartInputView(info, restarting)
        if (!restarting && dictState != DictState.IDLE) endDictationLocal(null)
        if (!restarting || gridButtons.isEmpty()) {
            shifted = false
            rebuildKeys(null)
        }
        updateDictationUi()
        postDaemon("/api/dictation/keyboard", JSONObject().put("shown", true))
    }

    override fun onFinishInputView(finishingInput: Boolean) {
        if (dictState != DictState.IDLE) endDictationLocal(null)
        postDaemon("/api/dictation/keyboard", JSONObject().put("shown", false))
        super.onFinishInputView(finishingInput)
    }

    private fun startUdpListener() {
        thread(isDaemon = true, name = "ime-udp") {
            while (running) {
                var sock: DatagramSocket? = null
                try {
                    sock = DatagramSocket(null).apply {
                        reuseAddress = true
                        bind(InetSocketAddress(InetAddress.getByName("127.0.0.1"), UDP_PORT))
                    }
                    udpSocket = sock
                    val buf = ByteArray(8192)
                    while (running) {
                        val pkt = DatagramPacket(buf, buf.size)
                        sock.receive(pkt)
                        val raw = String(pkt.data, 0, pkt.length, Charsets.UTF_8)
                        val obj = try { JSONObject(raw) } catch (_: Exception) { continue }
                        when (obj.optString("cmd")) {
                            "text" -> {
                                val txt = obj.optString("text", "")
                                val seq = obj.optString("seq", "")
                                if (txt.isNotEmpty() && markSeqNew(seq)) {
                                    mainHandler.post { commitRemoteText(txt) }
                                }
                            }
                            "dictation" -> mainHandler.post { onDictationEvent(obj) }
                            "dictation_toggle" -> mainHandler.post {
                                if (isInputViewShown) toggleDictation()
                            }
                        }
                    }
                } catch (_: Exception) {
                    if (running) {
                        try { Thread.sleep(1000) } catch (_: InterruptedException) {}
                    }
                } finally {
                    try { sock?.close() } catch (_: Exception) {}
                    if (udpSocket === sock) udpSocket = null
                }
            }
        }
    }

    @Synchronized
    private fun markSeqNew(seq: String): Boolean {
        if (seq.isEmpty()) return true
        if (seenSeqs.contains(seq)) return false
        if (seenSeqs.size >= 16) seenSeqs.removeFirst()
        seenSeqs.addLast(seq)
        return true
    }

    private fun commitRemoteText(txt: String) {
        if (dictState != DictState.IDLE) endDictationLocal(null)
        val ic = currentInputConnection ?: return
        ic.commitText(txt, 1)
    }

    // ---------------------------------------------------------------------------------------------
    // Voice input
    // ---------------------------------------------------------------------------------------------

    private fun postDaemon(path: String, body: JSONObject, onResult: ((JSONObject?) -> Unit)? = null) {
        try {
            daemonIo.execute {
                var conn: HttpURLConnection? = null
                val res = try {
                    conn = (URL("http://127.0.0.1:8080$path").openConnection() as HttpURLConnection).apply {
                        requestMethod = "POST"
                        doOutput = true
                        connectTimeout = 1500
                        readTimeout = 6000
                        setRequestProperty("Content-Type", "application/json")
                    }
                    conn.outputStream.use { it.write(body.toString().toByteArray(Charsets.UTF_8)) }
                    val stream = if (conn.responseCode in 200..299) conn.inputStream else conn.errorStream
                    val text = stream?.bufferedReader(Charsets.UTF_8)?.use { it.readText() }.orEmpty()
                    if (text.isBlank()) null else JSONObject(text)
                } catch (_: Throwable) {
                    null
                } finally {
                    try { conn?.disconnect() } catch (_: Throwable) {}
                }
                if (onResult != null && running) mainHandler.post { if (running) onResult(res) }
            }
        } catch (_: Exception) {
            // Executor already shut down (service destroyed).
        }
    }

    private fun toggleDictation() {
        when (dictState) {
            DictState.IDLE -> startDictation()
            DictState.STARTING, DictState.LISTENING -> finishDictation()
            DictState.FINISHING -> {}
        }
    }

    private fun isPasswordField(info: EditorInfo?): Boolean {
        val type = info?.inputType ?: return false
        val cls = type and InputType.TYPE_MASK_CLASS
        val variation = type and InputType.TYPE_MASK_VARIATION
        return (cls == InputType.TYPE_CLASS_TEXT && (variation == InputType.TYPE_TEXT_VARIATION_PASSWORD ||
                variation == InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD ||
                variation == InputType.TYPE_TEXT_VARIATION_WEB_PASSWORD)) ||
            (cls == InputType.TYPE_CLASS_NUMBER && variation == InputType.TYPE_NUMBER_VARIATION_PASSWORD)
    }

    private fun startDictation() {
        val ic = currentInputConnection ?: return
        // Never dictate passwords: they would be spoken aloud and shown in the keyboard header.
        if (isPasswordField(currentInputEditorInfo)) {
            flashStatus("Голосовой ввод недоступен в поле пароля", isError = true)
            return
        }
        val before = ic.getTextBeforeCursor(64, 0)?.toString().orEmpty()
        dictPrefix = if (before.isNotEmpty() && !before.last().isWhitespace()) " " else ""
        val inputType = currentInputEditorInfo?.inputType ?: 0
        val capSentences = (inputType and InputType.TYPE_TEXT_FLAG_CAP_SENTENCES) != 0
        dictCapitalize = shifted || (capSentences && isSentenceStart(before))
        if (shifted) {
            shifted = false
            refreshShiftVisuals()
        }
        dictSeq += 1
        val session = "k" + System.currentTimeMillis().toString(36) + "_" + dictSeq
        dictSession = session
        dictShown = ""
        dictState = DictState.STARTING
        statusMessage = null
        mainHandler.removeCallbacks(clearStatus)
        mainHandler.removeCallbacks(dictWatchdog)
        mainHandler.postDelayed(dictWatchdog, 25_000L)
        updateDictationUi()
        postDaemon("/api/dictation/start", JSONObject().put("session", session)) { res ->
            if (dictSession != session || dictState == DictState.IDLE) return@postDaemon
            if (res == null || !res.optBoolean("ok", false)) {
                val err = res?.optString("error").orEmpty().ifBlank { "Служба OpenStation недоступна" }
                endDictationLocal(err)
            }
        }
    }

    private fun finishDictation() {
        if (dictState != DictState.STARTING && dictState != DictState.LISTENING) return
        val session = dictSession
        dictState = DictState.FINISHING
        mainHandler.removeCallbacks(dictWatchdog)
        mainHandler.postDelayed(dictWatchdog, 15_000L)
        updateDictationUi()
        postDaemon("/api/dictation/stop", JSONObject().put("session", session)) { res ->
            if (dictSession != session || dictState == DictState.IDLE) return@postDaemon
            if (res != null && res.optBoolean("ok", false)) {
                applyFinal(res.optString("text"), "user")
            } else {
                endDictationLocal(null)
            }
        }
    }

    private fun onDictationEvent(obj: JSONObject) {
        val session = obj.optString("session")
        if (session.isEmpty() || session != dictSession || dictState == DictState.IDLE) return
        when (obj.optString("state")) {
            "loading" -> {
                statusMessage = null
                titleView?.text = "Загружаю распознавание речи (первый раз до 20 с)…"
            }
            "listening" -> {
                if (dictState == DictState.STARTING) {
                    dictState = DictState.LISTENING
                    mainHandler.removeCallbacks(dictWatchdog)
                    mainHandler.postDelayed(dictWatchdog, 65_000L)
                    updateDictationUi()
                }
                showPartial(obj.optString("text"))
                val level = obj.optDouble("level", -1.0)
                if (level >= 0) showLevel(level.toFloat())
            }
            "final" -> applyFinal(obj.optString("text"), obj.optString("reason"))
            "error" -> endDictationLocal(obj.optString("error").ifBlank { "Ошибка распознавания" })
        }
    }

    private fun formatDictated(raw: String): String {
        var t = raw.trim()
        if (t.isEmpty()) return ""
        if (dictCapitalize) t = t.substring(0, 1).uppercase() + t.substring(1)
        return dictPrefix + t
    }

    private fun showPartial(raw: String) {
        val shown = formatDictated(raw)
        if (shown != dictShown) {
            currentInputConnection?.setComposingText(shown, 1)
            dictShown = shown
        }
        updateDictationTitle()
    }

    private fun applyFinal(raw: String, reason: String) {
        val shown = formatDictated(raw)
        val ic = currentInputConnection
        if (ic != null) {
            if (shown.isNotEmpty()) {
                ic.commitText(shown, 1)
            } else {
                if (dictShown.isNotEmpty()) ic.setComposingText("", 1)
                ic.finishComposingText()
            }
        }
        mainHandler.removeCallbacks(dictWatchdog)
        resetDictation()
        if (shown.isEmpty()) {
            flashStatus(
                if (reason == "no_speech") "Не расслышала — нажмите 🎤 и говорите после сигнала"
                else "Ничего не распознано",
                isError = true
            )
        } else {
            updateDictationUi()
        }
    }

    // Ends dictation on the keyboard side: whatever was recognised so far stays in the field.
    private fun endDictationLocal(error: String?) {
        mainHandler.removeCallbacks(dictWatchdog)
        val session = dictSession
        if (dictShown.isNotEmpty()) currentInputConnection?.finishComposingText()
        mainHandler.removeCallbacks(dictWatchdog)
        resetDictation()
        if (session.isNotEmpty()) postDaemon("/api/dictation/cancel", JSONObject().put("session", session))
        if (error != null) flashStatus(error, isError = true) else updateDictationUi()
    }

    private fun resetDictation() {
        dictState = DictState.IDLE
        dictSession = ""
        dictShown = ""
    }

    private fun isSentenceStart(before: String): Boolean {
        val t = before.trimEnd(' ', '\t')
        return t.isEmpty() || t.last() == '.' || t.last() == '!' || t.last() == '?' || t.last() == '\n'
    }

    private fun flashStatus(msg: String, isError: Boolean) {
        statusMessage = msg
        statusIsError = isError
        mainHandler.removeCallbacks(clearStatus)
        mainHandler.postDelayed(clearStatus, 3200)
        updateDictationUi()
    }

    private fun showLevel(level: Float) {
        val fill = levelFill ?: return
        fill.animate().scaleX(level.coerceIn(0.02f, 1f)).setDuration(110).start()
        micButton?.animate()?.scaleX(1f + 0.10f * level)?.scaleY(1f + 0.10f * level)?.setDuration(110)?.start()
    }

    private fun updateDictationTitle() {
        val title = titleView ?: return
        val msg = statusMessage
        when {
            dictState == DictState.STARTING -> {
                title.text = "Включаю микрофон…"
                title.setTextColor(Color.parseColor("#FDA4AF"))
            }
            dictState == DictState.LISTENING -> {
                title.text = if (dictShown.isEmpty()) "Говорите — текст появится в поле" else "🎤 " + dictShown.trim()
                title.setTextColor(Color.parseColor("#FFE4E6"))
            }
            dictState == DictState.FINISHING -> {
                title.text = "Дописываю…"
                title.setTextColor(Color.parseColor("#FDA4AF"))
            }
            msg != null -> {
                title.text = msg
                title.setTextColor(Color.parseColor(if (statusIsError) "#FCA5A5" else "#86EFAC"))
            }
            else -> {
                title.text = DEFAULT_TITLE
                title.setTextColor(Color.parseColor("#94A3B8"))
            }
        }
    }

    private fun updateDictationUi() {
        val active = dictState != DictState.IDLE
        updateDictationTitle()
        micButton?.let { btn ->
            btn.background = if (active) makeMicActiveBg() else makeKeyBg()
            if (!active) btn.animate().scaleX(1f).scaleY(1f).setDuration(150).start()
        }
        levelTrack?.animate()?.alpha(if (active) 1f else 0f)?.setDuration(180)?.start()
        if (!active) levelFill?.animate()?.scaleX(0f)?.setDuration(180)?.start()
        refreshBadge()
    }

    // ---------------------------------------------------------------------------------------------
    // Keyboard grid
    // ---------------------------------------------------------------------------------------------

    private fun makeKeyBg(): StateListDrawable {
        val focused = GradientDrawable().apply {
            setColor(Color.parseColor("#006F8B"))
            setStroke(dp(2), Color.parseColor("#E0F2FE"))
            cornerRadius = dp(8).toFloat()
        }
        val pressed = GradientDrawable().apply {
            setColor(Color.parseColor("#7C3AED"))
            cornerRadius = dp(8).toFloat()
        }
        val normal = GradientDrawable().apply {
            setColor(Color.parseColor("#1E293B"))
            setStroke(1, Color.parseColor("#334155"))
            cornerRadius = dp(8).toFloat()
        }
        return StateListDrawable().apply {
            addState(intArrayOf(android.R.attr.state_pressed), pressed)
            addState(intArrayOf(android.R.attr.state_selected), focused)
            addState(intArrayOf(android.R.attr.state_focused), focused)
            addState(intArrayOf(), normal)
        }
    }

    private fun makeMicActiveBg(): StateListDrawable {
        val focused = GradientDrawable().apply {
            setColor(Color.parseColor("#E11D48"))
            setStroke(dp(2), Color.parseColor("#FFE4E6"))
            cornerRadius = dp(8).toFloat()
        }
        val normal = GradientDrawable().apply {
            setColor(Color.parseColor("#BE123C"))
            setStroke(1, Color.parseColor("#FB7185"))
            cornerRadius = dp(8).toFloat()
        }
        return StateListDrawable().apply {
            addState(intArrayOf(android.R.attr.state_pressed), focused)
            addState(intArrayOf(android.R.attr.state_selected), focused)
            addState(intArrayOf(android.R.attr.state_focused), focused)
            addState(intArrayOf(), normal)
        }
    }

    private fun currentRows(): List<List<String>> = when (mode) {
        LayoutMode.RU -> ruRows
        LayoutMode.EN -> enRows
        LayoutMode.SYM -> symRows
    }

    private fun updateSelection(r: Int, c: Int) {
        if (gridButtons.isEmpty()) return
        curRow = r.coerceIn(0, gridButtons.lastIndex)
        curCol = c.coerceIn(0, gridButtons[curRow].lastIndex)
        for (ri in gridButtons.indices) {
            val rowBtns = gridButtons[ri]
            for (ci in rowBtns.indices) {
                val sel = (ri == curRow && ci == curCol)
                rowBtns[ci].isSelected = sel
                if (sel) rowBtns[ci].requestFocus()
            }
        }
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent): Boolean {
        if (isInputViewShown && gridButtons.isNotEmpty()) {
            when (keyCode) {
                KeyEvent.KEYCODE_DPAD_LEFT -> {
                    val rowLen = gridButtons[curRow].size
                    updateSelection(curRow, (curCol - 1 + rowLen) % rowLen)
                    pendingKeyUpSwallow.add(keyCode)
                    return true
                }
                KeyEvent.KEYCODE_DPAD_RIGHT -> {
                    val rowLen = gridButtons[curRow].size
                    updateSelection(curRow, (curCol + 1) % rowLen)
                    pendingKeyUpSwallow.add(keyCode)
                    return true
                }
                KeyEvent.KEYCODE_DPAD_UP -> {
                    if (curRow > 0) {
                        val oldLen = gridButtons[curRow].size
                        val nextRow = curRow - 1
                        val newLen = gridButtons[nextRow].size
                        val mappedCol = (((curCol + 0.5) / oldLen) * newLen).toInt().coerceIn(0, newLen - 1)
                        updateSelection(nextRow, mappedCol)
                    }
                    pendingKeyUpSwallow.add(keyCode)
                    return true
                }
                KeyEvent.KEYCODE_DPAD_DOWN -> {
                    if (curRow < gridButtons.lastIndex) {
                        val oldLen = gridButtons[curRow].size
                        val nextRow = curRow + 1
                        val newLen = gridButtons[nextRow].size
                        val mappedCol = (((curCol + 0.5) / oldLen) * newLen).toInt().coerceIn(0, newLen - 1)
                        updateSelection(nextRow, mappedCol)
                    }
                    pendingKeyUpSwallow.add(keyCode)
                    return true
                }
                KeyEvent.KEYCODE_DPAD_CENTER, KeyEvent.KEYCODE_ENTER -> {
                    pendingKeyUpSwallow.add(keyCode)
                    val rows = currentRows()
                    if (curRow in rows.indices && curCol in rows[curRow].indices) {
                        val key = rows[curRow][curCol]
                        gridButtons.getOrNull(curRow)?.getOrNull(curCol)?.isPressed = true
                        if (event.repeatCount == 0 || key == "⌫") {
                            handleKeyPress(key)
                        }
                    }
                    return true
                }
            }
        }
        return super.onKeyDown(keyCode, event)
    }

    override fun onKeyUp(keyCode: Int, event: KeyEvent): Boolean {
        if (pendingKeyUpSwallow.remove(keyCode)) {
            if (keyCode == KeyEvent.KEYCODE_DPAD_CENTER || keyCode == KeyEvent.KEYCODE_ENTER) {
                gridButtons.getOrNull(curRow)?.getOrNull(curCol)?.isPressed = false
            }
            return true
        }
        return super.onKeyUp(keyCode, event)
    }

    private fun formatKeyLabel(k: String): String = when {
        k == "Пробел" -> "Пробел"
        k == "RU/EN" -> if (mode == LayoutMode.RU) "ENG" else "РУС"
        shifted && k.length == 1 -> k.uppercase()
        else -> k
    }

    private fun refreshBadge() {
        langBadge?.text = when {
            dictState != DictState.IDLE -> "ГОЛОС • РУССКИЙ"
            mode == LayoutMode.RU -> if (shifted) "РУС (ЗАГЛ) • Web UTF-8 • 🎤 голос" else "РУС • Web UTF-8 • 🎤 голос"
            mode == LayoutMode.EN -> if (shifted) "ENG (CAPS) • Web UTF-8 • 🎤 голос" else "ENG • Web UTF-8 • 🎤 голос"
            else -> "СИМВОЛЫ"
        }
        langBadge?.setTextColor(Color.parseColor(if (dictState != DictState.IDLE) "#FB7185" else "#00D4FF"))
    }

    private fun refreshShiftVisuals() {
        refreshBadge()
        val rows = currentRows()
        for (ri in rows.indices) {
            val row = rows[ri]
            val btns = gridButtons.getOrNull(ri) ?: continue
            for (ci in row.indices) {
                val btn = btns.getOrNull(ci) ?: continue
                val k = row[ci]
                if (k.length == 1) {
                    val nextLabel = formatKeyLabel(k)
                    if (btn.text?.toString() != nextLabel) btn.text = nextLabel
                }
            }
        }
    }

    private fun rebuildKeys(focusKeyTag: String? = null) {
        val container = keysContainer ?: return
        container.removeAllViews()
        gridButtons.clear()
        micButton = null
        refreshShiftVisuals()

        val rows = currentRows()

        var targetRow = if (focusKeyTag == null) 0 else curRow
        var targetCol = if (focusKeyTag == null) 0 else curCol
        for (ri in rows.indices) {
            val row = rows[ri]
            val rowBtns = ArrayList<Button>(row.size)
            val rowView = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                layoutParams = LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT,
                    dp(46)
                ).apply { bottomMargin = dp(6) }
            }
            for (ci in row.indices) {
                val k = row[ci]
                val label = formatKeyLabel(k)
                val weight = when (k) {
                    "Пробел" -> 3.6f
                    "RU/EN", "123", "АБВ", "ABC", "⏎" -> 1.5f
                    MIC_KEY -> 1.3f
                    else -> 1.0f
                }
                val btn = Button(this).apply {
                    text = label
                    isAllCaps = false
                    setTextColor(Color.WHITE)
                    setTextSize(TypedValue.COMPLEX_UNIT_SP, if (k == MIC_KEY) 17f else 15f)
                    background = if (k == MIC_KEY && dictState != DictState.IDLE) makeMicActiveBg() else makeKeyBg()
                    isFocusable = true
                    isFocusableInTouchMode = true
                    setPadding(dp(4), 0, dp(4), 0)
                    layoutParams = LinearLayout.LayoutParams(
                        0,
                        LinearLayout.LayoutParams.MATCH_PARENT,
                        weight
                    ).apply { marginEnd = dp(5) }
                    setOnClickListener {
                        updateSelection(ri, ci)
                        handleKeyPress(k)
                    }
                }
                if (k == MIC_KEY) micButton = btn
                if (focusKeyTag != null && focusKeyTag == k) {
                    targetRow = ri
                    targetCol = ci
                }
                rowBtns.add(btn)
                rowView.addView(btn)
            }
            gridButtons.add(rowBtns)
            container.addView(rowView)
        }
        mainHandler.post { updateSelection(targetRow, targetCol) }
    }

    private fun handleKeyPress(k: String) {
        if (k == MIC_KEY) {
            toggleDictation()
            return
        }
        // Any other key ends dictation; what was recognised so far stays in the field.
        if (dictState != DictState.IDLE) endDictationLocal(null)
        val ic = currentInputConnection
        when (k) {
            "⇧" -> {
                shifted = !shifted
                refreshShiftVisuals()
            }
            "RU/EN" -> {
                mode = if (mode == LayoutMode.RU) LayoutMode.EN else LayoutMode.RU
                rebuildKeys("RU/EN")
            }
            "АБВ" -> {
                mode = LayoutMode.RU
                rebuildKeys("RU/EN")
            }
            "ABC" -> {
                mode = LayoutMode.EN
                rebuildKeys("RU/EN")
            }
            "123" -> {
                mode = LayoutMode.SYM
                rebuildKeys("АБВ")
            }
            "⌫" -> {
                sendDownUpKeyEvents(KeyEvent.KEYCODE_DEL)
            }
            "Пробел" -> {
                ic?.commitText(" ", 1)
            }
            "⏎" -> {
                val handled = sendDefaultEditorAction(true)
                if (!handled) {
                    sendDownUpKeyEvents(KeyEvent.KEYCODE_ENTER)
                }
                requestHideSelf(0)
            }
            else -> {
                val out = if (shifted && k.length == 1) k.uppercase() else k
                ic?.commitText(out, 1)
                if (shifted) {
                    shifted = false
                    refreshShiftVisuals()
                }
            }
        }
    }

    private fun dp(v: Int): Int =
        TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v.toFloat(), resources.displayMetrics).toInt()

    companion object {
        const val UDP_PORT = 8085
        const val MIC_KEY = "🎤"
        const val DEFAULT_TITLE = "OpenStation Клавиатура"
    }
}
