package com.openstation.mobile

import android.Manifest
import android.app.Activity
import android.app.AlertDialog
import android.app.DownloadManager
import android.annotation.SuppressLint
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Bitmap
import android.net.Uri
import android.net.http.SslError
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.util.Log
import android.view.View
import android.webkit.PermissionRequest
import android.webkit.SslErrorHandler
import android.webkit.ValueCallback
import android.webkit.WebChromeClient
import android.webkit.WebResourceError
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import android.webkit.WebSettings
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.Button
import android.widget.ScrollView
import android.widget.ProgressBar
import android.widget.TextView
import android.widget.Toast

class MainActivity : Activity() {

    private lateinit var webView: WebView
    private lateinit var progress: ProgressBar
    private lateinit var errorOverlay: ScrollView
    private lateinit var errorDetail: TextView
    private lateinit var errorUrl: TextView
    private lateinit var retryButton: Button
    private lateinit var changeButton: Button

    private lateinit var store: StationStore
    private var currentBaseUrl: String = ""
    private var mainFrameError = false

    private var filePathCallback: ValueCallback<Array<Uri>>? = null
    private var pendingDownload: PendingDownload? = null

    private data class PendingDownload(
        val url: String,
        val userAgent: String?,
        val contentDisposition: String?,
        val mimeType: String?,
        val contentLength: Long,
    )

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_main)

        store = StationStore(this)

        val resolvedBaseUrl = intent.getStringExtra(IntentKeys.EXTRA_BASE_URL)
            ?: store.current()?.baseUrl
        if (resolvedBaseUrl == null || resolvedBaseUrl.isBlank()) {
            startActivity(Intent(this, SetupActivity::class.java))
            finish()
            return
        }

        currentBaseUrl = resolvedBaseUrl

        bindViews()
        setupWebView()
        loadStation(currentBaseUrl)

        requestNotificationPermission()
        PlaybackService.start(this, currentBaseUrl)
    }

    private fun requestNotificationPermission() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU &&
            checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) !=
            PackageManager.PERMISSION_GRANTED
        ) {
            requestPermissions(
                arrayOf(Manifest.permission.POST_NOTIFICATIONS),
                REQUEST_NOTIFICATION_PERMISSION,
            )
        }
    }

    private fun bindViews() {
        webView = findViewById(R.id.webView)
        progress = findViewById(R.id.progress)
        errorOverlay = findViewById(R.id.errorOverlay)
        errorDetail = findViewById(R.id.errorDetail)
        errorUrl = findViewById(R.id.errorUrl)
        retryButton = findViewById(R.id.retryButton)
        changeButton = findViewById(R.id.changeButton)

        retryButton.setOnClickListener { retry() }
        changeButton.setOnClickListener { changeStation() }
    }

    @SuppressLint("SetJavaScriptEnabled")
    private fun setupWebView() {
        val settings = webView.settings
        settings.javaScriptEnabled = true
        settings.domStorageEnabled = true
        settings.databaseEnabled = true
        settings.loadsImagesAutomatically = true
        settings.javaScriptCanOpenWindowsAutomatically = true
        settings.setSupportMultipleWindows(false)
        settings.mediaPlaybackRequiresUserGesture = true
        settings.useWideViewPort = true
        settings.loadWithOverviewMode = true
        settings.setSupportZoom(false)
        settings.builtInZoomControls = false
        settings.displayZoomControls = false
        settings.setTextZoom(100)
        settings.defaultTextEncodingName = "UTF-8"
        settings.cacheMode = WebSettings.LOAD_DEFAULT
        settings.mixedContentMode = WebSettings.MIXED_CONTENT_COMPATIBILITY_MODE
        settings.allowFileAccess = false
        settings.allowContentAccess = true
        settings.userAgentString = settings.userAgentString +
            " OpenStationMobile/" + BuildConfig.VERSION_NAME

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            settings.setForceDark(WebSettings.FORCE_DARK_OFF)
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            settings.setAlgorithmicDarkeningAllowed(false)
        }

        webView.setBackgroundColor(getColor(R.color.bg))
        webView.overScrollMode = View.OVER_SCROLL_NEVER
        webView.setScrollbarFadingEnabled(true)

        webView.webViewClient = object : WebViewClient() {
            override fun onPageStarted(view: WebView?, url: String?, favicon: Bitmap?) {
                mainFrameError = false
                progress.visibility = View.VISIBLE
                progress.progress = 0
            }

            override fun onPageFinished(view: WebView?, url: String?) {
                progress.visibility = View.GONE
                if (!mainFrameError) {
                    errorOverlay.visibility = View.GONE
                }
                injectEnhancements(view)
            }

            override fun onReceivedError(
                view: WebView?,
                request: WebResourceRequest?,
                error: WebResourceError?,
            ) {
                if (request?.isForMainFrame == true) {
                    mainFrameError = true
                    val code = error?.errorCode ?: -1
                    showError(
                        describeWebError(code),
                        request?.url?.toString() ?: currentBaseUrl
                    )
                }
            }

            override fun onReceivedHttpError(
                view: WebView?,
                request: WebResourceRequest?,
                errorResponse: WebResourceResponse?,
            ) {
                if (request?.isForMainFrame == true && (errorResponse?.statusCode ?: 0) >= 400) {
                    mainFrameError = true
                    val code = errorResponse?.statusCode ?: 0
                    val message = if (code == 401 || code == 403) {
                        getString(R.string.error_unauthorized)
                    } else {
                        getString(R.string.error_http, code)
                    }
                    showError(
                        message,
                        request?.url?.toString() ?: currentBaseUrl
                    )
                }
            }

            override fun onReceivedSslError(
                view: WebView?,
                handler: SslErrorHandler?,
                error: SslError?,
            ) {
                handler?.cancel()
                val sslUrl = error?.url ?: currentBaseUrl
                val mainUrl = view?.url ?: currentBaseUrl
                if (sslUrl == mainUrl || sslUrl == currentBaseUrl) {
                    mainFrameError = true
                    showError(getString(R.string.error_ssl), sslUrl)
                }
            }

            override fun shouldOverrideUrlLoading(
                view: WebView?,
                request: WebResourceRequest?,
            ): Boolean {
                if (request?.isForMainFrame != true) return false
                return handleUrl(request?.url?.toString().orEmpty())
            }
        }

        webView.webChromeClient = object : WebChromeClient() {
            override fun onProgressChanged(view: WebView?, newProgress: Int) {
                progress.progress = newProgress
                if (newProgress >= 100 && !mainFrameError) {
                    progress.visibility = View.GONE
                }
            }

            override fun onShowFileChooser(
                webView: WebView?,
                filePathCallback: ValueCallback<Array<Uri>>?,
                fileChooserParams: WebChromeClient.FileChooserParams?,
            ): Boolean {
                this@MainActivity.filePathCallback?.onReceiveValue(null)
                this@MainActivity.filePathCallback = filePathCallback

                val intent = try {
                    fileChooserParams?.createIntent()
                } catch (_: Exception) {
                    null
                }
                if (intent == null) {
                    this@MainActivity.filePathCallback = null
                    return false
                }
                return try {
                    startActivityForResult(intent, REQUEST_FILE)
                    true
                } catch (_: Exception) {
                    this@MainActivity.filePathCallback = null
                    false
                }
            }

            override fun onPermissionRequest(request: PermissionRequest?) {
                // The station owns its microphones. Web permission prompts are
                // intentionally denied until a native remote-mic feature exists.
                request?.deny()
            }

            override fun onConsoleMessage(consoleMessage: android.webkit.ConsoleMessage?): Boolean {
                Log.d(
                    "OpenStationWeb",
                    "${consoleMessage?.message()} @${consoleMessage?.lineNumber()}"
                )
                return true
            }
        }

        webView.setDownloadListener { url, userAgent, contentDisposition, mimeType, contentLength ->
            onDownloadRequested(
                url.orEmpty(),
                userAgent,
                contentDisposition,
                mimeType,
                contentLength
            )
        }
    }

    private fun loadStation(baseUrl: String) {
        currentBaseUrl = baseUrl
        mainFrameError = false
        errorOverlay.visibility = View.GONE
        progress.visibility = View.VISIBLE
        progress.progress = 0
        webView.loadUrl(baseUrl)
    }

    private fun injectEnhancements(view: WebView?) {
        val js = """
            (function () {
              try {
                window.__OPENSTATION_MOBILE__ = {
                  version: '${BuildConfig.VERSION_NAME}',
                  platform: 'android'
                };
                if (!document.getElementById('osm-mobile-style')) {
                  var style = document.createElement('style');
                  style.id = 'osm-mobile-style';
                  style.textContent = `
                    html,body{overscroll-behavior-y:contain}
                    #musicLoginCard[hidden],#tmTimerFields[hidden]{display:none!important}
                    #playerTrackTitle,#playerTrackArtist,.mini-title,.mini-artist,.player__legend__title,.player__legend__sub-title{display:block!important;width:auto!important;max-width:100%!important;min-width:0!important;white-space:nowrap!important;overflow-x:auto!important;overflow-y:hidden!important;text-overflow:clip!important;overflow-wrap:normal!important;word-break:normal!important;scrollbar-width:none;-ms-overflow-style:none}
                    .appbar{flex-wrap:nowrap!important;min-width:0}
                    .badges{flex:0 1 auto;min-width:0;max-width:100%;flex-wrap:nowrap!important;overflow-x:auto!important;overflow-y:hidden!important;overscroll-behavior-x:contain;touch-action:pan-x;-webkit-overflow-scrolling:touch;scrollbar-width:none;-ms-overflow-style:none;scroll-snap-type:x proximity;padding-bottom:2px}
                    .badges::-webkit-scrollbar{display:none}
                    .badges>*{flex:0 0 auto!important}
                    .glass-content--inline{min-width:0!important;width:100%!important}
                    .player{min-width:0!important;max-width:100%!important;overflow:hidden!important}
                    .player__thumb,.player__legend{min-width:0!important;max-width:100%!important}
                    .player__thumb{flex:1 1 16rem!important;justify-content:flex-start!important;overflow:hidden!important}
                    .player__legend{flex:1 1 0!important;overflow:hidden!important}
                    .player__img{flex:0 0 auto}
                    .player__controls{flex:1 1 auto!important}
                    #playerTrackTitle::-webkit-scrollbar,#playerTrackArtist::-webkit-scrollbar,.mini-title::-webkit-scrollbar,.mini-artist::-webkit-scrollbar,.player__legend__title::-webkit-scrollbar,.player__legend__sub-title::-webkit-scrollbar{display:none}
                    @media (max-width:760px){
                      input,select,textarea{font-size:16px!important}
                      .bottom-nav{display:flex!important;flex-wrap:nowrap;gap:2px;width:100%;max-width:100vw;box-sizing:border-box;overflow-x:auto;overflow-y:hidden;overscroll-behavior-x:contain;overscroll-behavior-y:none;touch-action:pan-x;-webkit-overflow-scrolling:touch;scrollbar-width:none;-ms-overflow-style:none;scroll-snap-type:x proximity}
                      .bottom-nav::-webkit-scrollbar{display:none}
                      .bottom-nav .tab{flex:1 0 68px;width:auto;min-width:68px;padding:0 4px;box-sizing:border-box;overflow:hidden;scroll-snap-align:center}
                      .bottom-nav .tab>span:last-child{display:block;max-width:100%;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
                      .bottom-nav .pill{width:42px;height:28px;flex:0 0 auto}
                      .bottom-nav .pill svg,.bottom-nav .pill .ico{width:20px;height:20px}
                      .mini-bottom{max-width:calc(100vw - 20px);box-sizing:border-box;overflow:hidden}
                      .mini-bottom .mini-meta{min-width:0!important;flex:1 1 0!important;overflow:hidden!important}
                      .mini-bottom .mini-ctrls{flex:0 0 auto!important}
                      .player__legend{min-width:0!important;flex:1 1 0!important}
                      .player__legend__title,.player__legend__sub-title{overflow-wrap:anywhere;word-break:break-word}
                    }
                    @media (max-width:420px){
                      .player{gap:10px}
                      .player__img{width:4.2rem;height:4.2rem}
                      .player__legend__title{font-size:1rem}
                      .player__legend__sub-title{font-size:.82rem}
                      .player__controls{gap:8px}
                      .player__controls__play{width:46px;height:46px}
                      .player__btn{padding:8px}
                      .mini-bottom{left:6px;right:6px;max-width:calc(100vw - 12px);padding:0 6px 0 8px;gap:8px}
                      .mini-bottom .mini-cover{width:36px;height:36px}
                      .mini-bottom .mini-ctrls .icon-btn{width:30px;height:30px}
                      .mini-bottom .mini-play{width:36px;height:36px}
                      .mini-bottom .mini-title{font-size:.8rem}
                      .mini-bottom .mini-artist{font-size:.68rem}
                    }
                    @media (max-width:360px){
                      .player{gap:8px}
                      .player__thumb{gap:.6rem}
                      .player__img{width:3.6rem;height:3.6rem}
                      .player__legend__title{font-size:.95rem}
                      .player__legend__sub-title{font-size:.78rem}
                      .player__controls{gap:4px}
                      .mini-bottom{left:4px;right:4px;max-width:calc(100vw - 8px);padding:0 5px 0 7px;gap:6px}
                      .mini-bottom .mini-cover{width:32px;height:32px}
                      .mini-bottom .mini-ctrls .icon-btn{width:28px;height:28px}
                      .mini-bottom .mini-play{width:34px;height:34px}
                      .mini-bottom .mini-title{font-size:.76rem}
                      .mini-bottom .mini-artist{font-size:.64rem}
                    }
                    @media (max-width:640px){
                      /* The station turns .player into a column here. Keep the
                         thumb at its natural height and the controls fixed. */
                      .player__thumb{flex:0 0 auto!important;width:100%!important;height:auto!important}
                      .player__controls{flex:0 0 auto!important;width:100%!important}
                      .player__legend{flex:1 1 0!important;min-width:0!important}
                    }
                  `;
                  document.head.appendChild(style);
                }
                if (!window.__osmNavScrollBound) {
                  window.__osmNavScrollBound = true;
                  var nav = document.querySelector('.bottom-nav');
                  if (nav) {
                    var lastActive = null;
                    var ensureActive = function () {
                      var active = nav.querySelector('.tab.active');
                      if (active && active !== lastActive) {
                        lastActive = active;
                        try {
                          active.scrollIntoView({inline: 'center', block: 'nearest', behavior: 'smooth'});
                        } catch (e) {
                          try { active.scrollIntoView(); } catch (e2) {}
                        }
                      }
                    };
                    try {
                      new MutationObserver(ensureActive).observe(nav, {
                        subtree: true,
                        attributes: true,
                        attributeFilter: ['class']
                      });
                    } catch (e) {}
                    nav.addEventListener('click', function (event) {
                      var tab = event.target && event.target.closest
                        ? event.target.closest('.tab')
                        : null;
                      if (tab) setTimeout(ensureActive, 0);
                    }, true);
                    ensureActive();
                  }
                }
                try {
                  if (!window.__osmMarqueeBound) {
                    window.__osmMarqueeBound = true;
                    var mqSelector = '#playerTrackTitle,#playerTrackArtist,.mini-title,.mini-artist,.player__legend__title,.player__legend__sub-title';
                    var setupMarquee = function (el) {
                      if (!el || el.__osmMarquee) return;
                      el.__osmMarquee = true;
                      var dir = 1;
                      var pos = 0;
                      var pauseUntil = 0;
                      var lastTs = 0;
                      var speed = 28;
                      var pauseMs = 1400;
                      var hold = function () {
                        pauseUntil = performance.now() + 3000;
                      };
                      el.addEventListener('touchstart', hold, {passive: true});
                      el.addEventListener('pointerdown', hold, {passive: true});
                      var tick = function (ts) {
                        if (!document.documentElement.contains(el)) return;
                        if (document.hidden) {
                          lastTs = ts;
                          requestAnimationFrame(tick);
                          return;
                        }
                        var max = el.scrollWidth - el.clientWidth;
                        if (max <= 1) {
                          pos = 0;
                          if (el.scrollLeft !== 0) el.scrollLeft = 0;
                          lastTs = ts;
                          requestAnimationFrame(tick);
                          return;
                        }
                        var current = el.scrollLeft;
                        if (Math.abs(current - pos) > 2) pos = current;
                        if (!lastTs) lastTs = ts;
                        var dt = Math.min(80, ts - lastTs);
                        lastTs = ts;
                        if (ts < pauseUntil) {
                          requestAnimationFrame(tick);
                          return;
                        }
                        pos = Math.min(max, Math.max(0, pos + dir * speed * dt / 1000));
                        el.scrollLeft = pos;
                        if (dir > 0 && pos >= max) {
                          pos = max;
                          el.scrollLeft = max;
                          dir = -1;
                          pauseUntil = ts + pauseMs;
                        } else if (dir < 0 && pos <= 0) {
                          pos = 0;
                          el.scrollLeft = 0;
                          dir = 1;
                          pauseUntil = ts + pauseMs;
                        }
                        requestAnimationFrame(tick);
                      };
                      requestAnimationFrame(tick);
                    };
                    var setupAllMarquees = function () {
                      var list = document.querySelectorAll(mqSelector);
                      for (var i = 0; i < list.length; i++) setupMarquee(list[i]);
                    };
                    setupAllMarquees();
                    setInterval(setupAllMarquees, 3000);
                  }
                } catch (e) {}
                try {
                  if (!window.__osmSwipeBound) {
                    window.__osmSwipeBound = true;
                    var swipeSkip = 'input,select,textarea,button,a,label,summary,[contenteditable],.eq-sliders-row,.badges,.appbar,.tabs,.bottom-nav,.mini-bottom,.mini-player,.player__legend__title,.player__legend__sub-title,.mini-title,.mini-artist,#playerTrackTitle,#playerTrackArtist';
                    var switchTab = function (dir) {
                      var nodes = document.querySelectorAll('.bottom-nav .tab');
                      var tabs = [];
                      for (var i = 0; i < nodes.length; i++) tabs.push(nodes[i]);
                      if (!tabs.length) return;
                      var idx = -1;
                      for (var j = 0; j < tabs.length; j++) {
                        if (tabs[j].classList.contains('active')) {
                          idx = j;
                          break;
                        }
                      }
                      if (idx < 0) idx = 0;
                      var next = (idx + dir + tabs.length) % tabs.length;
                      tabs[next].click();
                      var scroller = document.querySelector('.content');
                      if (scroller) scroller.scrollTop = 0;
                      try {
                        window.scrollTo({top: 0, behavior: 'smooth'});
                      } catch (e) {
                        try { window.scrollTo(0, 0); } catch (e2) {}
                      }
                    };
                    var bindSwipe = function () {
                      var surface = document.querySelector('.content') || document.querySelector('.main');
                      if (!surface || surface.__osmSwipeBound) return;
                      surface.__osmSwipeBound = true;
                      var sx = 0;
                      var sy = 0;
                      var st = 0;
                      var active = false;
                      surface.addEventListener('touchstart', function (event) {
                        active = false;
                        if (!event.touches || event.touches.length !== 1) return;
                        var target = event.target;
                        if (target && target.closest && target.closest(swipeSkip)) return;
                        var touch = event.touches[0];
                        sx = touch.clientX;
                        sy = touch.clientY;
                        st = Date.now();
                        active = true;
                      }, {passive: true});
                      surface.addEventListener('touchend', function (event) {
                        if (!active) return;
                        active = false;
                        if (!event.changedTouches || !event.changedTouches.length) return;
                        if (Date.now() - st > 900) return;
                        var touch = event.changedTouches[0];
                        var dx = touch.clientX - sx;
                        var dy = touch.clientY - sy;
                        if (Math.abs(dx) < 64) return;
                        if (Math.abs(dx) < Math.abs(dy) * 1.4) return;
                        switchTab(dx < 0 ? 1 : -1);
                      }, {passive: true});
                    };
                    bindSwipe();
                    setInterval(bindSwipe, 2500);
                  }
                } catch (e) {}
              } catch (e) {}
            })();
        """.trimIndent()
        view?.evaluateJavascript(js, null)
    }

    private fun describeWebError(code: Int): String = when (code) {
        WebViewClient.ERROR_HOST_LOOKUP -> getString(R.string.error_unknown_host)
        WebViewClient.ERROR_CONNECT -> getString(R.string.error_connect)
        WebViewClient.ERROR_TIMEOUT -> getString(R.string.error_timeout)
        WebViewClient.ERROR_FAILED_SSL_HANDSHAKE -> getString(R.string.error_ssl)
        else -> getString(R.string.error_generic, "WebView $code")
    }

    private fun handleUrl(url: String): Boolean {
        if (url.isBlank()) return false
        if (url.startsWith("http://") || url.startsWith("https://")) {
            // Keep the station UI and its API/WebSocket calls inside the app.
            return false
        }
        if (url.startsWith("about:") || url.startsWith("javascript:")) {
            return false
        }
        return try {
            startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(url)))
            true
        } catch (_: Exception) {
            Toast.makeText(this, R.string.external_link_error, Toast.LENGTH_SHORT).show()
            true
        }
    }

    private fun showError(detail: String, url: String) {
        errorDetail.text = detail
        errorUrl.text = url
        errorOverlay.scrollTo(0, 0)
        errorOverlay.visibility = View.VISIBLE
        progress.visibility = View.GONE
    }

    private fun retry() {
        errorOverlay.visibility = View.GONE
        loadStation(currentBaseUrl)
    }

    private fun changeStation() {
        val address = try {
            StationAddress.parse(currentBaseUrl, null)
        } catch (_: Exception) {
            null
        }
        val intent = Intent(this, SetupActivity::class.java)
            .putExtra(IntentKeys.EXTRA_FROM_MAIN, true)
        if (address != null) {
            intent.putExtra(
                IntentKeys.EXTRA_PREFILL_HOST,
                if (address.host.contains(':')) "[${address.host}]" else address.host
            )
            intent.putExtra(IntentKeys.EXTRA_PREFILL_PORT, address.port)
        }
        startActivityForResult(intent, REQUEST_CHANGE)
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        if (requestCode == REQUEST_FILE) {
            val callback = filePathCallback
            filePathCallback = null
            callback?.onReceiveValue(
                WebChromeClient.FileChooserParams.parseResult(resultCode, data)
            )
            return
        }
        if (requestCode == REQUEST_CHANGE && resultCode == RESULT_OK) {
            val baseUrl = data?.getStringExtra(IntentKeys.EXTRA_BASE_URL)
            if (baseUrl != null && baseUrl.isNotBlank()) {
                loadStation(baseUrl)
            }
            return
        }
        super.onActivityResult(requestCode, resultCode, data)
    }

    private fun onDownloadRequested(
        url: String,
        userAgent: String?,
        contentDisposition: String?,
        mimeType: String?,
        contentLength: Long,
    ) {
        if (!url.startsWith("http://") && !url.startsWith("https://")) {
            Toast.makeText(this, R.string.download_failed, Toast.LENGTH_SHORT).show()
            return
        }

        val download = PendingDownload(url, userAgent, contentDisposition, mimeType, contentLength)
        if (Build.VERSION.SDK_INT in 23..28 &&
            checkSelfPermission(android.Manifest.permission.WRITE_EXTERNAL_STORAGE) !=
            PackageManager.PERMISSION_GRANTED
        ) {
            pendingDownload = download
            requestPermissions(
                arrayOf(android.Manifest.permission.WRITE_EXTERNAL_STORAGE),
                REQUEST_STORAGE
            )
            return
        }
        enqueueDownload(download)
    }

    private fun enqueueDownload(download: PendingDownload) {
        try {
            val fileName = android.webkit.URLUtil.guessFileName(
                download.url,
                download.contentDisposition,
                download.mimeType ?: "application/octet-stream"
            )
            val request = DownloadManager.Request(Uri.parse(download.url))
                .setTitle(fileName)
                .setDescription(getString(R.string.downloading, fileName))
                .setNotificationVisibility(
                    DownloadManager.Request.VISIBILITY_VISIBLE_NOTIFY_COMPLETED
                )
                .setDestinationInExternalPublicDir(
                    Environment.DIRECTORY_DOWNLOADS,
                    fileName
                )
                .setMimeType(download.mimeType ?: "application/octet-stream")
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.N) {
                request.setAllowedOverMetered(true)
            }
            request.setAllowedOverRoaming(true)
            val downloadUserAgent = download.userAgent
            if (!downloadUserAgent.isNullOrBlank()) {
                request.addRequestHeader("User-Agent", downloadUserAgent ?: "")
            }
            val manager = getSystemService(Context.DOWNLOAD_SERVICE) as DownloadManager
            manager.enqueue(request)
            Toast.makeText(this, R.string.download_started, Toast.LENGTH_SHORT).show()
        } catch (_: Exception) {
            Toast.makeText(this, R.string.download_failed, Toast.LENGTH_SHORT).show()
        } finally {
            pendingDownload = null
        }
    }

    override fun onRequestPermissionsResult(
        requestCode: Int,
        permissions: Array<out String>,
        grantResults: IntArray,
    ) {
        if (requestCode == REQUEST_STORAGE) {
            val download = pendingDownload
            if (grantResults.isNotEmpty() &&
                grantResults[0] == PackageManager.PERMISSION_GRANTED &&
                download != null
            ) {
                enqueueDownload(download)
            } else {
                pendingDownload = null
                Toast.makeText(this, R.string.permission_denied, Toast.LENGTH_SHORT).show()
            }
            return
        }
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
    }

    override fun onBackPressed() {
        if (this::webView.isInitialized && webView.canGoBack()) {
            webView.goBack()
            return
        }
        AlertDialog.Builder(this)
            .setTitle(R.string.back_dialog_title)
            .setMessage(R.string.back_dialog_message)
            .setPositiveButton(R.string.change_station) { _, _ -> changeStation() }
            .setNegativeButton(R.string.exit) { _, _ -> finish() }
            .setNeutralButton(R.string.cancel, null)
            .show()
    }

    override fun onResume() {
        super.onResume()
        if (this::webView.isInitialized) {
            webView.onResume()
        }
        if (currentBaseUrl.isNotBlank()) {
            PlaybackService.start(this, currentBaseUrl)
        }
    }

    override fun onPause() {
        if (this::webView.isInitialized) {
            webView.onPause()
        }
        super.onPause()
    }

    override fun onDestroy() {
        if (this::webView.isInitialized) {
            webView.stopLoading()
            webView.destroy()
        }
        super.onDestroy()
    }

    companion object {
        private const val REQUEST_CHANGE = 1001
        private const val REQUEST_FILE = 1002
        private const val REQUEST_STORAGE = 1003
        private const val REQUEST_NOTIFICATION_PERMISSION = 1004
    }
}
