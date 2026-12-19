package com.openstation.launcher

import android.content.Context
import android.content.Intent
import android.os.Build
import com.openstation.launcher.market.*
import org.json.JSONArray
import org.json.JSONObject
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.ThreadPoolExecutor
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.concurrent.thread

/** Bounded loopback requests. Network downloads never run on the audio thread. */
internal class PanelBridge(private val ctx: Context) {
    private val worker = ThreadPoolExecutor(1,1,20,TimeUnit.SECONDS,ArrayBlockingQueue(8))
    private val pm = ctx.packageManager
    private val widgets = ctx.getSharedPreferences("openstation_widgets", Context.MODE_PRIVATE)
    private val apps = ctx.getSharedPreferences("openstation_apps_prefs", Context.MODE_PRIVATE)
    private val keys = listOf("weather","bt","remote","eq")
    @Volatile private var catalog: MarketCatalog? = null
    @Volatile private var checking = false
    @Volatile private var task = JSONObject().put("stage","idle")
    private val busy = AtomicBoolean()

    fun close() { worker.shutdownNow() }

    fun request(req: JSONObject, socket: DatagramSocket, address: InetAddress, port: Int) {
        if (!address.isLoopbackAddress) return
        try {
            worker.execute {
                val result = try {
                    when (req.getString("action")) {
                        "layout" -> layout(null)
                        "save" -> layout(req)
                        "catalog" -> market(req)
                        "install" -> install(req)
                        "progress" -> task
                        else -> error("Неизвестная команда")
                    }.toString().toByteArray().also { require(it.size <= 63000) { "Слишком большой ответ" } }
                } catch (e: Exception) {
                    JSONObject().put("error",e.message ?: "Ошибка лаунчера").toString().toByteArray()
                }
                runCatching { socket.send(DatagramPacket(result,result.size,address,port)) }
            }
        } catch (_: java.util.concurrent.RejectedExecutionException) { }
    }

    private fun layout(req: JSONObject?): JSONObject {
        val names = linkedMapOf(StationAppsPolicy.PKG_YANDEX_MUSIC to "Музыка", StationAppsPolicy.PKG_RADIO to "Радио")
        for (category in listOf(Intent.CATEGORY_LEANBACK_LAUNCHER,Intent.CATEGORY_LAUNCHER)) {
            pm.queryIntentActivities(Intent(Intent.ACTION_MAIN).addCategory(category),0)
                .filterNot { StationAppsPolicy.shouldSkipDiscoveredPackage(it.activityInfo.packageName,ctx.packageName) }
                .map { it.activityInfo.packageName to it.loadLabel(pm).toString().take(60) }
                .sortedBy { it.second.lowercase() }
                .forEach { (id,label) -> names.putIfAbsent(id,label) }
        }
        val themes = LiquidGlassKit.THEMES
        if (req != null) {
            val theme = req.getString("theme")
            require(themes.any { it.id == theme })
            val list = req.getJSONArray("apps")
            val order = (0 until list.length()).map { list.getJSONObject(it).getString("id") }
            require(PanelPolicy.matches(order,names.keys)) { "Список приложений изменился. Откройте редактор заново." }
            val hidden = order.filterIndexed { i,_ -> list.getJSONObject(i).getBoolean("hidden") }.toSet()
            val edit = widgets.edit().putBoolean("widgets_v2_initialized",true)
            keys.forEach { edit.putBoolean("widget_"+it,req.getJSONObject("widgets").getBoolean(it)) }
            check(edit.commit())
            val oldHidden = apps.getStringSet("hidden_apps",emptySet()).orEmpty() - names.keys
            check(apps.edit().putString("app_order",JSONArray(order).toString())
                .putStringSet("hidden_apps",StationAppsPolicy.sanitizeHiddenPackages(oldHidden+hidden)).commit())
            check(LiquidGlassKit.saveThemeId(ctx,theme))
            MainActivity.refreshPanelFromService(theme)
        }
        val stored = JSONArray(apps.getString("app_order","[]") ?: "[]")
        val ids = ((0 until stored.length()).map { stored.optString(it) } + names.keys).distinct().filter { it in names }
        val hidden = apps.getStringSet("hidden_apps",emptySet()).orEmpty()
        return JSONObject().put("theme",LiquidGlassKit.loadSavedThemeId(ctx))
            .put("themes",JSONArray(themes.map { JSONObject().put("id",it.id).put("title",it.title)
                .put("base",it.baseDarkHex).put("accent",it.secondaryHex) }))
            .put("widgets",JSONObject().also { o -> keys.forEach { o.put(it,widgets.getBoolean("widget_"+it,false)) } })
            .put("apps",JSONArray(ids.map { JSONObject().put("id",it).put("name",names[it]).put("hidden",it in hidden) }))
    }

    private fun market(req: JSONObject): JSONObject {
        if (req.optBoolean("refresh") && !checking) {
            checking=true
            thread(name="PanelCatalog") {
                try { catalog=MarketRepository.loadCatalog(ctx,MarketPrefs.getCatalogUrl(ctx),true) }
                catch (_: Exception) { catalog=null }
                finally { checking=false }
            }
        }
        if (checking) return JSONObject().put("checking",true)
        val cat = catalog ?: MarketRepository.loadFastCatalog(ctx)
        val page = req.optInt("page",0).coerceIn(0,10000)
        val entries = cat.apps.drop(page*16).take(16).map { app ->
            val cur = MarketRepository.getInstalledVersionCode(pm,app.packageName)
            JSONObject().put("id",app.packageName).put("name",app.name.take(65)).put("group",app.category.take(48))
                .put("version",app.versionName.take(40)).put("code",app.versionCode).put("sha",app.sha256)
                .put("description",app.description.take(220)).put("changes",app.changelog.take(180))
                .put("size",MarketRepository.formatBytes(app.sizeBytes)).put("current",cur)
                .put("installed",if(cur>=0) MarketRepository.getInstalledVersionName(pm,app.packageName) else "")
                .put("state",PanelPolicy.state(cur,app.versionCode,app.minSdk,Build.VERSION.SDK_INT,
                    app.packageName in MarketRepository.PROTECTED_PACKAGES))
        }
        return JSONObject().put("items",JSONArray(entries)).put("more",(page+1)*16<cat.apps.size)
            .put("source",cat.source.name).put("warning",cat.warning).put("task",task)
    }

    private fun install(req: JSONObject): JSONObject {
        val cat = catalog ?: MarketRepository.loadFastCatalog(ctx)
        val app = cat.apps.singleOrNull { it.packageName==req.getString("id") &&
            it.versionCode==req.getLong("code") && it.sha256==req.getString("sha") }
            ?: error("Обновите каталог")
        val cur=MarketRepository.getInstalledVersionCode(pm,app.packageName)
        val state=PanelPolicy.state(cur,app.versionCode,app.minSdk,Build.VERSION.SDK_INT,
            app.packageName in MarketRepository.PROTECTED_PACKAGES)
        require(state=="update" || state=="install") { "Установка недоступна" }
        check(busy.compareAndSet(false,true)) { "Дождитесь текущей установки" }
        fun status(stage: String, pct: Int=0, msg: String="") = JSONObject()
            .put("name",app.name).put("stage",stage).put("percent",pct).put("message",msg)
        task=status("download")
        try {
            MarketInstaller.installFromCatalog(ctx,app,MarketPrefs.isPreferDaemonRoot(ctx),AtomicBoolean(),
                object: MarketInstaller.TaskListener {
                    override fun onStage(event: InstallStageEvent) { task=status(event.stage,event.progressPct) }
                    override fun onSuccess(message: String) {
                        task=status("done",100,message)
                        busy.set(false)
                        MainActivity.refreshAppsFromService()
                    }
                    override fun onError(message: String, needsUnknownSourcesPermission: Boolean) {
                        task=status("failed",0,message)
                        busy.set(false)
                    }
                })
        } catch (e: Exception) { task=status("failed",0,"Ошибка запуска");busy.set(false);throw e }
        return task
    }
}
