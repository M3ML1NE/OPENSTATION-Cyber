package com.openstation.mobile

import android.app.Activity
import android.app.AlertDialog
import android.content.Context
import android.content.Intent
import android.os.Bundle
import android.view.LayoutInflater
import android.view.View
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputMethodManager
import android.widget.Button
import android.widget.CheckBox
import android.widget.EditText
import android.widget.ImageButton
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.TextView
import android.widget.Toast
import java.text.DateFormat
import java.util.Date
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors

class SetupActivity : Activity() {

    private lateinit var hostInput: EditText
    private lateinit var portInput: EditText
    private lateinit var rememberCheck: CheckBox
    private lateinit var connectButton: Button
    private lateinit var discoverButton: Button
    private lateinit var connectProgress: ProgressBar
    private lateinit var statusText: TextView
    private lateinit var savedList: LinearLayout
    private lateinit var savedEmpty: TextView
    private lateinit var discoveredSection: LinearLayout
    private lateinit var discoveredList: LinearLayout
    private lateinit var discoveredEmpty: TextView
    private lateinit var versionText: TextView

    private lateinit var store: StationStore
    private val executor: ExecutorService = Executors.newSingleThreadExecutor()

    private var mdns: MdnsDiscovery? = null
    private var probing = false
    private var discovering = false
    private var discoveredCount = 0
    private var fromMain = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_setup)

        store = StationStore(this)
        fromMain = intent.getBooleanExtra(IntentKeys.EXTRA_FROM_MAIN, false)

        bindViews()
        applyPrefill()
        renderSaved()

        connectButton.setOnClickListener { connect() }
        discoverButton.setOnClickListener { discover() }

        hostInput.setOnEditorActionListener { _, actionId, _ ->
            if (actionId == EditorInfo.IME_ACTION_NEXT) {
                portInput.requestFocus()
                true
            } else {
                false
            }
        }
        portInput.setOnEditorActionListener { _, actionId, _ ->
            if (actionId == EditorInfo.IME_ACTION_DONE) {
                connect()
                true
            } else {
                false
            }
        }
    }

    private fun bindViews() {
        hostInput = findViewById(R.id.hostInput)
        portInput = findViewById(R.id.portInput)
        rememberCheck = findViewById(R.id.rememberCheck)
        connectButton = findViewById(R.id.connectButton)
        discoverButton = findViewById(R.id.discoverButton)
        connectProgress = findViewById(R.id.connectProgress)
        statusText = findViewById(R.id.statusText)
        savedList = findViewById(R.id.savedList)
        savedEmpty = findViewById(R.id.savedEmpty)
        discoveredSection = findViewById(R.id.discoveredSection)
        discoveredList = findViewById(R.id.discoveredList)
        discoveredEmpty = findViewById(R.id.discoveredEmpty)
        versionText = findViewById(R.id.versionText)

        versionText.text = getString(R.string.version_format, BuildConfig.VERSION_NAME)
    }

    private fun applyPrefill() {
        val prefillHost = intent.getStringExtra(IntentKeys.EXTRA_PREFILL_HOST)
        val prefillPort = intent.getIntExtra(
            IntentKeys.EXTRA_PREFILL_PORT,
            StationAddress.DEFAULT_PORT
        )

        val host = prefillHost?.takeIf { it.isNotBlank() }
            ?: store.lastHost()
        val port = if (prefillHost?.isNotBlank() == true) prefillPort else store.lastPort()

        if (host.isNotBlank()) {
            hostInput.setText(host)
        }
        portInput.setText(port.toString())

        if (host.isBlank()) {
            statusText.visibility = View.GONE
        }
    }

    private fun connect() {
        if (probing) return

        val rawHost = hostInput.text.toString().trim()
        if (rawHost.isEmpty()) {
            hostInput.error = getString(R.string.error_host_required)
            hostInput.requestFocus()
            return
        }
        hostInput.error = null

        val portText = portInput.text.toString().trim()
        val fallbackPort = if (portText.isEmpty()) {
            StationAddress.DEFAULT_PORT
        } else {
            portText.toIntOrNull()
        }
        if (fallbackPort == null || fallbackPort !in 1..65535) {
            portInput.error = getString(R.string.error_port_invalid)
            portInput.requestFocus()
            return
        }
        portInput.error = null

        val address = try {
            StationAddress.parse(rawHost, fallbackPort)
        } catch (_: Exception) {
            hostInput.error = getString(R.string.error_host_required)
            hostInput.requestFocus()
            return
        }

        mdns?.stop()
        mdns = null
        discovering = false
        hideKeyboard()
        showBusy(true, discovering = false)
        statusText.visibility = View.GONE

        executor.execute {
            try {
                val info = StationProbe.probe(address)
                runOnUiThread {
                    if (!isFinishing && !isDestroyed) {
                        onProbeSuccess(info)
                    }
                }
            } catch (e: ProbeException) {
                runOnUiThread {
                    if (!isFinishing && !isDestroyed) {
                        showBusy(false, discovering = false)
                        showError(probeErrorMessage(e))
                    }
                }
            } catch (e: Exception) {
                runOnUiThread {
                    if (!isFinishing && !isDestroyed) {
                        showBusy(false, discovering = false)
                        showError(getString(R.string.error_connect))
                    }
                }
            }
        }
    }

    private fun onProbeSuccess(info: StationInfo) {
        showBusy(false, discovering = false)

        val displayName = info.device.ifBlank {
            info.hostname.ifBlank {
                info.address.displayAddress
            }
        }
        val station = Station(
            address = info.address,
            name = displayName,
            firmware = info.firmware,
            lastSeen = System.currentTimeMillis(),
        )

        if (rememberCheck.isChecked) {
            store.remember(station)
        }

        Toast.makeText(
            this,
            getString(R.string.connected_to, displayName),
            Toast.LENGTH_SHORT
        ).show()

        val result = Intent()
            .putExtra(IntentKeys.EXTRA_BASE_URL, info.address.baseUrl)
            .putExtra(IntentKeys.EXTRA_STATION_NAME, displayName)
            .putExtra(IntentKeys.EXTRA_FIRMWARE, info.firmware)

        if (fromMain) {
            setResult(RESULT_OK, result)
            finish()
        } else {
            result.setClass(this, MainActivity::class.java)
            startActivity(result)
            finish()
        }
    }

    private fun discover() {
        if (discovering || probing) return

        discovering = true
        discoveredCount = 0
        discoveredSection.visibility = View.VISIBLE
        discoveredEmpty.visibility = View.GONE
        discoveredList.removeAllViews()
        hideKeyboard()
        showStatus(getString(R.string.searching_hint), isError = false)
        showBusy(true, discovering = true)

        mdns?.stop()
        mdns = MdnsDiscovery(
            context = this,
            onFound = { onDiscovered(it) },
            onFinished = {
                if (!isFinishing && !isDestroyed && discovering) {
                    finishDiscovery()
                }
            },
        ).also { it.start() }
    }

    private fun onDiscovered(discovered: MdnsDiscovery.DiscoveredStation) {
        if (!discovering) return
        discoveredCount += 1
        discoveredEmpty.visibility = View.GONE

        val row = LayoutInflater.from(this).inflate(R.layout.item_station, discoveredList, false)
        row.findViewById<TextView>(R.id.stationName).text = discovered.name
        row.findViewById<TextView>(R.id.stationAddress).text =
            buildString {
                if (discovered.host.contains(':')) append('[').append(discovered.host).append(']')
                else append(discovered.host)
                append(':').append(discovered.port)
            }
        row.findViewById<TextView>(R.id.stationMeta).text = getString(R.string.discovered_title)
        row.findViewById<View>(R.id.statusDot).setBackgroundResource(R.drawable.bg_dot_ok)
        row.findViewById<ImageButton>(R.id.deleteButton).visibility = View.GONE
        row.findViewById<ImageView>(R.id.arrowIcon).visibility = View.VISIBLE

        row.setOnClickListener {
            hostInput.setText(hostForInput(discovered.host))
            portInput.setText(discovered.port.toString())
            connect()
        }

        val params = LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.MATCH_PARENT,
            LinearLayout.LayoutParams.WRAP_CONTENT
        ).apply { bottomMargin = dp(8) }
        discoveredList.addView(row, params)
    }

    private fun finishDiscovery() {
        discovering = false
        showBusy(false, discovering = false)
        if (discoveredCount == 0) {
            discoveredEmpty.visibility = View.VISIBLE
            showStatus(getString(R.string.search_finished_none), isError = false)
        } else {
            discoveredEmpty.visibility = View.GONE
            statusText.visibility = View.GONE
        }
    }

    private fun renderSaved() {
        savedList.removeAllViews()
        val stations = store.all()
        savedEmpty.visibility = if (stations.isEmpty()) View.VISIBLE else View.GONE

        stations.forEach { station ->
            val row = LayoutInflater.from(this).inflate(R.layout.item_station, savedList, false)
            row.findViewById<TextView>(R.id.stationName).text = station.displayName
            row.findViewById<TextView>(R.id.stationAddress).text = station.baseUrl
            row.findViewById<TextView>(R.id.stationMeta).text = stationMeta(station)
            row.findViewById<View>(R.id.statusDot).setBackgroundResource(R.drawable.bg_dot_idle)
            row.findViewById<ImageView>(R.id.arrowIcon).visibility = View.VISIBLE
            row.findViewById<ImageButton>(R.id.deleteButton).setOnClickListener {
                confirmForget(station)
            }
            row.setOnClickListener {
                hostInput.setText(hostForInput(station.address.host))
                portInput.setText(station.address.port.toString())
                connect()
            }

            val params = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { bottomMargin = dp(8) }
            savedList.addView(row, params)
        }
    }

    private fun stationMeta(station: Station): String {
        if (station.firmware.isNotBlank()) {
            return getString(R.string.firmware_format, station.firmware)
        }
        if (station.lastSeen > 0) {
            val format = DateFormat.getDateTimeInstance(DateFormat.SHORT, DateFormat.SHORT)
            return getString(R.string.last_seen_format, format.format(Date(station.lastSeen)))
        }
        return getString(R.string.unknown_device)
    }

    private fun confirmForget(station: Station) {
        AlertDialog.Builder(this)
            .setTitle(R.string.delete_confirm_title)
            .setMessage(getString(R.string.delete_confirm_message, station.displayName))
            .setPositiveButton(R.string.delete) { _, _ ->
                store.forget(station.baseUrl)
                renderSaved()
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    private fun showBusy(busy: Boolean, discovering: Boolean) {
        probing = busy && !discovering
        this.discovering = discovering
        connectButton.isEnabled = !busy
        discoverButton.isEnabled = !busy
        hostInput.isEnabled = !busy
        portInput.isEnabled = !busy
        rememberCheck.isEnabled = !busy
        connectProgress.visibility = if (busy) View.VISIBLE else View.GONE
        connectButton.text = if (busy && !discovering) {
            getString(R.string.connecting)
        } else {
            getString(R.string.connect)
        }
        discoverButton.text = if (discovering) {
            getString(R.string.discovering)
        } else {
            getString(R.string.discover)
        }
    }

    private fun showError(message: String) {
        showStatus(message, isError = true)
    }

    private fun showStatus(message: String, isError: Boolean) {
        statusText.text = message
        statusText.setTextColor(getColor(if (isError) R.color.danger else R.color.text_dim))
        statusText.visibility = View.VISIBLE
    }

    private fun probeErrorMessage(error: ProbeException): String =
        when (error.kind) {
            ProbeException.Kind.TIMEOUT -> getString(R.string.error_timeout)
            ProbeException.Kind.REFUSED -> getString(R.string.error_refused)
            ProbeException.Kind.UNKNOWN_HOST -> getString(R.string.error_unknown_host)
            ProbeException.Kind.SSL -> getString(R.string.error_ssl)
            ProbeException.Kind.UNAUTHORIZED -> getString(R.string.error_unauthorized)
            ProbeException.Kind.NOT_OPENSTATION -> getString(R.string.error_not_openstation)
            ProbeException.Kind.HTTP -> getString(R.string.error_http, error.httpCode)
            ProbeException.Kind.EMPTY, ProbeException.Kind.INVALID -> getString(R.string.error_host_required)
            else -> getString(R.string.error_connect)
        }

    private fun hostForInput(host: String): String =
        if (host.contains(':') && !host.startsWith("[")) "[$host]" else host

    private fun dp(value: Int): Int =
        (value * resources.displayMetrics.density).toInt()

    private fun hideKeyboard() {
        try {
            val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as InputMethodManager
            imm.hideSoftInputFromWindow(hostInput.windowToken, 0)
        } catch (_: Exception) {
            // Keyboard may not be visible.
        }
    }

    override fun onBackPressed() {
        if (discovering) {
            mdns?.stop()
            mdns = null
            finishDiscovery()
            return
        }
        super.onBackPressed()
    }

    override fun onDestroy() {
        mdns?.stop()
        mdns = null
        executor.shutdownNow()
        super.onDestroy()
    }
}
