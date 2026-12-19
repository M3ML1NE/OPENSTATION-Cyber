package com.openstation.mobile

import android.content.Context
import android.net.nsd.NsdManager
import android.net.nsd.NsdServiceInfo
import android.net.wifi.WifiManager
import android.os.Handler
import android.os.Looper
import java.util.Locale

/**
 * Best-effort mDNS discovery for stations that advertise an HTTP service.
 * Manual IP entry is always available, so a network that blocks multicast
 * simply produces an empty result instead of blocking the app.
 */
class MdnsDiscovery(
    context: Context,
    private val onFound: (DiscoveredStation) -> Unit,
    private val onFinished: () -> Unit,
) {
    data class DiscoveredStation(val name: String, val host: String, val port: Int)

    private val appContext = context.applicationContext
    private val nsd = appContext.getSystemService(Context.NSD_SERVICE) as NsdManager
    private val handler = Handler(Looper.getMainLooper())
    private val seen = mutableSetOf<String>()
    private val resolving = mutableSetOf<String>()

    private var listener: NsdManager.DiscoveryListener? = null
    private var multicastLock: WifiManager.MulticastLock? = null
    private var running = false
    private var finished = false

    fun start(timeoutMs: Long = 6500L) {
        if (running) return
        running = true
        finished = false
        acquireMulticastLock()

        val discoveryListener = object : NsdManager.DiscoveryListener {
            override fun onStartDiscoveryFailed(serviceType: String?, errorCode: Int) {
                finish()
            }

            override fun onStopDiscoveryFailed(serviceType: String?, errorCode: Int) {
                finish()
            }

            override fun onDiscoveryStarted(serviceType: String?) = Unit

            override fun onDiscoveryStopped(serviceType: String?) = Unit

            override fun onServiceFound(serviceInfo: NsdServiceInfo?) {
                if (!running || serviceInfo == null) return
                val name = serviceInfo.serviceName.orEmpty()
                if (!looksLikeStation(name, serviceInfo.port)) return
                val key = name + "|" + serviceInfo.port
                if (!resolving.add(key)) return

                try {
                    nsd.resolveService(serviceInfo, object : NsdManager.ResolveListener {
                        override fun onResolveFailed(serviceInfo: NsdServiceInfo?, errorCode: Int) {
                            resolving.remove(key)
                        }

                        override fun onServiceResolved(resolved: NsdServiceInfo?) {
                            resolving.remove(key)
                            if (!running || resolved == null) return
                            val inet = resolved.host ?: return
                            val host = inet.hostAddress ?: inet.canonicalHostName ?: return
                            val port = resolved.port
                            if (port !in 1..65535) return
                            val dedupe = "$host:$port"
                            if (!seen.add(dedupe)) return
                            val displayName = resolved.serviceName.orEmpty()
                                .ifBlank { "OpenStation" }
                            handler.post {
                                if (running) {
                                    onFound(DiscoveredStation(displayName, host, port))
                                }
                            }
                        }
                    })
                } catch (_: Exception) {
                    resolving.remove(key)
                }
            }

            override fun onServiceLost(serviceInfo: NsdServiceInfo?) = Unit
        }

        listener = discoveryListener

        try {
            nsd.discoverServices(SERVICE_TYPE, NsdManager.PROTOCOL_DNS_SD, discoveryListener)
        } catch (_: Exception) {
            finish()
            return
        }

        handler.postDelayed({ finish() }, timeoutMs)
    }

    fun stop() {
        if (!running && finished) return
        running = false
        finished = true
        handler.removeCallbacksAndMessages(null)
        listener?.let {
            try {
                nsd.stopServiceDiscovery(it)
            } catch (_: Exception) {
                // Discovery may already be stopped by the framework.
            }
        }
        listener = null
        releaseMulticastLock()
    }

    private fun finish() {
        if (finished) return
        stop()
        onFinished()
    }

    private fun looksLikeStation(name: String, port: Int): Boolean {
        if (port == 8080) return true
        val lower = name.lowercase(Locale.ROOT)
        return lower.contains("station") ||
            lower.contains("openstation") ||
            lower.contains("yandex") ||
            lower.contains("макс") ||
            lower.contains("max")
    }

    private fun acquireMulticastLock() {
        try {
            val wifi = appContext.applicationContext
                .getSystemService(Context.WIFI_SERVICE) as? WifiManager
            multicastLock = wifi?.createMulticastLock("openstation-mdns")?.apply {
                setReferenceCounted(false)
                acquire()
            }
        } catch (_: Exception) {
            multicastLock = null
        }
    }

    private fun releaseMulticastLock() {
        try {
            multicastLock?.let {
                if (it.isHeld) it.release()
            }
        } catch (_: Exception) {
            // Ignore cleanup errors.
        }
        multicastLock = null
    }

    companion object {
        private const val SERVICE_TYPE = "_http._tcp."
    }
}
