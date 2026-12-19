(function () {
  const $ = (id) => document.getElementById(id);
  const safeMediaUrl = (u) => {
    if (typeof u !== "string") return "";
    const t = u.trim();
    return /^(https?:\/\/|\/)/i.test(t) ? t : "";
  };
  const isPostOtaValid = (d) => {
    if (!d || !d.postOtaWizardPending) return false;
    const pv = String(d.postOtaWizardVersion || "").replace(/^v/i, "").trim();
    const fv = String(d.firmwareVersion || "").replace(/^v/i, "").trim();
    return Boolean(pv && fv && pv === fv);
  };
  let state = null;
  let personaStudioOwns = false;
  let ws = null;
  let wsReconnectTimer = null;
  let httpPollTimer = null;
  let wsWatchdogTimer = null;
  let lastWsMsgAt = 0;
  let saveTimer = null;
  let configPushInFlight = 0;
  const dirtySections = new Set();
  let volTimer = null;
  let volumeSending = false;
  let desiredVolume = null;
  let appliedVolume = null;
  let lastAudible = 10;
  try {
    const saved = Number(localStorage.getItem("os_last_audible"));
    if (Number.isInteger(saved) && saved > 0 && saved <= 100) lastAudible = saved;
  } catch {}
  let ampVolTimer = null;
  let ampVolPendingUntil = 0;
  let toastTimer = null;
  let lastHistSig = "";
  let wizStep = 1;
  let wizPrevStep = 1;
  let wizPopulatedOnce = false;
  let wizAnimRaf = null;
  let wizConfetti = [];
  let otaPendingRestart = false;
  let bootanimBusy = false;
  let wifiAdbBusy = false;

  const COMPONENT_RU = {
    daemon: "Система",
    launcher: "ТВ-экран",
    ime: "Клавиатура",
    bootanimation: "Заставка"
  };

  const ISO_FREQS = [31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000];
  const ISO_LABELS = ["31", "62", "125", "250", "500", "1k", "2k", "4k", "8k", "16k"];
  const EQ_PRESETS = {
    balanced: [1.0, 1.5, 1.0, 0.5, 0.0, 0.0, 0.5, 1.0, 1.5, 1.5],
    flat: [0, 0, 0, 0, 0, 0, 0, 0, 0, 0],
    bass_boost: [4.5, 4.0, 3.0, 1.5, 0.0, -0.5, 0.0, 0.5, 1.0, 1.0],
    vocal: [-2.0, -1.0, 0.0, 1.5, 3.0, 3.5, 2.0, 1.0, 0.5, -0.5],
    night: [-3.0, -2.5, -1.5, 0.0, 1.0, 1.0, 0.5, -0.5, -2.0, -3.0],
    rock: [3.5, 2.5, 1.0, -0.5, -1.0, 0.0, 1.5, 2.5, 3.5, 3.5],
    electronic: [4.0, 3.5, 2.0, 0.5, -0.5, 0.0, 1.0, 2.0, 3.5, 4.0],
    custom: [0, 0, 0, 0, 0, 0, 0, 0, 0, 0]
  };
  let currentEqBands = [1.0, 1.5, 1.0, 0.5, 0.0, 0.0, 0.5, 1.0, 1.5, 1.5];
  let currentMemoryNotes = [];
  let switchingListener = false;
  let stationClockMeta = { offsetMs: 0, utcOffsetSec: null, tz: "", synced: false, source: "" };
  let browserClockFallbackSent = false;

  function formatStationHMS(withSec = true, baseMs = Date.now()) {
    const ms = baseMs + (stationClockMeta.offsetMs || 0);
    let d;
    let useUtc = false;
    if (typeof stationClockMeta.utcOffsetSec === "number" && Number.isFinite(stationClockMeta.utcOffsetSec)) {
      d = new Date(ms + stationClockMeta.utcOffsetSec * 1000);
      useUtc = true;
    } else {
      d = new Date(ms);
    }
    const p2 = (n) => String(n).padStart(2, "0");
    const h = p2(useUtc ? d.getUTCHours() : d.getHours());
    const m = p2(useUtc ? d.getUTCMinutes() : d.getMinutes());
    const s = p2(useUtc ? d.getUTCSeconds() : d.getSeconds());
    return withSec ? `${h}:${m}:${s}` : `${h}:${m}`;
  }

  function renderStationTimeWidget() {
    const badge = $("stationTimeBadge");
    const banner = $("stationTimeBanner");
    if (!badge && !banner) return;
    const hms = formatStationHMS(true);
    const ms = Date.now() + (stationClockMeta.offsetMs || 0);
    const useUtc = typeof stationClockMeta.utcOffsetSec === "number" && Number.isFinite(stationClockMeta.utcOffsetSec);
    const d = useUtc ? new Date(ms + stationClockMeta.utcOffsetSec * 1000) : new Date(ms);
    const p2 = (n) => String(n).padStart(2, "0");
    const dStr = `${useUtc ? d.getUTCFullYear() : d.getFullYear()}-${p2((useUtc ? d.getUTCMonth() : d.getMonth()) + 1)}-${p2(useUtc ? d.getUTCDate() : d.getDate())}`;
    const srcLabel = ({ sntp: "SNTP", http: "HTTP", browser: "Браузер", system: "Системные" })[stationClockMeta.source] || "Локальные";
    if (badge) {
      badge.textContent = formatStationHMS(false);
      badge.className = "badge " + (stationClockMeta.synced ? "ok" : "warn");
    }
    if (banner) {
      const tzTxt = stationClockMeta.tz || "часовой пояс не задан";
      banner.textContent = `${dStr} ${hms} · ${tzTxt} · ${srcLabel}`;
      banner.className = "status-banner " + (stationClockMeta.synced ? "ok" : "warn");
    }
  }
  function showRouting() {
    const mode = $("astRouting").value;
    $("astPcFields").hidden = mode !== "pc";
    $("astCloudFields").hidden = mode !== "cloud";
    $("astRouteHint").textContent = ({
      pc: "Быстрые команды и вопросы на домашнем ПК (голосовой ввод через облачное распознавание Gemini).",
      cloud: "Быстрые команды и текстовый чат с выбранным облачным провайдером (голос распознаётся через Gemini).",
      live: "Прямой голосовой диалог с Gemini Live без промежуточной оффлайн-модели: быстрее отклик, выше точность речи и распознавание экрана ТВ."
    })[mode] || "";
  }
  let cloudEditing = false;
  function showCloudProvider() {
    const current = state?.config?.assistant || {};
    const provider = $("astCloudProvider").value;
    const qwen = provider === "qwen";
    $("astWorkspaceRow").hidden = !qwen;
    const same = current.cloudProvider === provider &&
      (!qwen || $("astCloudWorkspace").value.trim() === current.cloudWorkspace);
    $("astCloudKey").placeholder = same && current.cloudKeySet ? "Ключ сохранён" : "Введите ключ API";
    $("astCloudClear").disabled = !current.cloudKeySet;
  }
  function syncCloud(c) {
    if (cloudEditing) return;
    $("astCloudProvider").value = c.cloudProvider || "deepseek";
    $("astCloudWorkspace").value = c.cloudWorkspace || "";
    $("astCloudModel").value = c.cloudModel || "";
    showCloudProvider();
  }
  async function saveCloud(clear) {
    if (configPushInFlight || saveTimer || dirtySections.size) return showToast("Дождитесь сохранения настроек",true);
    const current = state?.config?.assistant || {};
    const provider = $("astCloudProvider").value;
    const model = $("astCloudModel").value.trim();
    const workspace = provider === "qwen" ? $("astCloudWorkspace").value.trim() : "";
    const key = $("astCloudKey").value.trim();
    const patch = {};
    if (clear) {
      if (!confirm("Удалить сохранённый ключ облачной модели?")) return;
      patch.clearCloudKey = true;
    } else {
      if (!model) return showToast("Введите ID модели",true);
      if (provider === "qwen" && !/^[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?\.(?:ap-southeast-1|cn-beijing|cn-hongkong|us-east-1|ap-northeast-1)$/.test(workspace))
        return showToast("Проверьте ID пространства и регион Qwen",true);
      if (!key && (!current.cloudKeySet || current.cloudProvider !== provider || (current.cloudWorkspace||"") !== workspace))
        return showToast("Введите ключ выбранного провайдера",true);
      if (key && !/^[!-~]+$/.test(key)) return showToast("Проверьте ключ API",true);
      Object.assign(patch,{cloudProvider:provider,cloudWorkspace:workspace,cloudModel:model});
      if (key) patch.cloudApiKey = key;
    }
    $("astCloudSave").disabled = $("astCloudClear").disabled = true;
    try {
      const next = await api("/api/config","POST",{assistant:patch});
      if (!!next.config.assistant.cloudKeySet === clear) throw Error("Проверьте реквизиты модели");
      $("astCloudKey").value = "";
      cloudEditing = false;
      applyTelemetry(next,false);
      showToast(clear ? "Ключ удалён" : "Настройки облачной модели сохранены");
    } catch (e) { showToast(e.message,true); }
    finally { $("astCloudSave").disabled = false; showCloudProvider(); }
  }
  function syncProfiles(cfg) {
    const pick = $("listenerPick");
    const current = cfg.listener || "Общий";
    const names = cfg.listeners || [current];
    const signature = JSON.stringify([current,names]);
    if (pick.dataset.signature !== signature) {
      if (pick.value !== current || !pick.dataset.signature) {
        $("newMemoryNote").value = "";
        $("aliceTextPrompt").value = "";
        if (cfg.mode !== "openai") $("astVoice").value = cfg.voiceName || "Aoede";
      }
      pick.dataset.signature = signature;
      pick.replaceChildren(...names.map(name => new Option(name,name)));
      pick.value = current;
      $("listenerAdd").disabled = names.length >= 6;
      $("listenerDelete").replaceChildren();
      for (const name of names.filter(n => n !== current && n !== "Общий")) {
        const button = document.createElement("button");
        button.className = "btn btn-sm";
        button.type = "button";
        button.textContent = "Удалить профиль «" + name + "»";
        button.onclick = () => {
          if (confirm("Удалить профиль «" + name + "» и его заметки?")) changeListener("delete",name);
        };
        $("listenerDelete").appendChild(button);
      }
    }
    const notes = cfg.memoryNotes || [];
    if (JSON.stringify(notes) !== JSON.stringify(currentMemoryNotes)) {
      currentMemoryNotes = notes.slice();
      renderMemoryNotes();
    }
  }
  async function changeListener(action,name) {
    const current = state?.config?.assistant?.listener || "Общий";
    $("listenerPick").value = current;
    if (!name || switchingListener) return;
    if (dirtySections.size || saveTimer || configPushInFlight) return showToast("Дождитесь сохранения настроек",true);
    switchingListener = true;
    $("assistantRoute").inert = true;
    try {
      const next = await api("/api/assistant/listener","POST",{action,name,current});
      applyTelemetry(next,true);
    } catch (e) { showToast(e.message,true); }
    finally { switchingListener = false; $("assistantRoute").inert = false; }
  }
  let eqPushTimer = null;

  const INPUT_ACTION_OPTIONS = [
    ["assistant", "Запустить / остановить Алису"],
    ["wyoming", "Home Assistant (Wyoming)"],
    ["play_pause", "Пауза / Воспроизведение"],
    ["next", "Следующий трек"],
    ["prev", "Предыдущий трек"],
    ["mic_mute", "Микрофон вкл / выкл"],
    ["stop_alarm", "Стоп таймера / будильника"],
    ["led_cycle", "Сменить режим подсветки"],
    ["bt_toggle", "Bluetooth колонка вкл / выкл"],
    ["vol_up", "Громче"],
    ["vol_down", "Тише"],
    ["launcher", "Домой (ТВ-экран)"],
    ["none", "Ничего"]
  ];
  document.querySelectorAll(".js-input-act").forEach((sel) => {
    const allowPtt = sel.dataset.allowPtt === "1";
    const list = allowPtt
      ? [
          ["next", "Следующий трек"],
          ["prev", "Предыдущий трек"],
          ["play_pause", "Пауза / Воспроизведение"],
          ["push_to_talk", "Рация — говорить, пока держат"],
          ["stop_alarm", "Стоп таймера / будильника"],
          ["mic_mute", "Микрофон вкл / выкл"],
          ["led_cycle", "Сменить подсветку"],
          ["bt_toggle", "Bluetooth колонка вкл / выкл"],
          ["none", "Ничего"]
        ]
      : INPUT_ACTION_OPTIONS;
    sel.innerHTML = "";
    list.forEach(([val, lbl]) => {
      const opt = document.createElement("option");
      opt.value = val;
      opt.textContent = lbl;
      sel.appendChild(opt);
    });
  });

  function createSpriteImg(name, cls = "sp-ico") {
    const img = document.createElement("img");
    img.className = cls;
    img.alt = "";
    img.setAttribute("aria-hidden", "true");
    img.src = (typeof name === "string" && name.startsWith("/")) ? name : `/sprites/${name}.svg`;
    return img;
  }
  function setSpriteText(el, spriteName, text, cls = "sp-ico") {
    if (!el) return;
    const nodes = [];
    if (spriteName) {
      nodes.push(createSpriteImg(spriteName, cls));
      if (text) nodes.push(document.createTextNode(" " + text));
    } else if (text) {
      nodes.push(document.createTextNode(text));
    }
    el.replaceChildren(...nodes);
  }
  window.osCreateSpriteImg = createSpriteImg;
  window.osSetSpriteText = setSpriteText;

  window.showToast = showToast;
  function showToast(msg, isErr = false, spriteName = "") {
    const t = $("toast");
    if (!t) return;
    if (spriteName) setSpriteText(t, spriteName, msg);
    else t.textContent = msg;
    t.className = "toast show" + (isErr ? " err" : "");
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => { t.classList.remove("show"); }, 2600);
  }

  // Build 24 SVG LED circles in a ring
  const svg = $("ringSvg");
  const dots = [];
  if (svg) {
    for (let i = 0; i < 24; i++) {
      const ang = ((i / 24) * Math.PI * 2) - Math.PI / 2;
      const cx = 110 + 88 * Math.cos(ang);
      const cy = 110 + 88 * Math.sin(ang);
      const c = document.createElementNS("http://www.w3.org/2000/svg", "circle");
      c.setAttribute("cx", cx.toFixed(1));
      c.setAttribute("cy", cy.toFixed(1));
      c.setAttribute("r", "7");
      c.setAttribute("fill", "#161b22");
      svg.appendChild(c);
      dots.push(c);
    }
  }

  function switchTab(tabName) {
    if (!$("tab-" + tabName)) tabName = "music";
    document.querySelectorAll(".tab").forEach((b) => {
      b.classList.toggle("active", b.dataset.tab === tabName);
      if (b.dataset.tab === tabName) b.setAttribute("aria-current", "page");
      else b.removeAttribute("aria-current");
    });
    document.querySelectorAll(".panel").forEach((p) => {
      p.classList.toggle("active", p.id === "tab-" + tabName);
    });
    const src = document.querySelector('.tab[data-tab="' + tabName + '"]');
    if ($("pageTitle") && src) {
      $("pageTitle").textContent = tabName === "alice"
        ? (state?.config?.assistant?.name?.trim() || "Алиса")
        : (src.dataset.title || "");
    }
    [...document.body.classList].filter((c) => c.startsWith("tab-")).forEach((c) => document.body.classList.remove(c));
    document.body.classList.add("tab-" + tabName);
    try { localStorage.setItem("os_tab", tabName); } catch {}
    panel.tab(tabName);
    window.scrollTo(0,0);
    house.tab(tabName);
    if (tabName === "home") loadHome();
    if (tabName === "system") refreshHealth();
    if (tabName === "plugins" && window.osPlugins) window.osPlugins.refresh(false);
    if (tabName === "music" || tabName === "overview") refreshMediaReceivers();
    if (tabName === "music") syncMusicProvider();
    setSpotifyFrameVisibility();
  }

  document.querySelectorAll(".tab").forEach((btn) => {
    btn.addEventListener("click", () => switchTab(btn.dataset.tab));
  });

  async function api(path, method = "GET", body = null) {
    const opts = { method, headers: {} };
    if (body !== null) {
      opts.headers["Content-Type"] = "application/json";
      opts.body = JSON.stringify(body);
    }
    let res;
    try {
      res = await fetch(path, opts);
    } catch (e) {
      // fetch() only throws when no HTTP answer came back at all ("Failed to fetch"): the phone
      // is not on the station's network (VPN, mobile data) or the connection dropped.
      throw new Error("станция не ответила. Проверьте, что телефон в той же Wi‑Fi сети и VPN выключен, затем обновите страницу");
    }
    let data = null;
    try { data = await res.json(); } catch {}
    if (!res.ok) {
      throw new Error((data && (data.message || data.error)) || `HTTP ${res.status}`);
    }
    return data || {};
  }

  function saveJson(prefix, data) {
    const url = URL.createObjectURL(new Blob([JSON.stringify(data, null, 2)], {type: "application/json"}));
    const a = document.createElement("a");
    a.href = url;
    a.download = "OpenStation-Max-" + prefix + "-" + new Date().toISOString().slice(0, 10) + ".json";
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(url), 10000);
  }

  function renderHealth(report) {
    const names = {amplifiers: "Усилители", microphone: "Микрофон", zigbee: "Zigbee",
      bluetooth: "Bluetooth", light: "Датчик света", screen: "Матрица", ring: "Кольцо",
      launcher: "Служба ТВ", ota: "Обновление"};
    const labels = {ok: "В норме", conflict: "Профиль не совпадает с платой", no_card: "Нет аппаратной звуковой карты",
      ti_controls: "Нет части регуляторов TI", partial: "Не все усилители доступны", unknown: "Нет подтверждения", muted: "Выключен", idle: "Захват не нужен",
      no_frames: "Нет аудиокадров", off: "Отключено", waiting: "Нет ответа", starting: "Запуск",
      missing: "Не обнаружено", trial: "Ждём проверки загрузки", ota_error: "Ошибка последнего обновления"};
    const board = report.revision > 0 ? "Ревизия " + report.revision : "Станция Макс";
    $("healthBoard").textContent = [board, report.family === "unknown" ? "Усилитель не определён" :
      report.family === "conflict" ? "Проверьте ревизию" : report.family, "v" + report.firmware].join(" · ");
    const rows = $("healthRows");
    rows.textContent = "";
    let warnings = 0, healthy = 0;
    for (const [key, name] of Object.entries(names)) {
      const code = report.checks[key] || "unknown";
      const neutral = ["muted", "off", "idle", "starting", "trial"].includes(code);
      const line = document.createElement("div");
      line.className = "health-line";
      if (code === "ok") ++healthy;
      else if (neutral) line.classList.add("idle");
      else { ++warnings; line.classList.add("warn"); }
      for (const text of [name, labels[code] || labels.unknown]) {
        const part = document.createElement("span");
        part.textContent = text;
        line.appendChild(part);
      }
      rows.appendChild(line);
    }
    const ti = report.ti;
    if (ti) {
      const details = document.createElement("div");
      details.className = "hint";
      const names = ["НЧ аналог", "ВЧ аналог", "НЧ цифра", "ВЧ цифра", "НЧ DSP", "ВЧ DSP", "наушники"];
      const missing = names.filter((_, i) => !(ti.alsaMask & (1 << i)));
      const chips = ti.detected ? "Драйверы TAS5825M " + ti.bound + " из " + ti.detected : "TAS5825M не обнаружены на I²C";
      details.textContent = [chips, ti.card ? "ALSA доступна" : "Нет звуковой карты AML",
        ti.profile ? "Выбран профиль TI" : "Профиль TI не подтверждён",
        ti.card && missing.length ? "Нет доступа к регуляторам — " + missing.join(", ") : "",
        !ti.card ? "Проверьте ревизию платы и совместимость образа с ранним Максом." : ""].filter(Boolean).join(" · ");
      rows.appendChild(details);
    }
    const summary = $("healthSummary");
    summary.classList.toggle("warn", warnings > 0);
    summary.textContent = warnings ? "Требуют внимания · " + warnings : "Без замечаний · в норме " + healthy;
    if (warnings) $("healthDetails").open = true;
    const r = report.retries;
    $("healthRetries").textContent = "Восстановления за сеанс · микрофон " + r.microphone +
      " · служба ТВ " + r.launcher + " · матрица " + r.screen;
  }

  async function refreshHealth(download = false) {
    if (!$("healthCard")) return;
    $("healthRefresh").disabled = $("healthDownload").disabled = true;
    try {
      const report = await api("/api/system/health");
      if (report.format !== "openstation-max-health-v1") throw new Error("Нет данных диагностики");
      renderHealth(report);
      if (download) saveJson("report", report);
    } catch (e) {
      $("healthSummary").textContent = "Проверка не удалась. Повторите позже.";
      $("healthSummary").classList.add("warn");
      $("healthBoard").textContent = e.message;
      $("healthRows").textContent = $("healthRetries").textContent = "";
    } finally {
      $("healthRefresh").disabled = $("healthDownload").disabled = false;
    }
  }

  let undoSettings = null;
  async function settingsAction(action, file) {
    const buttons = ["settingsDownload", "settingsChoose", "settingsUndoBtn"].map($);
    if (configPushInFlight || saveTimer || dirtySections.size) {
      showToast("Дождитесь сохранения текущих изменений", true);
      return;
    }
    buttons.forEach(b => b.disabled = true);
    try {
      if (action === "download") {
        const current = await api("/api/settings/backup");
        if (current.format !== "openstation-max-settings-v1") throw new Error("Копия недоступна");
        saveJson("settings", current);
        return;
      }
      let data = undoSettings;
      if (action === "restore") {
        if (!file || file.size > 131072) throw new Error("Выберите копию настроек до 128 КБ");
        try { data = JSON.parse(await file.text()); } catch { throw new Error("Не удалось прочитать файл"); }
      }
      if (data?.format !== "openstation-max-settings-v1" || data.device !== "yandexstation_2" || !data.settings) {
        throw new Error("Нужна копия настроек Станции Макс");
      }
      if (!confirm(action === "restore"
          ? "Заменить настройки звука, экрана, подсветки, кнопок, голоса и будильники из файла?"
          : "Вернуть настройки, которые были до восстановления?")) return;
      const previous = action === "restore" ? await api("/api/settings/backup") : null;
      const result = await api("/api/settings/restore", "POST", data);
      undoSettings = previous;
      $("settingsUndo").hidden = !undoSettings;
      applyTelemetry(result, true);
      showToast(previous ? "Настройки восстановлены" : "Прежние настройки возвращены");
    } catch (e) { showToast(e.message, true); }
    finally { buttons.forEach(b => b.disabled = false); }
  }
  $("healthRefresh")?.addEventListener("click", () => refreshHealth());
  $("healthDownload")?.addEventListener("click", () => refreshHealth(true));
  $("settingsDownload")?.addEventListener("click", () => settingsAction("download"));
  $("settingsChoose")?.addEventListener("click", () => $("settingsFile").click());
  $("settingsFile")?.addEventListener("change", e => {
    const file = e.target.files[0];
    e.target.value = "";
    if (file) settingsAction("restore", file);
  });
  $("settingsUndoBtn")?.addEventListener("click", () => settingsAction("undo"));

  function scheduleConfigPush(section = null) {
    if (section) dirtySections.add(section);
    clearTimeout(saveTimer);
    saveTimer = setTimeout(() => pushConfig(false), 120);
  }

  async function pushConfig(notify = false) {
    saveTimer = null;
    const onlyDirty = !notify && dirtySections.size > 0;
    const activeDirty = onlyDirty ? new Set(dirtySections) : null;
    const want = (sec) => !onlyDirty || activeDirty.has(sec);
    const sentSections = Array.from(activeDirty || []);
    dirtySections.clear();
    const payload = {};
    let sentAssistantKey = "";
    let sentAssistantProvider = "";
    if (want("device") && $("devHost")) payload.deviceHostname = $("devHost").value.trim() || "station-max";

    if (want("ledRing") && $("ringColor")) {
      const lr = {
        mode: document.querySelector("#ringModes .seg.active")?.dataset.mode || "rainbow",
        color: $("ringColor").value,
        secondaryColor: $("ringSecColor")?.value || "#7c3aed",
        brightness: parseInt($("ringBrightness")?.value ?? "160", 10),
        autoBrightness: $("ringAutoBrightness") ? $("ringAutoBrightness").checked : true
      };
      if ($("ringMinAuto")) lr.minAutoBrightness = parseInt($("ringMinAuto").value, 10);
      if ($("ringMaxAuto")) lr.maxAutoBrightness = parseInt($("ringMaxAuto").value, 10);
      if ($("ringSpeed")) lr.speed = parseInt($("ringSpeed").value, 10);
      payload.ledRing = lr;
    }

    if (want("ledScreen") && $("scrMode")) {
      const ls = {
        mode: $("scrMode").value,
        faceStyle: $("scrFace").value,
        faceBackground: $("scrBackground").checked,
        faceGlitches: $("scrGlitches").checked,
        faceEmotions: $("scrEmotions").checked,
        faceEffects: $("scrEffects").checked,
        text: $("scrText")?.value || "",
        color: $("scrColor")?.value || "#ffffff",
        brightness: parseInt($("scrBri")?.value ?? "100", 10),
        clockStyle: $("clockStyle")?.value || "classic",
        visualizerStyle: $("visualizerStyle")?.value || "pulse_bars",
        autoMusicVisualizer: $("autoMusicVisualizer") ? $("autoMusicVisualizer").checked : true,
        sleepShowClock: $("scrSleepClock") ? $("scrSleepClock").checked : true,
        timerCountdown: $("scrTimerCountdown") ? $("scrTimerCountdown").checked : true
      };
      if ($("scrAutoBri")) ls.autoBrightness = $("scrAutoBri").checked;
      if ($("scrSpeed")) ls.scrollSpeed = parseInt($("scrSpeed").value, 10);
      payload.ledScreen = ls;
    }

    if (want("audio") && $("eqPreset")) {
      payload.audio = {
        outputRoute: document.querySelector("#audioRoutes .seg.active")?.dataset.route || "auto",
        eqPreset: $("eqPreset").value,
        bassBoost: parseInt($("bassBoost")?.value || "20", 10),
        eqBands: currentEqBands,
        micSensitivity: parseInt($("micSensitivity")?.value || "85", 10),
        captureMode: $("captureMode")?.value || "aaudio",
        aecEnable: $("aecEnable") ? $("aecEnable").checked : true,
        nsEnable: $("nsEnable") ? $("nsEnable").checked : true,
        pdmGain: (() => { const v = parseInt($("pdmGain")?.value ?? "3", 10); return Number.isFinite(v) ? Math.max(0, Math.min(6, v)) : 3; })(),
        pdmFilter: (() => { const v = parseInt($("pdmFilter")?.value ?? "1", 10); return Number.isFinite(v) ? Math.max(0, Math.min(4, v)) : 1; })(),
        startupVolume: Math.max(0, Math.min(100, parseInt($("startupVolume")?.value ?? "2", 10) || 0)),
        startupMaxVolume: Math.max(1, Math.min(100, parseInt($("startupMaxVolume")?.value ?? "30", 10) || 30))
      };
    }

    if (want("location") && $("locCity")) {
      payload.location = {
        city: $("locCity").value.trim()
      };
    }

    if (want("night") && $("nightEnabled")) {
      const parseHHMM = (val, fallback) => {
        const m = /^(\d{1,2}):(\d{2})$/.exec((val || "").trim());
        if (!m) return fallback;
        const hh = Math.max(0, Math.min(23, parseInt(m[1], 10)));
        const mm = Math.max(0, Math.min(59, parseInt(m[2], 10)));
        return hh * 60 + mm;
      };
      const start = parseHHMM($("nightStart")?.value, 23 * 60);
      const end = parseHHMM($("nightEnd")?.value, 6 * 60);
      const lightVal = parseInt($("nightLight")?.value ?? "0", 10);
      const volVal = parseInt($("nightVolume")?.value ?? "25", 10);
      payload.night = {
        enabled: $("nightEnabled").checked,
        start,
        end: (end === start) ? ((start + 60) % 1440) : end,
        light: Number.isFinite(lightVal) ? Math.max(0, Math.min(100, lightVal)) : 0,
        volume: Number.isFinite(volVal) ? Math.max(1, Math.min(100, volVal)) : 25
      };
    }

    if (want("input") && ($("actShort") || $("rotaryInvert"))) {
      const inp = {};
      if ($("rotaryInvert")) inp.rotaryInvert = $("rotaryInvert").checked;
      if ($("rotaryStep")) inp.rotaryStep = parseInt($("rotaryStep").value, 10) || 1;
      ["actShort", "actLong", "remoteShort", "remoteLong", "remoteDouble",
       "remoteLeftLong", "remoteRightLong", "remoteBackLong", "remotePlayDouble"].forEach((id) => {
        if ($(id)) {
          const cfgKey = id === "actShort" ? "actionShort" : (id === "actLong" ? "actionLong" : id);
          inp[cfgKey] = $(id).value;
        }
      });
      payload.input = inp;
    }

    if (want("assistant") && $("astEnabled")) {
      // Backend-dependent keys: the voice/model/key/proxy fields belong to the
      // active provider only (voiceName for Gemini, openaiVoice for OpenAI, ...).
      const mode = $("astMode")?.value || "gemini";
      const pid = providerOf({ mode });
      const isOpenAi = pid === "openai";
      const prov = providerEntry(pid);
      const ast = {
        enabled: $("astEnabled").checked,
        systemPrompt: $("astPrompt")?.value || "",
        kwsIdleGuard: $("astWakeGuard") ? $("astWakeGuard").checked : true,
        wakeWordEnabled: $("astWakeEn") ? $("astWakeEn").checked : true,
        quickMusicCommands: $("astQuickMusic")?.checked ?? true,
        chimeEnabled: $("astChime") ? $("astChime").checked : true
      };
      if (!personaStudioOwns) {
        ast.name = ($("astName")?.value.trim()) || "Алиса";
        ast.wakePhrase = getWakePhrase();
      }
      if ($("astMode")) ast.mode = mode;
      ast.routing = $("astRouting").value;
      ast.pcAddress = $("astPcAddress").value.trim();
      ast.pcModel = $("astPcModel").value.trim();
      ast.listener = $("listenerPick").value || "Общий";
      const newKey = $("astApiKey")?.value.trim() || "";
      if (newKey) { sentAssistantKey = newKey; sentAssistantProvider = pid; }
      if (isOpenAi) {
        if (newKey) ast.openaiApiKey = newKey;
        ast.openaiModel = ($("astModel")?.value.trim()) || $("astOpenAiModel")?.value || prov.defaultModel || "gpt-realtime-2.1-mini";
        if (!personaStudioOwns) ast.openaiVoice = $("astVoice")?.value || prov.defaultVoice || "marin";
        if ($("astOpenAiProxyHost") && prov.routeSupported === true) ast.openaiProxyHost = $("astOpenAiProxyHost").value.trim();
        if ($("astOpenAiTranscription")) ast.openaiTranscription = $("astOpenAiTranscription").checked;
      } else {
        if (!personaStudioOwns) ast.voiceName = $("astVoice")?.value || "Aoede";
        if (newKey) ast.geminiApiKey = newKey;
        ast.geminiModel = ($("astModel")?.value.trim()) || state?.config?.assistant?.geminiModel || GEMINI_MODEL;
        if ($("astProxyHost")) ast.geminiProxyHost = $("astProxyHost").value.trim();
        if ($("astSearch")) ast.googleSearch = $("astSearch").checked;
      }
      if ($("astGeminiTts")) ast.geminiTtsProvider = $("astGeminiTts").value === "wyoming" ? "wyoming" : "gemini";
      if ($("astOmniUrl")) ast.omnirouteUrl = $("astOmniUrl").value.trim();
      if ($("astOmniModel")) ast.omnirouteModel = $("astOmniModel").value.trim();
      if ($("astTtsHost")) ast.ttsHost = $("astTtsHost").value.trim();
      if ($("astTtsPort")) ast.ttsPort = parseInt($("astTtsPort").value, 10) || 10200;
      if ($("astFollowUp")) ast.followUpSec = Number.isFinite(parseInt($("astFollowUp").value, 10)) ? parseInt($("astFollowUp").value, 10) : 4;
      if ($("astMaxSess")) ast.maxSessionSec = parseInt($("astMaxSess").value, 10) || 120;
      if ($("astEchoGuard")) ast.echoGuard = $("astEchoGuard").checked;
      if ($("astVoiceBargeIn")) ast.voiceBargeInMode = $("astVoiceBargeIn").value;
      if ($("astQuietWhisper")) ast.quietWhisperReply = $("astQuietWhisper").checked;
      if ($("astSpeakerRecognition")) ast.speakerRecognition = $("astSpeakerRecognition").checked;
      if ($("astAgentMode")) ast.agentMode = $("astAgentMode").checked;
      ast.memoryNotes = currentMemoryNotes;
      payload.assistant = ast;
    }

    if (want("wyoming") && $("wyoEn")) {
      payload.wyoming = {
        enabled: $("wyoEn").checked,
        deviceName: $("wyoName")?.value.trim() || "Station Max",
        vadThreshold: parseInt($("wyoVad")?.value ?? "450", 10) || 450,
        alwaysStream: $("wyoAlways") ? $("wyoAlways").checked : false
      };
    }

    if (want("mqtt") && $("mqttEn")) {
      payload.mqtt = {
        enabled: $("mqttEn").checked,
        zigbeeMirror: !!$("mqttZbMirror")?.checked,
        zigbeePairing: !!$("mqttZbPairing")?.checked,
        host: $("mqttHost")?.value.trim() || "",
        port: parseInt($("mqttPort")?.value ?? "1883", 10) || 1883,
        username: $("mqttUser")?.value || "",
        baseTopic: $("mqttTopic")?.value.trim() || "openstation/station_max"
      };
      const newMqttPassword = $("mqttPass")?.value || "";
      if (newMqttPassword) payload.mqtt.password = newMqttPassword;
    }

    if (want("ota") && ($("otaAutoCheck") || $("otaSyncBootanim"))) {
      const ota = {};
      if ($("otaAutoCheck")) ota.autoCheck = $("otaAutoCheck").checked;
      if ($("otaSyncBootanim")) ota.syncBootanimation = $("otaSyncBootanim").checked;
      if ($("otaRepo")) ota.repo = $("otaRepo").value.trim() || "Olegu621/OPENSTATION";
      if ($("otaBranch")) ota.branch = $("otaBranch").value.trim() || "main";
      payload.ota = ota;
    }

    if (want("network") && ($("wifiAdbEnabled") || $("sysAutoDns"))) {
      const nw = {};
      if ($("wifiAdbEnabled")) nw.wifiAdbEnabled = $("wifiAdbEnabled").checked;
      if ($("sysAutoDns")) nw.autoDns = $("sysAutoDns").checked;
      payload.network = nw;
    }

    if (!Object.keys(payload).length) return;

    try {
      configPushInFlight++;
      const next = await api("/api/config", "POST", payload);
      applyTelemetry(next, false);
      if (sentAssistantKey && $("astApiKey")?.value.trim() === sentAssistantKey &&
          providerOf({ mode: uiProviderMode() }) === sentAssistantProvider) {
        $("astApiKey").value = "";
        $("astApiKey").placeholder = KEY_SAVED_PLACEHOLDER;
      }
      if (notify) showToast("Настройки сохранены");
    } catch (e) {
      sentSections.forEach((s) => dirtySections.add(s));
      showToast("Ошибка сохранения: " + e.message, true);
    } finally {
      configPushInFlight--;
    }
  }

  const ALICE_STATE_RU = {
    idle: "Спит",
    connecting: "Подключение...",
    listening: "Слушает",
    thinking: "Думает...",
    speaking: "Говорит",
    error: "Ошибка"
  };

  function updateAliceLiveBox(liveU, liveM) {
    const box = $("aliceLiveBox");
    if (!box) return;
    if (liveU || liveM) {
      box.style.display = "block";
      if ($("aliceLiveUser")) $("aliceLiveUser").textContent = liveU ? ("Вы: " + liveU) : "";
      if ($("aliceLiveModel")) $("aliceLiveModel").textContent = liveM ? ("Алиса: " + liveM) : "";
    } else {
      box.style.display = "none";
      if ($("aliceLiveUser")) $("aliceLiveUser").textContent = "";
      if ($("aliceLiveModel")) $("aliceLiveModel").textContent = "";
    }
  }

  function renderAliceHistory(hist) {
    const box = $("aliceHistory");
    if (!box) return;
    const sig = JSON.stringify(hist || []);
    if (sig === lastHistSig) return;
    lastHistSig = sig;
    box.innerHTML = "";
    if (!hist || !hist.length) {
      const h = document.createElement("div");
      h.className = "hint";
      h.textContent = "Здесь появятся ваши сообщения и ответы.";
      box.appendChild(h);
      return;
    }
    hist.forEach((item) => {
      const div = document.createElement("div");
      div.className = "dialog-item " + (item.role || "model");
      const meta = document.createElement("div");
      meta.className = "dialog-meta";
      const rSpan = document.createElement("span");
      rSpan.textContent = item.role === "user" ? "Вы" : (item.role === "tool" ? "Действие" : "Алиса");
      const tSpan = document.createElement("span");
      tSpan.textContent = item.ts || "";
      meta.appendChild(rSpan);
      meta.appendChild(tSpan);
      const body = document.createElement("div");
      body.textContent = item.text || "";
      div.appendChild(meta);
      div.appendChild(body);
      box.appendChild(div);
    });
    box.scrollTop = box.scrollHeight;
  }

  function appendAliceHistoryItem(role, text) {
    const box = $("aliceHistory");
    if (!box || !text) return;
    if (box.querySelector(".hint")) box.innerHTML = "";
    const ts = formatStationHMS(true);
    const div = document.createElement("div");
    div.className = "dialog-item " + (role || "model");
    const meta = document.createElement("div");
    meta.className = "dialog-meta";
    const rSpan = document.createElement("span");
    rSpan.textContent = role === "user" ? "Вы" : (role === "tool" ? "Действие" : "Алиса");
    const tSpan = document.createElement("span");
    tSpan.textContent = ts;
    meta.appendChild(rSpan);
    meta.appendChild(tSpan);
    const body = document.createElement("div");
    body.textContent = text;
    div.appendChild(meta);
    div.appendChild(body);
    box.appendChild(div);
    box.scrollTop = box.scrollHeight;
  }

  function applyMusicState(m) {
    m = m || {};
    const isRadio = m.sourceType === "radio";
    const qb = $("btnQuickMusic");
    if (qb) {
      if (isRadio && (m.playing || m.buffering)) {
        const lbl = m.sourceLabel || m.title || "Радио";
        const shortT = lbl.length > 22 ? lbl.slice(0, 21) + "…" : lbl;
        setSpriteText(qb, "antenna", shortT);
        qb.classList.add("btn-accent");
      } else if (isRadio && m.paused) {
        const lbl = m.sourceLabel || "Радио";
        const shortT = lbl.length > 20 ? lbl.slice(0, 19) + "…" : lbl;
        setSpriteText(qb, "pause", shortT);
        qb.classList.remove("btn-accent");
      } else if (m.playing && m.title) {
        const shortT = m.title.length > 22 ? m.title.slice(0, 21) + "…" : m.title;
        setSpriteText(qb, "note", shortT);
        qb.classList.add("btn-accent");
      } else if (m.paused && m.title) {
        const shortT = m.title.length > 20 ? m.title.slice(0, 19) + "…" : m.title;
        setSpriteText(qb, "pause", shortT);
        qb.classList.remove("btn-accent");
      } else {
        setSpriteText(qb, "wave", "Моя волна");
        qb.classList.remove("btn-accent");
      }
    }
    const ban = $("musicStatusBanner");
    if (ban) {
      const errRaw = m.error || "";
      const errClean = errRaw.replace(/^AUTH_REQUIRED:\s*/i, "");
      const acctStr = m.hasAuth ? `@${m.userLogin || "OK"}${m.hasPlus ? " · Плюс" : ""}` : "без входа";
      const trackStr = m.title ? `${m.artist || "?"} — ${m.title}` : "Нет активного трека";
      if (errClean) {
        setSpriteText(ban, "warn", `${errClean} (${acctStr})`);
        ban.className = "status-banner warn";
      } else if (m.buffering) {
        setSpriteText(ban, "hourglass", `Загрузка: ${trackStr}`);
        ban.className = "status-banner warn";
      } else if (m.playing) {
        setSpriteText(ban, "play", `${m.sourceLabel || "Моя волна"} · ${acctStr}`);
        ban.className = "status-banner ok optional-playing-info";
      } else if (m.paused && m.title) {
        setSpriteText(ban, "pause", `Пауза: ${trackStr} · ${acctStr}`);
        ban.className = "status-banner";
      } else {
        ban.textContent = `Готово (${acctStr}) · Нажмите «Моя волна» или введите запрос`;
        ban.className = "status-banner " + (m.hasAuth ? "ok" : "");
      }
    }
    const tt = $("playerTrackTitle");
    if (tt) tt.textContent = m.title || "Моя волна";
    const ta = $("playerTrackArtist");
    if (ta) ta.textContent = m.artist || (m.sourceLabel || "Яндекс Музыка");
    const cov = $("playerCoverImg");
    const safeCov = safeMediaUrl(m.coverUrl) || (isRadio ? "/sprites/antenna.svg" : "/sprites/vinyl.png");
    if (cov && cov.getAttribute("src") !== safeCov) cov.src = safeCov;
    const pi = $("playerPlayIcon");
    if (pi) {
      if (m.playing) {
        pi.innerHTML = '<path fill="white" d="M144 479H48c-26.5 0-48-21.5-48-48V79c0-26.5 21.5-48 48-48h96c26.5 0 48 21.5 48 48v352c0 26.5-21.5 48-48 48zm304-48V79c0-26.5-21.5-48-48-48h-96c-26.5 0-48 21.5-48 48v352c0 26.5 21.5 48 48 48h96c26.5 0 48-21.5 48-48z"/>';
      } else {
        pi.innerHTML = '<path fill="white" d="M424.4 214.7L72.4 6.6C43.8-10.3 0 6.1 0 47.9V464c0 37.5 40.7 60.1 72.4 41.3l352-208c31.4-18.5 31.5-64.1 0-82.6z" />';
      }
    }
    const lk = $("btnMusicLike");
    if (lk) {
      lk.classList.toggle("liked", !!m.liked);
    }
    const noShuffle = isRadio || m.sourceType === "soundcloud";
    const shOn = !noShuffle && !!m.shuffle;
    const shuf = $("btnMusicShuffle");
    if (shuf) {
      shuf.disabled = noShuffle;
      shuf.classList.toggle("active", shOn);
      shuf.setAttribute("aria-pressed", shOn ? "true" : "false");
    }
    document.querySelectorAll('[data-mini="shuffle"]').forEach((e) => {
      e.disabled = noShuffle;
      e.classList.toggle("active", shOn);
      e.setAttribute("aria-pressed", shOn ? "true" : "false");
    });
    document.querySelectorAll('[data-mini="like"]').forEach((e) => {
      e.classList.toggle("liked", !!m.liked);
    });

    document.querySelectorAll('[data-mini="title"]').forEach((e) => {
      e.textContent = m.title || (isRadio ? (m.sourceLabel || "Интернет-радио") : "Моя волна");
    });
    document.querySelectorAll('[data-mini="artist"]').forEach((e) => {
      e.textContent = m.artist || (m.sourceLabel || "Яндекс Музыка");
    });
    document.querySelectorAll('[data-mini="cover"]').forEach((e) => {
      if (e.getAttribute("src") !== safeCov) e.src = safeCov;
    });
    const playPath = m.playing ? "M6 5h4v14H6zM14 5h4v14h-4z" : "M7 4l13 8-13 8z";
    document.querySelectorAll('[data-mini="play"] path').forEach((e) => e.setAttribute("d", playPath));
    const pct = isRadio ? (m.playing ? 100 : 0) : (m.durationMs > 0 ? Math.min(100, (100 * (m.positionMs || 0)) / m.durationMs) : 0);
    document.querySelectorAll('[data-mini="progress"]').forEach((e) => { e.style.width = pct.toFixed(1) + "%"; });
    document.body.classList.toggle("no-track", !m.title && !(isRadio && m.playing));

    const isYandex = !isRadio && m.sourceType !== "soundcloud" && m.sourceType !== "spotify";
    if (isYandex && "hasAuth" in m) {
      if ($("musicLoginCard")) $("musicLoginCard").hidden = !!m.hasAuth;
      if ($("musicMain")) $("musicMain").hidden = !m.hasAuth;
    }
    if (typeof applyRadioPlaybackState === "function") {
      applyRadioPlaybackState(m);
    }
  }

  function applyBootanimState(ba) {
    ba = ba || {};
    const mode = ba.mode || "missing";
    const modeBadge = $("bootanimModeBadge");
    if (modeBadge) {
      const labels = {
        openstation: ["OpenStation Max", "badge ok"],
        stock: ["Оригинал Яндекс", "badge"],
        custom: ["Своя заставка", "badge warn"],
        missing: ["Не установлена", "badge warn"]
      };
      const [txt, cls] = labels[mode] || ["Неизвестно", "badge"];
      modeBadge.textContent = txt;
      modeBadge.className = cls;
    }

    const ban = $("bootanimStatusBanner");
    if (ban) {
      const mb = typeof ba.size === "number" && ba.size > 0
        ? ` · ${(ba.size / (1024 * 1024)).toFixed(1)} МБ`
        : "";
      const syncNote = ba.syncWithOta
        ? " · обновляется вместе с OTA"
        : " · защищена от перезаписи при OTA";
      if (mode === "openstation") {
        ban.textContent = `Активна фирменная заставка OpenStation Max${mb}${syncNote}`;
        ban.className = "status-banner ok";
      } else if (mode === "stock") {
        ban.textContent = `Активна оригинальная заставка Яндекс${mb}${syncNote}`;
        ban.className = "status-banner";
      } else if (mode === "custom") {
        ban.textContent = `Установлена ваша заставка${mb}${syncNote}`;
        ban.className = "status-banner";
      } else {
        ban.textContent = "Файл заставки отсутствует на устройстве";
        ban.className = "status-banner warn";
      }
    }

    if ($("otaSyncBootanim") && document.activeElement !== $("otaSyncBootanim") && typeof ba.syncWithOta === "boolean") {
      $("otaSyncBootanim").checked = ba.syncWithOta;
    }

    const dis = bootanimBusy;
    if ($("btnBootanimOta")) $("btnBootanimOta").disabled = dis;
    if ($("btnBootanimUpload")) $("btnBootanimUpload").disabled = dis;
    if ($("btnBootanimRestore")) {
      $("btnBootanimRestore").disabled = dis || (!ba.hasStockBackup && mode !== "stock");
    }
    if ($("btnBootanimPreview")) $("btnBootanimPreview").disabled = dis || mode === "missing";
  }

  function applyWifiAdbState(wa, d) {
    wa = wa || {};
    const netCfg = d?.config?.network || {};
    const enabled = (wa.enabled !== undefined) ? !!wa.enabled : (netCfg.wifiAdbEnabled !== false);
    const port = wa.port || netCfg.wifiAdbPort || 5555;
    const listening = !!wa.listening;
    const busy = !!(wifiAdbBusy || wa.busy);
    const ipStr = d?.ip && d.ip !== "127.0.0.1" ? d.ip : "";
    const hostStr = d?.hostname || "station-max";
    const cmd = wa.connectCommand || (ipStr ? `adb connect ${ipStr}:${port}` : (wa.mdnsCommand || `adb connect ${hostStr}.local:${port}`));

    const bdg = $("wifiAdbBadge");
    if (bdg) {
      if (busy) {
        bdg.textContent = "Обновление...";
        bdg.className = "badge warn";
      } else if (!enabled) {
        bdg.textContent = "Выключен (USB)";
        bdg.className = "badge";
      } else if (listening) {
        bdg.textContent = `Активен :${port}`;
        bdg.className = "badge ok";
      } else {
        bdg.textContent = "Перезапуск...";
        bdg.className = "badge warn";
      }
    }

    const ban = $("wifiAdbStatusBanner");
    if (ban) {
      if (busy) {
        setSpriteText(ban, "hourglass", "Выполняется настройка службы Wi-Fi ADB...");
        ban.className = "status-banner warn";
      } else if (!enabled) {
        ban.textContent = "Wi-Fi ADB выключен (отладка работает только по USB)";
        ban.className = "status-banner";
      } else if (listening) {
        const pwNote = wa.wifiPowerSaveState === "off"
          ? " · Wi-Fi энергосбережение: выкл"
          : (wa.wifiPowerSaveState === "on" ? " · Wi-Fi энергосбережение: вкл" : "");
        setSpriteText(ban, "check", `Готов: ${cmd}${pwNote}`);
        ban.className = "status-banner ok";
      } else {
        const r = wa.lastRepairReason ? ` (${wa.lastRepairReason})` : "";
        setSpriteText(ban, "hourglass", `Запуск порта :${port}${r}...`);
        ban.className = "status-banner warn";
      }
    }

    if ($("wifiAdbCmd") && document.activeElement !== $("wifiAdbCmd")) {
      $("wifiAdbCmd").value = cmd;
    }
    if ($("wifiAdbCmdRow")) {
      $("wifiAdbCmdRow").style.display = enabled ? "" : "none";
    }
    if ($("wifiAdbEnabled")) {
      if (!busy && document.activeElement !== $("wifiAdbEnabled")) {
        $("wifiAdbEnabled").checked = enabled;
      }
      $("wifiAdbEnabled").disabled = busy;
    }
    if ($("btnRestartWifiAdb")) $("btnRestartWifiAdb").disabled = busy;
  }

  function applyOtaState(ota, fwVer) {
    ota = ota || {};
    const instVer = ota.installedVersion || fwVer || "—";
    if ($("otaVersionBadge")) {
      $("otaVersionBadge").textContent = `v${instVer}`;
    }
    const hdrBtn = $("badgeOtaUpdate");
    if (hdrBtn) {
      if (ota.updateAvailable && ota.latestVersion) {
        hdrBtn.style.display = "inline-flex";
        setSpriteText(hdrBtn, "download", `v${ota.latestVersion}`);
      } else {
        hdrBtn.style.display = "none";
      }
    }
    const ban = $("otaStatusBanner");
    if (ban) {
      const st = ota.state || "idle";
      const changedRu = Array.isArray(ota.changedComponents)
        ? ota.changedComponents.map((c) => COMPONENT_RU[c] || c)
        : [];
      const changedList = changedRu.length ? ` (${changedRu.join(", ")})` : "";
      if (st === "checking") {
        setSpriteText(ban, "hourglass", ota.progressText || "Проверка обновлений...");
        ban.className = "status-banner warn";
      } else if (st === "downloading" || st === "verifying" || st === "installing" || st === "restarting") {
        setSpriteText(ban, "download", ota.progressText || "Обновление прошивки...");
        ban.className = "status-banner live";
      } else if (st === "error") {
        setSpriteText(ban, "cross", ota.error || ota.lastError || ota.progressText || "Ошибка обновления");
        ban.className = "status-banner err";
      } else if (ota.awaitingBoot) {
        ban.textContent = "Предыдущая версия сохранена до проверки после перезагрузки.";
        ban.className = "status-banner live";
      } else if (st === "available" || ota.updateAvailable) {
        setSpriteText(ban, "sparkle", `Доступно обновление v${ota.latestVersion || "?"}${changedList}`);
        ban.className = "status-banner warn";
      } else if (st === "up_to_date") {
        setSpriteText(ban, "check", ota.progressText || ("Установлена последняя версия v" + instVer));
        ban.className = "status-banner ok";
      } else {
        ban.textContent = `Установлена версия v${instVer}`;
        ban.className = "status-banner";
      }
    }
    const pw = $("otaProgressWrap");
    const pf = $("otaProgressFill");
    const pl = $("otaProgressLabel");
    const inProg = !!(ota.busy || ["checking", "downloading", "verifying", "installing", "restarting"].includes(ota.state));
    if (pw) {
      pw.style.display = inProg ? "block" : "none";
      if (pf) pf.style.width = `${Math.max(4, Math.min(100, ota.progressPct || 0))}%`;
      if (pl) pl.textContent = `${ota.progressPct || 0}% · ${ota.progressText || ""}`;
    }
    const cl = $("otaChangelogBox");
    if (cl) {
      if (ota.changelog) {
        cl.style.display = "block";
        cl.textContent = `Что нового (v${ota.latestVersion || instVer}): ${ota.changelog}`;
      } else {
        cl.style.display = "none";
      }
    }
    if ($("btnOtaCheck")) $("btnOtaCheck").disabled = !!ota.busy;
    if ($("btnOtaInstall")) {
      $("btnOtaInstall").disabled = !!ota.busy || !!ota.awaitingBoot;
      $("btnOtaInstall").style.display = (ota.updateAvailable && !ota.busy) ? "inline-flex" : "none";
      if (ota.latestVersion) setSpriteText($("btnOtaInstall"), "download", `Установить v${ota.latestVersion}`);
    }
    if ($("btnOtaReinstall")) {
      $("btnOtaReinstall").disabled = !!ota.busy || !!ota.awaitingBoot;
      $("btnOtaReinstall").style.display = (!ota.updateAvailable && !ota.busy) ? "inline-flex" : "none";
    }
  }

  let lastWakeWordStatus = {};

  function getWakePhrase() {
    const active = document.querySelector("#astWakePhrasePresets .seg.active")
      || document.querySelector("#wizWakePhrasePresets .seg.active");
    return (active && active.dataset.wphrase === "yandex") ? "yandex" : "alisa";
  }

  function syncWakePhraseUI(phrase) {
    const p = phrase === "yandex" ? "yandex" : "alisa";
    document.querySelectorAll("#astWakePhrasePresets .seg, #wizWakePhrasePresets .seg").forEach((b) => {
      b.classList.toggle("active", (b.dataset.wphrase || "alisa") === p);
    });
  }

  function syncWakePhraseVisibility(showRow) {
    const show = showRow ? "" : "none";
    if ($("astWakePhraseRow")) $("astWakePhraseRow").style.display = show;
    if ($("wizWakePhraseRow")) $("wizWakePhraseRow").style.display = show;
  }

  function syncAssistantNameLabels(name, ww) {
    const clean = (name || "").trim() || "Алиса";
    const wwState = ww || lastWakeWordStatus || {};
    const isAlisa = clean.toLowerCase() === "алиса" || clean.toLowerCase() === "alisa";
    const avail = Array.isArray(wwState.availablePhrases) ? wwState.availablePhrases : [];
    const hasStock = isAlisa && avail.length > 0;
    const stockActive = isAlisa && wwState.engine === "stock";
    const stockFallback = isAlisa && !!wwState.stockFallback;
    const phraseName = (stockActive && getWakePhrase() === "yandex") ? "Яндекс" : clean;
    syncWakePhraseVisibility(hasStock);
    document.querySelectorAll(".js-ast-name").forEach((el) => { el.textContent = clean; });
    if ($("sideTabAlice")) $("sideTabAlice").dataset.title = clean;
    if ($("mobTabAlice")) $("mobTabAlice").dataset.title = clean;
    if ($("aliceCardTitle")) $("aliceCardTitle").textContent = "Диалог";
    if ($("astSettingsTitle")) $("astSettingsTitle").textContent = "Голос и обращение";
    if ($("btnAliceTrigger")) $("btnAliceTrigger").textContent = "Начать диалог";
    if ($("btnWizTestSay")) setSpriteText($("btnWizTestSay"), "mic", `Разбудить (${clean})`);
    if ($("aliceTextPrompt")) $("aliceTextPrompt").placeholder = "Введите сообщение";
    if ($("aliceEmptyHint")) $("aliceEmptyHint").textContent = "Здесь появятся ваши сообщения и ответы.";
    if ($("wizWakeLabel")) {
      $("wizWakeLabel").textContent = stockActive
        ? `Откликаться на «${phraseName}» (штатный Yandex-споттер)`
        : (stockFallback
          ? `Откликаться на слово «${clean}» (резерв OpenStation KWS)`
          : `Откликаться на слово «${clean}»`);
    }
    if ($("tmVoiceHint")) $("tmVoiceHint").textContent = `Или голосом: «${phraseName}, разбуди меня в 7:30 по будням».`;
    if ($("haVoiceHint")) $("haVoiceHint").textContent = `Устройства синхронизируются с Home Assistant. Можно сказать: «${phraseName}, выключи свет в гостиной».`;
    if ($("astNameHint")) {
      const engNote = stockActive
        ? `Используется штатный Yandex-споттер («${phraseName}»).`
        : (stockFallback
          ? "Штатный споттер недоступен — включён резервный OpenStation KWS."
          : "Используется OpenStation KWS.");
      $("astNameHint").textContent = `Ассистент откликается на имя «${clean}» и автоматически подбирает стиль и голос. ${engNote}`;
    }
    document.querySelectorAll("#astNamePresets .seg, #wizNamePresets .seg").forEach((b) => {
      b.classList.toggle("active", (b.dataset.aname || "").toLowerCase() === clean.toLowerCase());
    });
    if ($("pageTitle") && document.body.classList.contains("tab-alice")) {
      $("pageTitle").textContent = clean;
    }
  }

  function micInputLabel(engine) {
    const backend = engine?.backend || "";
    if (backend === "paused_muted") return "Микрофон выключен";
    if (backend === "paused_for_app") return "Захват приостановлен";
    if (backend === "alsa_unavailable" || backend === "unavailable") return "Микрофон недоступен";
    if (!(engine?.channels > 0)) return "Ожидание аудиовхода";
    const rate = engine.sampleRate ? " · " + (engine.sampleRate / 1000) + " кГц" : "";
    const parts = [];
    if (backend.endsWith("_vqe")) parts.push("Yandex VQE");
    if (engine.aecEngine === "WebRTC AEC3") {
      const ref = engine.aecReference === "playback"
        ? (engine.aecAligned ? "звук станции, синхронизирован" : "звук станции")
        : "loopback";
      parts.push("AEC3 (" + (engine.aecActive === false ? "ожидание" : ref) + ")");
    }
    if (!parts.length) parts.push(backend.startsWith("alsa") ? "ALSA" : "AAudio");
    if (engine.nsEngine === "WebRTC NS2") parts.push(engine.nsLevel === "adaptive" ? "WebRTC NS2 (адаптивный)" : "WebRTC NS2");
    const erle = engine.aecActive && engine.erleDb >= 1 ? " · ERLE " + engine.erleDb.toFixed(1) + " дБ" : "";
    const delay = engine.aecActive && engine.aecDelayMs > 0 ? " · " + engine.aecDelayMs + " мс" : "";
    const errors = engine.apmErrors > 0 ? " · Ошибок обработки " + engine.apmErrors : "";
    return parts.join(" + ") + erle + delay + rate + errors;
  }

  // ===================== Бэкенд ассистента: Gemini Live / ChatGPT (OpenAI) =====================
  const FALLBACK_PROVIDERS = {
    gemini: {
      id: "gemini", label: "Gemini Live",
      models: ["gemini-3.8-live"], defaultModel: "gemini-3.8-live", defaultVoice: "Aoede",
      keyLabel: "Gemini API Key", keyPlaceholder: "AIza... или AQ.Ab8...", keySet: false,
      routeLabel: "Соединение с Gemini", routeSupported: true, routeHint: "", warning: "",
      voices: [
        { id: "Aoede", label: "Aoede (женский, мягкий)", gender: "female", default: true },
        { id: "Kore", label: "Kore (женский, яркий)", gender: "female" },
        { id: "Leda", label: "Leda (женский, живой)", gender: "female" },
        { id: "Zephyr", label: "Zephyr (лёгкий)", gender: "female" },
        { id: "Puck", label: "Puck (мужской, бодрый)", gender: "male" },
        { id: "Charon", label: "Charon (мужской, глубокий)", gender: "male" },
        { id: "Fenrir", label: "Fenrir (мужской, энергичный)", gender: "male" },
        { id: "Orus", label: "Orus (мужской, ровный)", gender: "male" }
      ]
    },
    openai: {
      id: "openai", label: "ChatGPT (OpenAI Realtime)",
      models: ["gpt-realtime-2.1-mini", "gpt-realtime-2.1"], defaultModel: "gpt-realtime-2.1-mini", defaultVoice: "marin",
      keyLabel: "OpenAI API Key", keyPlaceholder: "sk-proj-...", keySet: false,
      routeLabel: "Соединение с OpenAI (свой SNI-прокси)", routeSupported: false, routeHint: "",
      warning: "Доступ к OpenAI через VPN формально нарушает его условия — в августе 2026 массово блокировали аккаунты. Продолжайте на свой риск.",
      voices: [
        { id: "alloy", label: "Alloy (мужской, нейтральный)", gender: "male" },
        { id: "ash", label: "Ash (мужской, сбалансированный)", gender: "male" },
        { id: "ballad", label: "Ballad (мужской, эмоциональный)", gender: "male" },
        { id: "coral", label: "Coral (женский, яркий)", gender: "female" },
        { id: "echo", label: "Echo (мужской, спокойный)", gender: "male" },
        { id: "sage", label: "Sage (женский, мудрый)", gender: "female" },
        { id: "shimmer", label: "Shimmer (женский, мягкий)", gender: "female" },
        { id: "verse", label: "Verse (мужской, харизматичный)", gender: "male" },
        { id: "marin", label: "Marin (женский, плавный)", gender: "female", default: true },
        { id: "cedar", label: "Cedar (мужской, тёплый)", gender: "male" }
      ]
    }
  };
  const VOICE_GENDER_PREFERENCE = {
    gemini: ["Charon", "Fenrir", "Puck", "Orus", "Aoede", "Kore", "Leda", "Zephyr"],
    openai: ["marin", "cedar", "coral", "sage", "shimmer", "ash", "echo", "verse", "ballad", "alloy"]
  };
  const KEY_SAVED_PLACEHOLDER = "Ключ уже сохранён; пустое поле оставляет его без изменений";
  const GEMINI_MODEL = "gemini-3.8-live";
  let appliedProvider = "";
  let voiceListSig = "";
  let providersSig = "";
  let wizBannerSig = "";
  let wizProviderTouched = false;

  function providerOf(cfgAst) {
    return cfgAst?.mode === "openai" ? "openai" : "gemini";
  }
  function providersFromStatus() {
    const list = state?.assistant?.providers;
    if (Array.isArray(list)) {
      const clean = list.filter((p) => p && typeof p.id === "string");
      if (clean.length) return clean;
    }
    return [FALLBACK_PROVIDERS.gemini];
  }
  function providerEntry(pid) {
    const id = pid === "openai" ? "openai" : "gemini";
    return providersFromStatus().find((p) => p.id === id) || FALLBACK_PROVIDERS[id];
  }
  function activeProvider() {
    return providerEntry(providerOf(state?.config?.assistant));
  }
  function uiProviderMode() {
    const sel = $("astMode");
    if (sel && sel.value) return sel.value;
    return state?.config?.assistant?.mode || "gemini";
  }
  function voicesForProvider(pid) {
    const id = pid === "openai" ? "openai" : "gemini";
    const a = state?.assistant || {};
    const clean = (list) => (Array.isArray(list) ? list.filter((v) => v && typeof v.id === "string") : []);
    if (a.provider === id && clean(a.voices).length) return clean(a.voices);
    const own = clean(providerEntry(id).voices);
    return own.length ? own : FALLBACK_PROVIDERS[id].voices;
  }
  function requiresVoiceKey(pid, cfgAst) {
    return pid === "openai" || (cfgAst?.routing || "live") === "live";
  }
  function providerKeySet(pid, cfgAst) {
    const c = cfgAst || {};
    const fromCfg = pid === "openai" ? !!c.openaiApiKeySet : !!(c.geminiApiKeySet || c.geminiApiKey);
    return providerEntry(pid).keySet === true || fromCfg;
  }
  function voiceGender(pid, voiceId) {
    const v = voicesForProvider(pid).find((x) => x.id === voiceId);
    if (v && (v.gender === "male" || v.gender === "female")) return v.gender;
    if (MALE_VOICES.has(voiceId)) return "male";
    if (FEMALE_VOICES.has(voiceId)) return "female";
    return "";
  }
  function isMaleVoice(voiceId, pid) {
    return voiceGender(pid || activeProvider().id, voiceId) === "male";
  }
  function isFemaleVoice(voiceId, pid) {
    return voiceGender(pid || activeProvider().id, voiceId) === "female";
  }
  function defaultVoiceFor(pid, gender) {
    const id = pid === "openai" ? "openai" : "gemini";
    const ofGender = voicesForProvider(id).filter((v) => v.gender === gender);
    if (!ofGender.length) return gender === "male" ? "Charon" : "Aoede";
    for (const want of (VOICE_GENDER_PREFERENCE[id] || [])) {
      if (ofGender.some((v) => v.id === want)) return want;
    }
    return (ofGender.find((v) => v.default) || ofGender[0]).id;
  }
  function setBlockVisible(el, show) {
    if (el) el.style.display = show ? "" : "none";
  }
  function fillModelSelect(sel, models, current) {
    if (!sel) return;
    const list = Array.isArray(models) ? models.filter((m) => typeof m === "string" && m) : [];
    const cur = (current || "").trim();
    const opts = list.slice();
    if (cur && !opts.includes(cur)) opts.unshift(cur);
    const sig = opts.join("\n");
    if (sel.dataset.sig !== sig) {
      sel.innerHTML = "";
      opts.forEach((m) => {
        const o = document.createElement("option");
        o.value = m;
        o.textContent = list.includes(m) ? m : `${m} (своя)`;
        sel.appendChild(o);
      });
      sel.dataset.sig = sig;
    }
    if (cur && sel.value !== cur) sel.value = cur;
  }
  function rebuildVoiceSelect(sel, voices, preferred) {
    if (!sel) return;
    const prev = sel.value;
    sel.innerHTML = "";
    voices.forEach((v) => {
      const o = document.createElement("option");
      o.value = v.id;
      o.textContent = v.label || v.id;
      sel.appendChild(o);
    });
    const ids = voices.map((v) => v.id);
    const def = (voices.find((v) => v.default) || voices[0] || {}).id || "";
    sel.value = (preferred && ids.includes(preferred)) ? preferred
      : (prev && ids.includes(prev)) ? prev : def;
  }
  function syncProviderOptions() {
    const list = providersFromStatus();
    const sig = list.map((p) => p.id).join(",");
    if (sig === providersSig) return;
    providersSig = sig;
    const allow = list.some((p) => p.id === "openai");
    ["astMode", "wizProvider"].forEach((id) => {
      const sel = $(id);
      const opt = sel ? Array.from(sel.options).find((x) => x.value === "openai") : null;
      if (!opt) return;
      const hide = !allow && sel.value !== "openai";
      opt.hidden = hide;
      opt.disabled = hide;
    });
  }
  function applyProviderFields(rawMode, opts) {
    const o = opts || {};
    const pid = providerOf({ mode: rawMode === undefined ? uiProviderMode() : rawMode });
    const prov = providerEntry(pid);
    const isOpenAi = pid === "openai";
    const cfgAst = state?.config?.assistant || {};
    const changed = appliedProvider !== pid;
    if (changed && appliedProvider) {
      if ($("astApiKey")) $("astApiKey").value = "";
      if ($("wizApiKey")) $("wizApiKey").value = "";
    }
    appliedProvider = pid;

    document.querySelectorAll("#tab-alice [data-provider], #wizStep4 [data-provider]").forEach((el) => {
      setBlockVisible(el, el.dataset.provider === pid);
    });

    const keyLabel = prov.keyLabel || (isOpenAi ? "OpenAI API Key" : "Gemini API Key");
    const keyPlaceholder = providerKeySet(pid, cfgAst) ? KEY_SAVED_PLACEHOLDER
      : (isOpenAi ? (prov.keyPlaceholder || "sk-proj-...") : "Вставьте Gemini API key");
    if ($("astApiKeyLabel")) $("astApiKeyLabel").textContent = keyLabel;
    if ($("astApiKey")) $("astApiKey").placeholder = keyPlaceholder;
    if ($("wizApiKeyLabel")) $("wizApiKeyLabel").textContent = keyLabel;
    if ($("wizApiKey")) $("wizApiKey").placeholder = keyPlaceholder;

    const routeOn = isOpenAi && prov.routeSupported === true;
    setBlockVisible($("astOpenAiProxyRow"), routeOn);
    if ($("astOpenAiProxyLabel") && prov.routeLabel) $("astOpenAiProxyLabel").textContent = prov.routeLabel;
    if ($("astOpenAiProxyHint")) $("astOpenAiProxyHint").textContent = prov.routeHint || "";

    const warning = isOpenAi ? (prov.warning || "") : "";
    ["astOpenAiWarning", "wizOpenAiWarning"].forEach((id) => {
      const el = $(id);
      if (!el) return;
      el.textContent = warning;
      el.hidden = !warning;
    });
    if ($("astModeHint")) $("astModeHint").hidden = !isOpenAi;
    if ($("wizProviderHint")) $("wizProviderHint").hidden = !isOpenAi;

    if ($("astModelLabel")) {
      $("astModelLabel").textContent = isOpenAi ? "Модель OpenAI Realtime" : "Модель Gemini Live";
    }
    if ($("astModelHint")) {
      $("astModelHint").textContent = isOpenAi
        ? "Подставляется из списка ниже; свою модель можно ввести вручную."
        : "Идентификатор модели Gemini Live; доступность зависит от выбранного API.";
    }
    const modelNow = isOpenAi ? (cfgAst.openaiModel || prov.defaultModel || "") : (cfgAst.geminiModel || GEMINI_MODEL);
    if ($("astModel") && (changed || (o.populate && !saveTimer)) && document.activeElement !== $("astModel")) {
      $("astModel").value = modelNow;
    }
    if (isOpenAi) fillModelSelect($("astOpenAiModel"), prov.models, $("astModel")?.value.trim() || modelNow);
    if ($("astModel")) $("astModel").readOnly = false;

    const voices = voicesForProvider(pid);
    const sig = pid + ":" + voices.map((v) => v.id).join(",");
    if (sig !== voiceListSig) {
      voiceListSig = sig;
      const preferred = isOpenAi ? (cfgAst.openaiVoice || prov.defaultVoice) : (cfgAst.voiceName || prov.defaultVoice);
      rebuildVoiceSelect($("astVoice"), voices, preferred);
      rebuildVoiceSelect($("wizVoice"), voices, preferred);
    }

    syncProviderOptions();
  }

  function applyAliceBanner(astState, ast, cfgAst) {
    const cleanName = (cfgAst?.name || "").trim() || "Алиса";
    const ww = ast?.wakeWord || {};
    lastWakeWordStatus = ww;
    syncWakePhraseUI(cfgAst?.wakePhrase || "alisa");
    syncAssistantNameLabels(cleanName, ww);
    const isAlisa = cleanName.toLowerCase() === "алиса" || cleanName.toLowerCase() === "alisa";
    const stockActive = isAlisa && ww.engine === "stock";
    const phraseName = (stockActive && (ww.phrase === "яндекс" || getWakePhrase() === "yandex")) ? "Яндекс" : cleanName;
    const stRu = ALICE_STATE_RU[astState] || astState;
    const qb = $("btnQuickAlice");
    if (qb) {
      qb.textContent = `${cleanName}: ${stRu}`;
      qb.classList.toggle("active", !!(ast?.active));
    }
    const avail = Array.isArray(ww.availablePhrases) ? ww.availablePhrases : null;
    document.querySelectorAll("#astWakePhrasePresets .seg, #wizWakePhrasePresets .seg").forEach((b) => {
      const key = (b.dataset.wphrase === "yandex") ? "яндекс" : "алиса";
      const ok = !avail || avail.includes(key);
      b.disabled = !ok;
      b.style.opacity = ok ? "" : "0.45";
      b.title = ok ? "" : "Модель этого слова не установлена";
    });
    const wakeStats = $("astWakeStats");
    if (wakeStats) {
      wakeStats.textContent = ww.ready && ww.idleGuard
        ? `С запуска отфильтровано упоминаний — ${ww.ignoredMentions || 0}, шумов — ${ww.ignoredNoise || 0}, повторов из динамика — ${ww.ignoredPlayback || 0}.`
        : "";
    }
    const bww = $("badgeWakeWord");
    if (bww) {
      bww.textContent = ww.ready
        ? (ww.stockFallback ? "Резервный отклик" : "Отклик на имя включён")
        : "Отклик на имя выключен";
      bww.className = "badge " + (ww.ready ? (ww.stockFallback ? "warn" : "ok") : "warn");
    }
    const agentOn = (ast && typeof ast.agentMode === "boolean") ? ast.agentMode : !!cfgAst?.agentMode;
    const bag = $("badgeAgentMode");
    if (bag) {
      bag.textContent = agentOn ? "Агент ADB: ВКЛ" : "Агент ADB: выкл";
      bag.className = "badge " + (agentOn ? "live" : "");
    }
    const bsp = $("badgeSpeakerProfile");
    if (bsp) {
      const sp = ast?.speakerProfile || {};
      if (sp.enabled === false) {
        bsp.textContent = "Собеседник: выкл";
        bsp.className = "badge";
      } else if (sp.category === "male") {
        bsp.textContent = `Собеседник: Мужчина (${sp.pitchHz || "--"} Гц)`;
        bsp.className = "badge ok";
      } else if (sp.category === "female") {
        bsp.textContent = `Собеседник: Женщина (${sp.pitchHz || "--"} Гц)`;
        bsp.className = "badge ok";
      } else if (sp.category === "child") {
        bsp.textContent = `Собеседник: Ребёнок (${sp.pitchHz || "--"} Гц)`;
        bsp.className = "badge live";
      } else {
        bsp.textContent = "Собеседник: --";
        bsp.className = "badge";
      }
    }
    const ban = $("aliceStatusBanner");
    if (ban) {
      const pid = providerOf(cfgAst);
      const prov = providerEntry(pid);
      const isVoiceMode = !!cfgAst && (cfgAst.mode === "gemini" || cfgAst.mode === "openai");
      const needsKey = isVoiceMode && requiresVoiceKey(pid, cfgAst) && !providerKeySet(pid, cfgAst);
      $("goToVoiceKey").hidden = !needsKey;
      $("btnAliceTrigger").classList.toggle("btn-accent", !needsKey);
      $("btnAliceStop").classList.toggle("inactive", !ast?.active);
      if (ast?.lastError) {
        ban.textContent = `Ошибка: ${ast.lastError}`;
        ban.className = "status-banner err";
      } else if (needsKey) {
        ban.textContent = `Для голосового диалога нужен ${prov.keyLabel || "ключ API"}.`;
        ban.className = "status-banner warn";
      } else if (ast?.active) {
        ban.textContent = `${cleanName}: ${stRu}`;
        ban.className = "status-banner live";
      } else {
        ban.textContent = ww.ready
          ? `Скажите «${phraseName}» или нажмите «Начать диалог».`
          : "Чтобы поговорить, нажмите «Начать диалог».";
        ban.className = "status-banner " + (ww.ready ? "ok" : "");
      }
    }
  }

  function formatTrimLabel(trimSteps) {
    const t = Number.isFinite(trimSteps) ? trimSteps : 0;
    const db = (t * 0.5).toFixed(1);
    const sign = t >= 0 ? "+" : "";
    return `${sign}${db} дБ`;
  }

  function applyTelemetry(d, populateInputs) {
    syncPersonaStudio();
    if (!d) return;
    state = d;
    const hw = d.hardware || {};
    const cfg = d.config || {};
    const au = d.audio || {};
    const ast = d.assistant || {};
    const wyo = d.wyoming || {};
    const mq = d.mqtt || {};

    if ($("sysSubtitle")) {
      $("sysSubtitle").textContent = `${d.ip || "local"} · ${d.hostname || "station-max"}.local`;
    }
    if (typeof au.volumePercent === "number" && desiredVolume === null && !volumeSending) {
      confirmVolume(au.volumePercent);
    }

    if ($("ringBrightnessVal")) {
      const briPct = typeof hw.effectiveBrightness === "number"
        ? Math.round((hw.effectiveBrightness / 255) * 100) + "%"
        : "--%";
      $("ringBrightnessVal").textContent = briPct;
    }

    if ($("fb5StatusBanner")) {
      const rec = typeof hw.fb5Recoveries === "number" ? hw.fb5Recoveries : 0;
      if (hw.fb5Present) {
        $("fb5StatusBanner").textContent = rec > 0
          ? `Экранчик часов активен · автовосстановлений: ${rec}`
          : "Экранчик часов активен";
        $("fb5StatusBanner").className = "status-banner ok";
      } else {
        $("fb5StatusBanner").textContent = rec > 0
          ? `Передний экранчик восстанавливается (${rec})...`
          : "Передний экранчик отключён";
        $("fb5StatusBanner").className = "status-banner warn";
      }
    }

    const muted = cfg.audio?.micMuted;
    if ($("btnQuickMute")) {
      $("btnQuickMute").textContent = muted ? "Включить микрофон" : "Выключить микрофон";
      $("btnQuickMute").className = "btn btn-sm btn-danger" + (muted ? " active" : "");
    }

    const bt = d.bluetooth || {};
    if ($("btnQuickBt")) {
      const btOn = !!(bt.enabled);
      const btDisc = !!(bt.discoverable);
      if (btDisc) {
        const rem = bt.discoverableRemainingSec ?? 0;
        setSpriteText($("btnQuickBt"), "bluetooth", rem > 0 ? `Виден по Bluetooth · ${rem} с` : "Виден по Bluetooth");
        $("btnQuickBt").className = "btn btn-sm btn-accent active";
      } else if (btOn) {
        setSpriteText($("btnQuickBt"), "bluetooth", "Выключить Bluetooth");
        $("btnQuickBt").className = "btn btn-sm btn-accent";
      } else {
        setSpriteText($("btnQuickBt"), "bluetooth", "Включить Bluetooth");
        $("btnQuickBt").className = "btn btn-sm";
      }
    }
    if ($("btnRemoteBtToggle")) {
      const btOn = !!(bt.enabled);
      const btDisc = !!(bt.discoverable);
      setSpriteText($("btnRemoteBtToggle"), "bluetooth", btDisc
        ? "BT-колонка: Видна"
        : (btOn ? "BT-колонка: ВКЛ" : "BT-колонка: ВЫКЛ"));
      $("btnRemoteBtToggle").className = "btn btn-sm" + (btOn ? " btn-accent" : "");
    }

    // Mic & VQE DSP monitor
    const eng = au.engine || {};
    const monoRms = typeof eng.monoRms === "number" ? eng.monoRms : 0;
    const noiseFloor = typeof eng.noiseFloor === "number" ? eng.noiseFloor : 0;
    const vadActive = !!(ast.wakeWord?.vadSpeech);

    if ($("badgeMicDsp")) {
      $("badgeMicDsp").textContent = micInputLabel(eng);
    }
    if ($("metricMonoRms")) {
      $("metricMonoRms").textContent = `${Math.round(monoRms)} RMS`;
    }
    if ($("metricNoiseFloor")) {
      $("metricNoiseFloor").textContent = `${Math.round(noiseFloor)} RMS`;
    }
    if ($("metricVad")) {
      if (vadActive) setSpriteText($("metricVad"), "mic", "Слышу голос");
      else $("metricVad").textContent = "Тишина";
      $("metricVad").style.color = vadActive ? "#10b981" : "#94a3b8";
    }
    if ($("vuMeterFill")) {
      let pct = 0;
      if (monoRms > 0) {
        pct = Math.min(100, Math.max(2, Math.round((Math.log10(monoRms + 1) / Math.log10(30000)) * 100)));
      }
      $("vuMeterFill").style.width = `${pct}%`;
      if ($("vuMeterPeak")) {
        $("vuMeterPeak").style.left = `${pct}%`;
      }
    }
    if ($("micDiagHint")) {
      const mixer = au.mixer || {};
      const diag = au.diag || {};
      const capErr = eng.captureError || "";
      const playErr = eng.playbackError || "";
      const capDetail = eng.captureErrorDetail || eng.aaudioCaptureError || "";
      const playDetail = eng.playbackErrorDetail || eng.aaudioPlaybackError || "";
      const cardsSummary = diag.cardsSummary || mixer.cardsSummary || eng.cardsSummary || "";
      const hwMissing =
        mixer.hwCardPresent === false ||
        mixer.cardReady === false ||
        eng.pcmCardPresent === false ||
        capErr === "no_pcm_device" ||
        playErr === "no_pcm_device";
      const onlyLoopback =
        hwMissing &&
        /loopback/i.test(cardsSummary) &&
        !/augesound|meson/i.test(cardsSummary);
      let diagMsg = "";
      if (onlyLoopback) {
        const dtLoaded = diag.loadedDtId && diag.loadedDtId !== diag.dtId ? ` (загружен ${diag.loadedDtId})` : "";
        const dtNow = (diag.dtId || "неизвестно") + dtLoaded;
        const revNow = diag.hwRevision || "?";
        const i2cNow = diag.i2cAudio || "кодеки не обнаружены";
        const noDrv = i2cNow.includes("(no-drv)");
        const jtagSyHint = /2-002a:sy6045s\(no-drv\)/i.test(i2cNow) && /2-002b:sy6045s(?!\(no-drv\))/i.test(i2cNow);
        const bak = diag.backupDtId ? `, в бэкапе misc: ${diag.backupDtId}` : "";
        diagMsg = `Звуковая карта AML-AUGESOUND не найдена — в ALSA активна только заглушка Loopback (${cardsSummary}). ` +
          (jtagSyHint
            ? `Усилитель SY6045S 2-002a не получил reset GPIO (I2C: ${i2cNow}; DTB: ${dtNow}, rev=${revNow}${bak}) — возможен конфликт драйвера JTAG (gpio-503 при отсутствии jtag=disable в misc) или неисправность шлейфа/питания платы звука; перезагрузите станцию после обновления.`
            : (noDrv
                ? `Кодеки текущего DTB не привязались на шине I2C (I2C: ${i2cNow}; DTB: ${dtNow}, rev=${revNow}${bak}) — возможен конфликт JTAG (отсутствует jtag=disable в misc), несовпадение ревизии misc (rev35f на плате TI TAS5825M) или отсутствие питания платы звука.`
                : `Проверьте ревизию misc/DTB (сейчас DTB: ${dtNow}, rev=${revNow}${bak}; I2C: ${i2cNow}; ранние YNDX-0008 на чипах TI vs SY6045S rev3/4/5) или шлейф/питание платы звука.`));
        if (playDetail || capDetail) diagMsg += ` [${capDetail || playDetail}]`;
      } else if (hwMissing) {
        const dtNow = diag.dtId ? ` · DTB: ${diag.dtId}` : "";
        const cs = cardsSummary ? ` · карты ALSA: ${cardsSummary}` : "";
        const i2cNow = diag.i2cAudio ? ` · I2C: ${diag.i2cAudio}` : "";
        diagMsg = `Нет звуковой карты AML-AUGESOUND (/dev/snd/pcmC* отсутствует${dtNow}${cs}${i2cNow}): проверьте ревизию misc/DTB (YNDX-0008 rev1/2 TI vs SY6045S rev3/4/5) или шлейф/питание платы микрофонов и усилителей.`;
      } else {
        const parts = [];
        const curCaptureMode = cfg.audio?.captureMode || $("captureMode")?.value || "aaudio";
        if (eng.backend === "alsa_unavailable" && capErr) {
          if (capErr === "device_busy") {
            const holder = eng.captureBusyHolder ? `, устройство держит ${eng.captureBusyHolder}` : "";
            if (eng.halRecoveryExhausted || eng.halRecoveryGaveUp) {
              const maxAtt = eng.halRecoveryMaxAttempts || 3;
              const actionHint = curCaptureMode === "aaudio"
                ? "Нажмите «Перезапустить аудиослужбу Android» или переключитесь на прямой ALSA."
                : "Нажмите «Перезапустить аудиослужбу Android» или перезагрузите станцию, если служба не освобождает устройство.";
              const retryNote = eng.halRecoveryGaveUp
                ? "Автоматические попытки исчерпаны — дальше только вручную."
                : `Быстрый автоперезапуск (${maxAtt}/${maxAtt}) не освободил устройство — повтор через 10 мин.`;
              parts.push(
                `Микрофон занят зависшей аудиослужбой Android (EBUSY)${holder}. ${retryNote} ${actionHint}`
              );
            } else {
              parts.push(
                `Микрофон занят зависшей аудиослужбой Android (EBUSY)${holder}. Выполняется автовосстановление audio-hal/audioserver...`
              );
            }
          } else if (capErr === "permission_denied") {
            parts.push(`Нет прав на захват микрофона (${capErr}): ${capDetail || "проверьте SELinux/доступ к /dev/snd"}`);
          } else {
            parts.push(`Ошибка микрофона (${capErr}): ${capDetail || "AAudio и резервный ALSA-вход недоступны."}`);
          }
        }
        if (playErr) {
          parts.push(`Ошибка аудиовыхода (${playErr}): ${playDetail || "AAudio и резервный ALSA-выход недоступны."}`);
        }
        diagMsg = parts.join(" | ");
      }
      $("micDiagHint").textContent = diagMsg;
      $("micDiagHint").style.display = diagMsg ? "" : "none";
      if ($("micDiagActions")) {
        const showActions = !!diagMsg && (
          (eng.backend === "alsa_unavailable" && capErr && capErr !== "permission_denied") ||
          !!eng.halRecoveryExhausted || !!eng.halRecoveryGaveUp
        );
        $("micDiagActions").style.display = showActions ? "flex" : "none";
        if ($("btnSwitchDirectAlsa")) {
          const curMode = cfg.audio?.captureMode || $("captureMode")?.value || "aaudio";
          $("btnSwitchDirectAlsa").style.display = (curMode === "aaudio") ? "" : "none";
        }
      }
    }

    // Update 24 SVG LEDs
    const px = hw.ringPixels || [];
    for (let i = 0; i < dots.length && i < px.length; i++) {
      const [r, g, b] = px[i];
      dots[i].setAttribute("fill", `rgb(${r},${g},${b})`);
    }

    if ($("wyoStatusBanner")) {
      $("wyoStatusBanner").textContent = wyo.clientConnected
        ? `Home Assistant подключён (${wyo.peerIp})${wyo.streaming ? " · идёт речь" : ""}`
        : "Ожидание подключения Home Assistant";
      $("wyoStatusBanner").className = "status-banner " + (wyo.clientConnected ? "ok" : "warn");
    }

    if ($("mqttStatusBanner")) {
      $("mqttStatusBanner").textContent = mq.enabled
        ? (mq.connected ? `Подключено к ${mq.host}:${mq.port}` : `Подключение к ${mq.host}:${mq.port}...`)
        : "MQTT отключён";
      $("mqttStatusBanner").className = "status-banner " + (mq.connected ? "ok" : "");
    }

    applyAliceBanner(ast.state || "idle", ast, cfg.assistant);
    const nyOn = !!(d.newYearMode ?? hw.newYearMode);
    if ($("btnQuickNewYear")) {
      $("btnQuickNewYear").classList.toggle("active", nyOn);
      $("btnQuickNewYear").textContent = nyOn ? "❄ Новый год: ВКЛ" : "❄ Новый год";
    }
    if ($("btnNewYearMood")) {
      $("btnNewYearMood").classList.toggle("active", nyOn);
      $("btnNewYearMood").textContent = nyOn ? "❄ Выключить снег" : "❄ Новогоднее настроение";
    }
    if (cfg.assistant) {
      const c = cfg.assistant;
      if (populateInputs || (!saveTimer && !configPushInFlight && !dirtySections.size && !switchingListener)) {
        syncProfiles(c);
        syncCloud(c);
        if (populateInputs || !["astPcAddress", "astPcModel"].includes(document.activeElement?.id)) {
          const effRouting = (c.routing === "pc" || c.routing === "cloud") ? c.routing : "live";
          $("astRouting").value = effRouting;
          $("astPcAddress").value = c.pcAddress || "";
          $("astPcModel").value = c.pcModel || "";
          showRouting();
        }
      }
      const last = ({local:"станция",pc:"домашний ПК",cloud:"облачная модель",gemini_text:"текст в Gemini",live:(c.mode === "openai" ? "OpenAI Realtime" : "Gemini Live")})[ast.lastRoute];
      const info = [];
      if (c.mode === "openai") {
        if (!c.openaiApiKeySet) info.push("Нужен ключ OpenAI");
        else info.push("OpenAI Realtime");
      } else if (c.mode && c.mode !== "gemini") {
        info.push("Встроенный ассистент отключён");
      } else if (c.routing !== "live") {
        if (!c.geminiApiKeySet) info.push("Добавьте ключ Gemini для распознавания голоса");
        if (c.routing === "cloud") info.push(c.cloudKeySet && c.cloudModel ? "Сохранена модель " + c.cloudModel : "Укажите модель и ключ API");
        if (c.routing === "pc" && !ast.pcConfigured) info.push("Укажите частный IPv4, порт и модель");
      } else if (!c.geminiApiKeySet) {
        info.push("Нужен ключ Gemini");
      }
      if (last) info.push("Последний запрос — " + last);
      $("astRouteStatus").textContent = info.join(" · ");
    }
    applyMusicState(d.music || {});
    if (typeof handleRadioRevision === "function") handleRadioRevision(d.radioRevision);
    renderTimers(d);
    applyBootanimState(d.bootanim || {});
    applyOtaState(d.ota || {}, d.firmwareVersion);
    applyWifiAdbState(d.wifiAdb || {}, d);
    if (typeof handleMiscRepairState === "function") handleMiscRepairState(d.miscRepair);

    if (otaPendingRestart && !d.ota?.busy && d.ota?.state !== "restarting") {
      otaPendingRestart = false;
      if (d.ota?.state === "error") {
        showToast("Откат OTA: " + (d.ota.error || d.ota.lastError || "ошибка обновления"), true);
      } else {
        showToast("Прошивка OpenStation Max v" + (d.firmwareVersion || "2.0.9") + " активна!");
        if (isPostOtaValid(d) && $("wizardModal")?.style.display !== "flex") {
          openWizard(1);
        }
      }
    }
    updateAliceLiveBox(ast.liveUserText || "", ast.liveModelText || "");
    if (Array.isArray(ast.history)) {
      renderAliceHistory(ast.history);
    }
    syncWizardTelemetry(d, populateInputs);

    if (populateInputs && cfg.ledRing) {
      document.querySelectorAll("#ringModes .seg").forEach((b) => {
        b.classList.toggle("active", b.dataset.mode === cfg.ledRing.mode);
      });
      if ($("ringColor")) $("ringColor").value = cfg.ledRing.color || "#00d4ff";
      if ($("ringSecColor")) $("ringSecColor").value = cfg.ledRing.secondaryColor || "#7c3aed";
      if ($("ringBrightness")) {
        $("ringBrightness").value = cfg.ledRing.brightness ?? 160;
        if ($("lblBrightness")) $("lblBrightness").textContent = $("ringBrightness").value;
      }
      if ($("ringAutoBrightness")) $("ringAutoBrightness").checked = !!cfg.ledRing.autoBrightness;
      if ($("ringMinAuto")) {
        $("ringMinAuto").value = cfg.ledRing.minAutoBrightness ?? 18;
        if ($("lblMinAuto")) $("lblMinAuto").textContent = $("ringMinAuto").value;
      }
      if ($("ringMaxAuto")) {
        $("ringMaxAuto").value = cfg.ledRing.maxAutoBrightness ?? 255;
        if ($("lblMaxAuto")) $("lblMaxAuto").textContent = $("ringMaxAuto").value;
      }
      if ($("ringSpeed")) {
        $("ringSpeed").value = cfg.ledRing.speed ?? 55;
        if ($("lblSpeed")) $("lblSpeed").textContent = $("ringSpeed").value;
      }

      if ($("scrMode")) $("scrMode").value = cfg.ledScreen?.mode || "clock";
      if ($("scrText")) $("scrText").value = cfg.ledScreen?.text || "OPEN STATION MAX";
      if ($("scrColor")) $("scrColor").value = cfg.ledScreen?.color || "#ffffff";
      if ($("clockStyle") && cfg.ledScreen?.clockStyle) $("clockStyle").value = cfg.ledScreen.clockStyle;
      if ($("visualizerStyle")) {
        const vs = cfg.ledScreen?.visualizerStyle || "pulse_bars";
        const sel = $("visualizerStyle");
        sel.value = Array.from(sel.options).some((o) => o.value === vs) ? vs : "pulse_bars";
      }
      if ($("autoMusicVisualizer")) $("autoMusicVisualizer").checked = cfg.ledScreen?.autoMusicVisualizer !== false;
      if ($("scrSleepClock")) $("scrSleepClock").checked = cfg.ledScreen?.sleepShowClock !== false;
      if ($("scrTimerCountdown")) $("scrTimerCountdown").checked = cfg.ledScreen?.timerCountdown !== false;
      if (cfg.night && $("nightEnabled")) {
        const fmtMin = (m) => `${String(Math.floor((m || 0) / 60)).padStart(2, "0")}:${String((m || 0) % 60).padStart(2, "0")}`;
        $("nightEnabled").checked = cfg.night.enabled === true;
        if ($("nightStart")) $("nightStart").value = fmtMin(cfg.night.start ?? 23 * 60);
        if ($("nightEnd")) $("nightEnd").value = fmtMin(cfg.night.end ?? 6 * 60);
        if ($("nightLight")) $("nightLight").value = String(cfg.night.light ?? 0);
        if ($("nightVolume")) $("nightVolume").value = String(cfg.night.volume ?? 25);
      }
      if ($("scrBri")) {
        $("scrBri").value = cfg.ledScreen?.brightness ?? 100;
        if ($("lblScrBri")) $("lblScrBri").textContent = $("scrBri").value;
      }
      if ($("scrAutoBri")) $("scrAutoBri").checked = !!cfg.ledScreen?.autoBrightness;
      if ($("scrSpeed")) {
        $("scrSpeed").value = cfg.ledScreen?.scrollSpeed ?? 45;
        if ($("lblScrSpeed")) $("lblScrSpeed").textContent = $("scrSpeed").value;
      }

      document.querySelectorAll("#audioRoutes .seg").forEach((b) => {
        b.classList.toggle("active", b.dataset.route === cfg.audio?.outputRoute);
      });
      const wTrim = cfg.audio?.wooferTrim ?? 0;
      const tTrim = cfg.audio?.tweetersTrim ?? 0;
      const hTrim = cfg.audio?.headphoneTrim ?? 0;
      if ($("wooferVol")) $("wooferVol").value = wTrim;
      if ($("lblWooferVol")) $("lblWooferVol").textContent = formatTrimLabel(wTrim);
      if ($("tweetersVol")) $("tweetersVol").value = tTrim;
      if ($("lblTweetersVol")) $("lblTweetersVol").textContent = formatTrimLabel(tTrim);
      if ($("hpVol")) $("hpVol").value = hTrim;
      if ($("lblHpVol")) $("lblHpVol").textContent = formatTrimLabel(hTrim);
      if ($("eqPreset")) $("eqPreset").value = cfg.audio?.eqPreset || "balanced";

      if ($("bassBoost")) {
        $("bassBoost").value = cfg.audio?.bassBoost ?? 20;
        if ($("lblBassBoost")) $("lblBassBoost").textContent = $("bassBoost").value + "%";
      }
      if ($("micSensitivity")) {
        $("micSensitivity").value = cfg.audio?.micSensitivity ?? 85;
        if ($("lblMicSens")) $("lblMicSens").textContent = $("micSensitivity").value + "%";
      }
      if ($("captureMode")) $("captureMode").value = cfg.audio?.captureMode || "aaudio";
      if ($("aecEnable")) $("aecEnable").checked = cfg.audio?.aecEnable !== false;
      if ($("nsEnable")) $("nsEnable").checked = cfg.audio?.nsEnable !== false;
      if ($("pdmGain")) $("pdmGain").value = String(cfg.audio?.pdmGain ?? 3);
      if ($("pdmFilter")) $("pdmFilter").value = String(cfg.audio?.pdmFilter ?? 1);
      if ($("startupVolume")) $("startupVolume").value = cfg.audio?.startupVolume ?? 2;
      if ($("startupMaxVolume")) $("startupMaxVolume").value = cfg.audio?.startupMaxVolume ?? 30;
      if (Array.isArray(cfg.audio?.eqBands) && cfg.audio.eqBands.length >= 10) {
        currentEqBands = cfg.audio.eqBands.slice(0, 10);
        updateEqSliders();
        renderEqCurve();
      }

      if ($("locCity")) {
        $("locCity").value = cfg.location?.city || "";
        $("locCity").placeholder = cfg.location?.resolvedCity
          ? `Автоматически: ${cfg.location.resolvedCity}` : "Автоопределение по IP...";
      }

      if ($("actShort")) $("actShort").value = cfg.input?.actionShort || "assistant";
      if ($("actLong")) $("actLong").value = cfg.input?.actionLong || "led_cycle";
      if ($("remoteShort")) $("remoteShort").value = cfg.input?.remoteShort || "assistant";
      if ($("remoteLong")) $("remoteLong").value = cfg.input?.remoteLong || "next";
      if ($("remoteDouble")) $("remoteDouble").value = cfg.input?.remoteDouble || "play_pause";
      if ($("remoteLeftLong")) $("remoteLeftLong").value = cfg.input?.remoteLeftLong || "prev";
      if ($("remoteRightLong")) $("remoteRightLong").value = cfg.input?.remoteRightLong || "next";
      if ($("remoteBackLong")) $("remoteBackLong").value = cfg.input?.remoteBackLong || "stop_alarm";
      if ($("remotePlayDouble")) $("remotePlayDouble").value = cfg.input?.remotePlayDouble || "next";
      if ($("rotaryInvert")) $("rotaryInvert").checked = !!cfg.input?.rotaryInvert;
      if ($("rotaryStep")) $("rotaryStep").value = cfg.input?.rotaryStep ?? 1;
      if ($("devHost")) $("devHost").value = cfg.deviceHostname || "station-max";

      if (cfg.assistant) {
        const cfgAst = cfg.assistant;
        const pid = providerOf({ mode: uiProviderMode() });
        const isOpenAi = pid === "openai";
        const prov = providerEntry(pid);
        applyProviderFields(undefined, { populate: true });
        if ($("astEnabled")) $("astEnabled").checked = !!cfgAst.enabled;
        if ($("astName") && document.activeElement !== $("astName")) {
          $("astName").value = cfgAst.name || "Алиса";
        }
        if ($("astMode") && !saveTimer && !configPushInFlight) $("astMode").value = cfgAst.mode || "gemini";
        if ($("astGeminiTts")) $("astGeminiTts").value = cfgAst.geminiTtsProvider === "wyoming" ? "wyoming" : "gemini";
        if ($("astOmniUrl")) $("astOmniUrl").value = cfgAst.omnirouteUrl || "http://127.0.0.1:4040/v1";
        if ($("astOmniModel")) $("astOmniModel").value = cfgAst.omnirouteModel || "";
        if ($("astTtsHost")) $("astTtsHost").value = cfgAst.ttsHost || "127.0.0.1";
        if ($("astTtsPort")) $("astTtsPort").value = cfgAst.ttsPort || 10200;
        if ($("astGeminiTtsRow")) $("astGeminiTtsRow").hidden = ($("astMode")?.value || "gemini") !== "gemini";
        if ($("astOmniRow")) $("astOmniRow").hidden = ($("astMode")?.value || "") !== "omniroute";
        if ($("astApiKey")) $("astApiKey").value = "";
        if ($("astProxyHost")) {
          $("astProxyHost").value =
            cfgAst.geminiProxyHost !== undefined ? cfgAst.geminiProxyHost : "smart-auto";
        }
        if ($("astOpenAiProxyHost")) $("astOpenAiProxyHost").value = cfgAst.openaiProxyHost || "";
        if ($("astOpenAiTranscription")) $("astOpenAiTranscription").checked = cfgAst.openaiTranscription !== false;
        if ($("astVoice")) {
          $("astVoice").value = isOpenAi ? (cfgAst.openaiVoice || prov.defaultVoice || "marin") : (cfgAst.voiceName || "Aoede");
        }
        if ($("astPrompt")) $("astPrompt").value = cfgAst.systemPrompt || "";
        syncPromptPresetButtons(cfgAst.systemPrompt || "");
        if ($("astWakeGuard")) $("astWakeGuard").checked = cfgAst.kwsIdleGuard !== false;
        if ($("astWakeEn")) $("astWakeEn").checked = cfgAst.wakeWordEnabled !== false;
        if ($("astQuickMusic")) $("astQuickMusic").checked = cfgAst.quickMusicCommands !== false;
        syncWakePhraseUI(cfgAst.wakePhrase || "alisa");
        if ($("astChime")) $("astChime").checked = cfgAst.chimeEnabled !== false;
        if ($("astSearch")) $("astSearch").checked = cfgAst.googleSearch === true;
        if ($("astEchoGuard")) $("astEchoGuard").checked = cfgAst.echoGuard !== false;
        if ($("astVoiceBargeIn")) {
          const mode = cfgAst.voiceBargeInMode;
          $("astVoiceBargeIn").value = ["full", "commands", "off"].includes(mode)
            ? mode : (cfgAst.voiceBargeIn === false ? "off" : "commands");
          updateVoiceBargeInHint();
        }
        if ($("astQuietWhisper")) $("astQuietWhisper").checked = cfgAst.quietWhisperReply === true;
        if ($("astSpeakerRecognition")) $("astSpeakerRecognition").checked = cfgAst.speakerRecognition !== false;
        if ($("astAgentMode")) $("astAgentMode").checked = cfgAst.agentMode !== false;
        if ($("astFollowUp")) $("astFollowUp").value = cfgAst.followUpSec ?? 4;
        if ($("astMaxSess")) $("astMaxSess").value = cfgAst.maxSessionSec ?? 120;
        if (Array.isArray(cfgAst.memoryNotes)) {
          currentMemoryNotes = cfgAst.memoryNotes.slice();
          renderMemoryNotes();
        }
      }

      if (cfg.homeAssistant) {
        if ($("haUrl") && document.activeElement !== $("haUrl") && cfg.homeAssistant.url) {
          $("haUrl").value = cfg.homeAssistant.url;
        }
        if ($("haToken")) {
          $("haToken").value = "";
          $("haToken").placeholder = cfg.homeAssistant.tokenSet
            ? "Токен сохранён; пустое поле оставляет его без изменений"
            : "eyJ…";
        }
      }

      if ($("wyoEn")) $("wyoEn").checked = !!cfg.wyoming?.enabled;
      if ($("wyoName")) $("wyoName").value = cfg.wyoming?.deviceName || "Station Max";
      if ($("wyoVad")) $("wyoVad").value = cfg.wyoming?.vadThreshold ?? 450;
      if ($("wyoAlways")) $("wyoAlways").checked = !!cfg.wyoming?.alwaysStream;

      if ($("mqttEn")) $("mqttEn").checked = !!cfg.mqtt?.enabled;
      if ($("mqttZbMirror")) $("mqttZbMirror").checked = !!cfg.mqtt?.zigbeeMirror;
      if ($("mqttZbPairing")) $("mqttZbPairing").checked = !!cfg.mqtt?.zigbeePairing;
      if ($("mqttHost")) $("mqttHost").value = cfg.mqtt?.host || "";
      if ($("mqttPort")) $("mqttPort").value = cfg.mqtt?.port ?? 1883;
      if ($("mqttUser")) $("mqttUser").value = cfg.mqtt?.username || "";
      if ($("mqttPass")) {
        $("mqttPass").value = "";
        $("mqttPass").placeholder = cfg.mqtt?.passwordConfigured ? "Пароль сохранён; пустое поле оставляет его без изменений" : "Пароль MQTT";
      }
      if ($("mqttTopic")) $("mqttTopic").value = cfg.mqtt?.baseTopic || "openstation/station_max";
      if ($("otaRepo")) $("otaRepo").value = cfg.ota?.repo || "Olegu621/OPENSTATION";
      if ($("otaBranch")) $("otaBranch").value = cfg.ota?.branch || "main";
      if ($("otaAutoCheck")) $("otaAutoCheck").checked = cfg.ota?.autoCheck !== false;
      if ($("otaSyncBootanim")) $("otaSyncBootanim").checked = cfg.ota?.syncBootanimation !== false;
    } else if (!saveTimer && !configPushInFlight && !dirtySections.size) {
      if (cfg.ledRing?.mode) {
        document.querySelectorAll("#ringModes .seg").forEach((b) => {
          b.classList.toggle("active", b.dataset.mode === cfg.ledRing.mode);
        });
      }
      if (cfg.audio?.outputRoute) {
        document.querySelectorAll("#audioRoutes .seg").forEach((b) => {
          b.classList.toggle("active", b.dataset.route === cfg.audio.outputRoute);
        });
      }
      if (cfg.audio?.eqPreset && $("eqPreset") && document.activeElement !== $("eqPreset")) {
        $("eqPreset").value = cfg.audio.eqPreset;
      }
      const wTrim = cfg.audio?.wooferTrim ?? 0;
      if (Date.now() > ampVolPendingUntil && $("wooferVol") && document.activeElement !== $("wooferVol")) {
        $("wooferVol").value = wTrim;
        if ($("lblWooferVol")) $("lblWooferVol").textContent = formatTrimLabel(wTrim);
      }
      const tTrim = cfg.audio?.tweetersTrim ?? 0;
      if (Date.now() > ampVolPendingUntil && $("tweetersVol") && document.activeElement !== $("tweetersVol")) {
        $("tweetersVol").value = tTrim;
        if ($("lblTweetersVol")) $("lblTweetersVol").textContent = formatTrimLabel(tTrim);
      }
      const hTrim = cfg.audio?.headphoneTrim ?? 0;
      if (Date.now() > ampVolPendingUntil && $("hpVol") && document.activeElement !== $("hpVol")) {
        $("hpVol").value = hTrim;
        if ($("lblHpVol")) $("lblHpVol").textContent = formatTrimLabel(hTrim);
      }
    }
    panel.sync(d,populateInputs);
    if (d && d.time && typeof d.time.epochMs === "number") {
      stationClockMeta.offsetMs = d.time.epochMs - Date.now();
      stationClockMeta.utcOffsetSec = (typeof d.time.utcOffsetSec === "number") ? d.time.utcOffsetSec : null;
      stationClockMeta.tz = d.time.tz || "";
      stationClockMeta.synced = !!d.time.synced;
      stationClockMeta.source = d.time.source || "system";
      renderStationTimeWidget();
      // If station clock was not synced yet (>5 min drift or pre-2025) and browser has valid time,
      // push browser time + TZ once automatically as fallback.
      if (!browserClockFallbackSent && Date.now() > 1735689600000 &&
          (!d.time.synced || Math.abs(stationClockMeta.offsetMs) > 300000)) {
        browserClockFallbackSent = true;
        let tz = "";
        try { tz = Intl.DateTimeFormat().resolvedOptions().timeZone || ""; } catch {}
        api("/api/system/time/sync", "POST", { epochMs: Date.now(), timeZone: tz, useBrowser: !d.time.synced })
          .then((res) => { if (res && res.time) { stationClockMeta.offsetMs = res.time.epochMs - Date.now(); stationClockMeta.utcOffsetSec = res.time.utcOffsetSec; stationClockMeta.tz = res.time.tz || ""; stationClockMeta.synced = !!res.time.synced; stationClockMeta.source = res.time.source || ""; renderStationTimeWidget(); } })
          .catch(() => {});
      }
    }
    if (d && d.zigbee) applyZigbeeState(d.zigbee);
  }

  function sectionForControlId(id) {
    if (id.startsWith("ring")) return "ledRing";
    if (id.startsWith("scr") || id === "clockStyle" || id === "visualizerStyle" || id === "autoMusicVisualizer") return "ledScreen";
    if (id.startsWith("night")) return "night";
    if (id === "eqPreset" || id === "bassBoost" || id === "micSensitivity" || id === "captureMode" || id === "aecEnable" || id === "nsEnable" || id === "pdmGain" || id === "pdmFilter" || id === "startupVolume" || id === "startupMaxVolume") return "audio";
    if (id === "locCity") return "location";
    if (id.startsWith("act") || id.startsWith("remote") || id.startsWith("rotary")) return "input";
    if (id.startsWith("ast")) return "assistant";
    if (id.startsWith("wyo")) return "wyoming";
    if (id.startsWith("ota")) return "ota";
    return null;
  }

  // Bind ring mode & route buttons
  document.querySelectorAll("#ringModes .seg").forEach((b) => {
    b.addEventListener("click", () => {
      document.querySelectorAll("#ringModes .seg").forEach((x) => x.classList.remove("active"));
      b.classList.add("active");
      scheduleConfigPush("ledRing");
    });
  });
  document.querySelectorAll("#audioRoutes .seg").forEach((b) => {
    b.addEventListener("click", () => {
      document.querySelectorAll("#audioRoutes .seg").forEach((x) => x.classList.remove("active"));
      b.classList.add("active");
      scheduleConfigPush("audio");
    });
  });

  // Live slider labels + immediate config sync
  [
    ["ringBrightness", "lblBrightness"],
    ["ringMinAuto", "lblMinAuto"],
    ["ringMaxAuto", "lblMaxAuto"],
    ["ringSpeed", "lblSpeed"],
    ["scrBri", "lblScrBri"],
    ["scrSpeed", "lblScrSpeed"]
  ].forEach(([id, lbl]) => {
    const el = $(id);
    if (!el) return;
    el.addEventListener("input", () => {
      if ($(lbl)) $(lbl).textContent = el.value;
      scheduleConfigPush(sectionForControlId(id));
    });
  });

  let ampVolSeq = 0;
  function pushAmpVolumePatch(field, value) {
    const seq = ++ampVolSeq;
    ampVolPendingUntil = Date.now() + 800;
    clearTimeout(ampVolTimer);
    ampVolTimer = setTimeout(async () => {
      ampVolTimer = null;
      try {
        const next = await api("/api/config", "POST", { audio: { [field]: value } });
        if (seq === ampVolSeq) ampVolPendingUntil = 0;
        applyTelemetry(next, false);
      } catch (e) {
        if (seq === ampVolSeq) ampVolPendingUntil = 0;
        showToast("Ошибка баланса: " + e.message, true);
      }
    }, 90);
  }
  [
    ["wooferVol", "lblWooferVol", "wooferTrim"],
    ["tweetersVol", "lblTweetersVol", "tweetersTrim"],
    ["hpVol", "lblHpVol", "headphoneTrim"]
  ].forEach(([id, lbl, field]) => {
    const el = $(id);
    if (!el) return;
    el.addEventListener("input", () => {
      const val = parseInt(el.value, 10) || 0;
      if ($(lbl)) $(lbl).textContent = formatTrimLabel(val);
      pushAmpVolumePatch(field, val);
    });
  });

  function renderVolume(pct) {
    const muted = pct === 0;
    const label = pct + "%";
    for (const id of ["sysVol","dashVol","volQuick"]) {
      if (+$(id).value !== pct) $(id).value = pct;
    }
    for (const id of ["lblSysVol","dashPercent","volReadout"]) $(id).textContent = label;
    $("badgeVol").textContent = "Громкость: " + label;
    $("badgeVol").disabled = $("dashPercent").disabled = false;
    $("badgeVol").classList.toggle("btn-danger",muted);
    $("dashPercent").classList.toggle("is-muted",muted);
    $("dashPercent").setAttribute("aria-label","Изменить громкость, " + label);
    $("dashVol").setAttribute("aria-valuetext",label);
    $("dashVol").parentElement.style.setProperty("--volume",label);
    $("dashMute").disabled = false;
    $("dashMute").setAttribute("aria-pressed",String(muted));
    $("dashMute").setAttribute("aria-label",muted ? "Вернуть звук на " + lastAudible + "%" : "Выключить звук");
    $("dashMuteLabel").textContent = muted ? "Вернуть звук" : "Без звука";
    $("volQuick").setAttribute("aria-valuetext",label);
    $("volQuick").parentElement.style.setProperty("--level",pct / 100);
    $("volSilence").classList.toggle("btn-danger",muted);
    $("volSilence").setAttribute("aria-pressed",String(muted));
    $("volSilence").textContent = muted ? "Вернуть звук · " + lastAudible + "%" : "Без звука";
  }

  function rememberAudible(pct) {
    if (pct > 0 && pct !== lastAudible) {
      lastAudible = pct;
      try { localStorage.setItem("os_last_audible",String(pct)); } catch {}
    }
  }
  function confirmVolume(pct) {
    appliedVolume = Math.max(0,Math.min(100,Math.round(pct)));
    rememberAudible(appliedVolume);
    renderVolume(appliedVolume);
  }

  // Keep only the newest unsent value. Older replies must not move any slider.
  async function sendVolume() {
    volTimer = null;
    if (volumeSending || desiredVolume === null) return;
    const target = desiredVolume;
    desiredVolume = null;
    volumeSending = true;
    try {
      const result = await api("/api/audio/volume","POST",{percent:target});
      if (desiredVolume === null) {
        confirmVolume(Number.isFinite(result.volumePercent) ? result.volumePercent : target);
        $("volError").hidden = true;
      }
    } catch (e) {
      if (desiredVolume === null) {
        if (appliedVolume !== null) renderVolume(appliedVolume);
        if ($("volumeDialog").open) {
          $("volError").textContent = "Не удалось изменить громкость. Повторите попытку.";
          $("volError").hidden = false;
        } else showToast("Ошибка громкости: " + e.message,true);
      }
    } finally {
      volumeSending = false;
      if (desiredVolume !== null && !volTimer) sendVolume();
    }
  }
  function pushSystemVolume(pct, immediate = false) {
    if (!Number.isFinite(pct)) return;
    desiredVolume = Math.max(0,Math.min(100,Math.round(pct)));
    renderVolume(desiredVolume);
    clearTimeout(volTimer);
    volTimer = null;
    if (immediate) sendVolume();
    else volTimer = setTimeout(sendVolume,80);
  }
  const volDialog = $("volumeDialog");
  function openVolume() {
    $("volError").hidden = true;
    if (volDialog.showModal) volDialog.showModal();
    else volDialog.setAttribute("open","");
    $("volQuick").focus({preventScroll:true});
  }
  function closeVolume() {
    if (volDialog.close) volDialog.close();
    else volDialog.removeAttribute("open");
  }
  $("badgeVol").onclick = $("dashPercent").onclick = openVolume;
  $("volClose").onclick = closeVolume;
  volDialog.addEventListener("click",e => { if (e.target === volDialog) closeVolume(); });
  $("volQuick").oninput = e => pushSystemVolume(+e.target.value);
  $("volSilence").onclick = () => {
    const current = +$("volQuick").value;
    rememberAudible(current);
    pushSystemVolume(current > 0 ? 0 : lastAudible,true);
  };
  if ($("sysVol")) $("sysVol").addEventListener("input", () => pushSystemVolume(parseInt($("sysVol").value, 10) || 0));
  if ($("btnVolDown")) $("btnVolDown").addEventListener("click", () => pushSystemVolume((parseInt($("sysVol")?.value ?? "50", 10) || 0) - 5));
  if ($("btnVolUp")) $("btnVolUp").addEventListener("click", () => pushSystemVolume((parseInt($("sysVol")?.value ?? "50", 10) || 0) + 5));

  function pushEqDebounced() {
    clearTimeout(eqPushTimer);
    eqPushTimer = setTimeout(async () => {
      eqPushTimer = null;
      try {
        await api("/api/audio/eq", "POST", {
          preset: $("eqPreset")?.value || "custom",
          bands: currentEqBands,
          bassBoost: parseInt($("bassBoost")?.value || "20", 10)
        });
      } catch (e) {
        showToast("Ошибка EQ: " + e.message, true);
      }
    }, 120);
  }

  function renderEqCurve() {
    const svg = $("eqCurveSvg");
    if (!svg) return;
    svg.innerHTML = "";

    const zeroLine = document.createElementNS("http://www.w3.org/2000/svg", "line");
    zeroLine.setAttribute("x1", "10");
    zeroLine.setAttribute("y1", "45");
    zeroLine.setAttribute("x2", "310");
    zeroLine.setAttribute("y2", "45");
    zeroLine.setAttribute("stroke", "rgba(255,255,255,0.15)");
    zeroLine.setAttribute("stroke-dasharray", "3 3");
    svg.appendChild(zeroLine);

    const pts = [];
    const n = currentEqBands.length;
    for (let i = 0; i < n; i++) {
      const x = 20 + i * (280 / (n - 1));
      const gain = Math.max(-12, Math.min(12, currentEqBands[i] || 0));
      const y = 45 - (gain / 12) * 36;
      pts.push({ x, y });
    }

    if (pts.length === 0) return;

    let d = `M ${pts[0].x} ${pts[0].y}`;
    for (let i = 0; i < pts.length - 1; i++) {
      const p0 = pts[i];
      const p1 = pts[i + 1];
      const mx = (p0.x + p1.x) / 2;
      d += ` C ${mx} ${p0.y}, ${mx} ${p1.y}, ${p1.x} ${p1.y}`;
    }

    const areaD = `${d} L ${pts[pts.length - 1].x} 90 L ${pts[0].x} 90 Z`;
    const areaPath = document.createElementNS("http://www.w3.org/2000/svg", "path");
    areaPath.setAttribute("d", areaD);
    areaPath.setAttribute("fill", "rgba(0, 212, 255, 0.12)");
    svg.appendChild(areaPath);

    const linePath = document.createElementNS("http://www.w3.org/2000/svg", "path");
    linePath.setAttribute("d", d);
    linePath.setAttribute("fill", "none");
    linePath.setAttribute("stroke", "#00d4ff");
    linePath.setAttribute("stroke-width", "2.2");
    linePath.setAttribute("stroke-linecap", "round");
    svg.appendChild(linePath);

    for (let i = 0; i < pts.length; i++) {
      const dot = document.createElementNS("http://www.w3.org/2000/svg", "circle");
      dot.setAttribute("cx", pts[i].x.toFixed(1));
      dot.setAttribute("cy", pts[i].y.toFixed(1));
      dot.setAttribute("r", "3.5");
      dot.setAttribute("fill", "#38bdf8");
      svg.appendChild(dot);
    }
  }

  function updateEqSliders() {
    for (let i = 0; i < 10; i++) {
      const slider = $(`eqSlider_${i}`);
      const lbl = $(`lblEqVal_${i}`);
      const val = (currentEqBands[i] !== undefined ? currentEqBands[i] : 0).toFixed(1);
      if (slider && document.activeElement !== slider) slider.value = val;
      if (lbl) lbl.textContent = (val > 0 ? `+${val}` : val) + " dB";
    }
  }

  function init10BandEq() {
    const row = $("eqSlidersRow");
    if (!row) return;
    row.innerHTML = "";
    for (let i = 0; i < 10; i++) {
      const col = document.createElement("div");
      col.className = "eq-col";

      const val = (currentEqBands[i] || 0).toFixed(1);
      const valSpan = document.createElement("span");
      valSpan.className = "eq-val";
      valSpan.id = `lblEqVal_${i}`;
      valSpan.textContent = (val > 0 ? `+${val}` : val) + " dB";

      const input = document.createElement("input");
      input.type = "range";
      input.id = `eqSlider_${i}`;
      input.min = "-12";
      input.max = "12";
      input.step = "0.5";
      input.value = val;

      input.addEventListener("input", () => {
        const num = parseFloat(input.value) || 0;
        currentEqBands[i] = num;
        valSpan.textContent = (num > 0 ? `+${num.toFixed(1)}` : num.toFixed(1)) + " dB";
        if ($("eqPreset")) $("eqPreset").value = "custom";
        renderEqCurve();
        pushEqDebounced();
      });

      const lblSpan = document.createElement("span");
      lblSpan.className = "eq-lbl";
      lblSpan.textContent = ISO_LABELS[i];

      col.appendChild(valSpan);
      col.appendChild(input);
      col.appendChild(lblSpan);
      row.appendChild(col);
    }
    renderEqCurve();

    if ($("eqPreset")) {
      $("eqPreset").addEventListener("change", async () => {
        const p = $("eqPreset").value;
        if (p === "custom") {
          pushEqDebounced();
          return;
        }
        clearTimeout(eqPushTimer);
        eqPushTimer = null;
        try {
          const res = await api("/api/audio/eq", "POST", { preset: p });
          if (Array.isArray(res?.eqBands) && res.eqBands.length >= 10) {
            currentEqBands = res.eqBands.slice(0, 10);
            updateEqSliders();
            renderEqCurve();
          } else if (EQ_PRESETS[p]) {
            currentEqBands = EQ_PRESETS[p].slice();
            updateEqSliders();
            renderEqCurve();
          }
          if (typeof res?.bassBoost === "number" && $("bassBoost")) {
            $("bassBoost").value = String(res.bassBoost);
            if ($("lblBassBoost")) $("lblBassBoost").textContent = `${res.bassBoost}%`;
          }
        } catch (e) {
          showToast("Ошибка эквалайзера: " + e.message, true);
        }
      });
    }

    if ($("bassBoost")) {
      $("bassBoost").addEventListener("input", () => {
        const b = parseInt($("bassBoost").value, 10) || 0;
        if ($("lblBassBoost")) $("lblBassBoost").textContent = `${b}%`;
        pushEqDebounced();
      });
    }

    if ($("btnResetEq")) {
      $("btnResetEq").addEventListener("click", () => {
        currentEqBands = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0];
        if ($("eqPreset")) $("eqPreset").value = "flat";
        updateEqSliders();
        renderEqCurve();
        pushEqDebounced();
        showToast("Эквалайзер сброшен в 0 дБ");
      });
    }
  }

  function renderMemoryNotes() {
    const box = $("aliceMemoryBox");
    if (!box) return;
    box.innerHTML = "";
    if (!currentMemoryNotes || currentMemoryNotes.length === 0) {
      box.innerHTML = '<div class="hint">Заметок пока нет. Добавьте ниже или скажите Алисе голосом «Запомни...»</div>';
      return;
    }
    currentMemoryNotes.forEach((note, idx) => {
      const item = document.createElement("div");
      item.className = "memory-note-item";
      const text = document.createElement("span");
      text.className = "memory-note-text";
      text.textContent = note;
      const btnDel = document.createElement("button");
      btnDel.className = "memory-note-del";
      btnDel.setAttribute("aria-label", "Удалить");
      btnDel.replaceChildren(createSpriteImg("close", "sp-ico sp-ico-btn"));
      btnDel.title = "Удалить";
      btnDel.addEventListener("click", () => {
        currentMemoryNotes.splice(idx, 1);
        renderMemoryNotes();
        scheduleConfigPush("assistant");
      });
      item.appendChild(text);
      item.appendChild(btnDel);
      box.appendChild(item);
    });
  }

  function initAliceMemoryAndLocation() {
    if ($("btnAddMemoryNote")) {
      $("btnAddMemoryNote").addEventListener("click", () => {
        const inp = $("newMemoryNote");
        if (!inp) return;
        const val = inp.value.trim();
        if (!val) return;
        if (currentMemoryNotes.length >= 25) return showToast("В профиле уже 25 заметок",true);
        if (new TextEncoder().encode(val).length > 240) return showToast("Сократите заметку до 240 байт",true);
        if (currentMemoryNotes.includes(val)) return showToast("Эта заметка уже есть");
        currentMemoryNotes.push(val);
        inp.value = "";
        renderMemoryNotes();
        scheduleConfigPush("assistant");
        showToast("Заметка добавлена");
      });
    }

    if ($("btnDetectLocation")) {
      $("btnDetectLocation").addEventListener("click", async () => {
        try {
          showToast("Определение местоположения по IP...");
          const res = await api("/api/location/detect", "POST", {});
          if ($("locCity")) {
            $("locCity").value = "";
            $("locCity").placeholder = res.city ? `Автоматически: ${res.city}` : "Автоопределение по IP...";
          }
          if (res.city) {
            showToast(`Определено: ${res.city} (${res.country})`);
          } else {
            showToast("Город не удалось определить", true);
          }
        } catch (e) {
          showToast("Ошибка геолокации: " + e.message, true);
        }
      });
    }

    if ($("btnTestWeather")) {
      $("btnTestWeather").addEventListener("click", async () => {
        try {
          const res = await api("/api/weather");
          const el = $("weatherTestResult");
          if (res && res.ok) {
            const cur = res.current || {};
            const desc = `${cur.tempC ?? cur.tempNum ?? "?"}°C, ${cur.condition || "Ясно"} (${res.city || ""})`;
            if (el) setSpriteText(el, "thermometer", desc);
            showToast(desc, false, "thermometer");
          } else {
            if (el) el.textContent = "Погода недоступна";
            showToast("Погода недоступна", true);
          }
        } catch (e) {
          showToast("Ошибка погоды: " + e.message, true);
        }
      });
    }

    if ($("micSensitivity")) {
      $("micSensitivity").addEventListener("input", () => {
        const val = parseInt($("micSensitivity").value, 10) || 85;
        if ($("lblMicSens")) $("lblMicSens").textContent = `${val}%`;
        scheduleConfigPush("audio");
      });
    }
  }

  [
    "ringColor", "ringSecColor", "ringAutoBrightness",
    "scrFace", "scrBackground", "scrGlitches", "scrEmotions", "scrEffects",
    "scrMode", "scrText", "scrColor", "scrAutoBri", "scrSleepClock", "scrTimerCountdown", "clockStyle", "visualizerStyle", "autoMusicVisualizer",
    "nightEnabled", "nightStart", "nightEnd", "nightLight", "nightVolume",
    "captureMode", "aecEnable", "nsEnable", "pdmGain", "pdmFilter", "startupVolume", "startupMaxVolume", "actShort", "actLong", "remoteShort", "remoteLong", "remoteDouble",
    "remoteLeftLong", "remoteRightLong", "remoteBackLong", "remotePlayDouble",
    "rotaryInvert", "rotaryStep", "locCity",
    "wyoEn", "wyoAlways", "astEnabled", "astMode", "astRouting", "astPcAddress", "astPcModel", "astVoice", "astModel",
    "astOpenAiModel", "astOpenAiTranscription", "astOpenAiProxyHost",
    "astPrompt", "astWakeEn", "astQuickMusic", "astWakeGuard", "astChime", "astSearch", "astEchoGuard", "astQuietWhisper", "astSpeakerRecognition",
    "astFollowUp", "astMaxSess", "otaAutoCheck", "otaSyncBootanim", "otaRepo", "otaBranch"
  ].forEach((id) => {
    if ($(id)) $(id).addEventListener("change", () => scheduleConfigPush(sectionForControlId(id)));
  });

  function updateVoiceBargeInHint() {
    const hints = {
      full: "Прерывание при обнаружении речи. Риск остановки из-за эха. Команды: «стоп», «замолчи», «хватит».",
      commands: "Команды остановки: «стоп», «замолчи», «хватит». Перебивание словом «Алиса» пока ненадёжно.",
      off: "Голосовые прерывания отключены, включая команды остановки и обращение по имени во время ответа."
    };
    if ($("astVoiceBargeInHint")) {
      $("astVoiceBargeInHint").textContent = hints[$("astVoiceBargeIn")?.value] || hints.commands;
    }
  }
  if ($("astVoiceBargeIn")) {
    $("astVoiceBargeIn").addEventListener("change", () => {
      updateVoiceBargeInHint();
      scheduleConfigPush("assistant");
    });
    updateVoiceBargeInHint();
  }

  if ($("astMode")) {
    $("astMode").addEventListener("change", () => {
      const mode = uiProviderMode();
      if ($("astGeminiTtsRow")) $("astGeminiTtsRow").hidden = mode !== "gemini";
      if ($("astOmniRow")) $("astOmniRow").hidden = mode !== "omniroute";
      const pid = providerOf({ mode });
      if ($("wizProvider") && $("wizProvider").value !== pid) $("wizProvider").value = pid;
      wizBannerSig = "";
      applyProviderFields(mode);
      if (state) syncWizardTelemetry(state, false);
    });
  }
  if ($("astOpenAiModel")) {
    $("astOpenAiModel").addEventListener("change", () => {
      if ($("astModel") && $("astOpenAiModel").value) $("astModel").value = $("astOpenAiModel").value;
    });
  }
  if ($("astModel")) {
    $("astModel").addEventListener("change", () => {
      if (providerOf({ mode: uiProviderMode() }) !== "openai") return;
      fillModelSelect($("astOpenAiModel"), providerEntry("openai").models, $("astModel").value.trim());
    });
  }

  init10BandEq();
  initAliceMemoryAndLocation();
  setInterval(renderStationTimeWidget, 1000);
  if ($("btnSyncTimeNtp")) {
    $("btnSyncTimeNtp").addEventListener("click", () => {
      api("/api/system/time/sync", "POST", { ntp: true })
        .then((res) => {
          if (res?.time) {
            stationClockMeta.offsetMs = res.time.epochMs - Date.now();
            stationClockMeta.utcOffsetSec = res.time.utcOffsetSec;
            stationClockMeta.tz = res.time.tz || "";
            stationClockMeta.synced = !!res.time.synced;
            stationClockMeta.source = res.time.source || "sntp";
            renderStationTimeWidget();
          }
          showToast(res?.time?.synced ? `Время синхронизировано (${res.time.localTime})` : "Не удалось связаться с NTP");
        })
        .catch((e) => showToast("Ошибка времени: " + e.message, true));
    });
  }
  if ($("btnSyncTimeBrowser")) {
    $("btnSyncTimeBrowser").addEventListener("click", () => {
      let tz = "";
      try { tz = Intl.DateTimeFormat().resolvedOptions().timeZone || ""; } catch {}
      api("/api/system/time/sync", "POST", { epochMs: Date.now(), timeZone: tz, useBrowser: true, manual: true })
        .then((res) => {
          if (res?.time) {
            stationClockMeta.offsetMs = res.time.epochMs - Date.now();
            stationClockMeta.utcOffsetSec = res.time.utcOffsetSec;
            stationClockMeta.tz = res.time.tz || "";
            stationClockMeta.synced = !!res.time.synced;
            stationClockMeta.source = res.time.source || "browser";
            renderStationTimeWidget();
          }
          showToast("Время и часовой пояс взяты с вашего устройства");
        })
        .catch((e) => showToast("Ошибка времени: " + e.message, true));
    });
  }
  $("astRouting").addEventListener("change",showRouting);
  for (const id of ["astCloudProvider","astCloudWorkspace","astCloudModel","astCloudKey"]) {
    $(id).addEventListener("input", () => {
      cloudEditing = true;
      if (id === "astCloudProvider" || id === "astCloudWorkspace") $("astCloudKey").value = "";
      showCloudProvider();
    });
  }
  $("astCloudSave").onclick = () => saveCloud(false);
  $("astCloudClear").onclick = () => saveCloud(true);
  $("listenerPick").onchange = e => changeListener("select",e.target.value);
  $("listenerAdd").onclick = () => changeListener("create",prompt("Имя нового профиля")?.trim());
  $("clearMemoryNotes").onclick = () => {
    if (!currentMemoryNotes.length || !confirm("Удалить все заметки текущего профиля?")) return;
    currentMemoryNotes = [];
    renderMemoryNotes();
    scheduleConfigPush("assistant");
  };

  if ($("btnSaveAll")) $("btnSaveAll").addEventListener("click", () => pushConfig(true));
  if ($("btnSaveAlice")) $("btnSaveAlice").addEventListener("click", () => pushConfig(true));
  if ($("astAgentMode")) {
    $("astAgentMode").addEventListener("change", async () => {
      const enabled = $("astAgentMode").checked;
      try {
        const res = await api("/api/assistant/agent_mode", "POST", { enabled });
        if (state && state.config && state.config.assistant) state.config.assistant.agentMode = !!res.agentMode;
        if (state && state.assistant) state.assistant.agentMode = !!res.agentMode;
        applyAliceBanner(state?.assistant?.state || "idle", state?.assistant, state?.config?.assistant);
        showToast(res.agentMode
          ? "Режим Агента включён — Алиса может выполнять ADB и системные команды"
          : "Режим Агента выключен");
      } catch (e) {
        $("astAgentMode").checked = !enabled;
        showToast("Не удалось переключить Режим Агента: " + (e?.message || e), true);
      }
    });
  }
  if ($("btnSaveSmartHome")) $("btnSaveSmartHome").addEventListener("click", () => pushConfig(true));

  if ($("btnToggleKeyVis")) {
    $("btnToggleKeyVis").addEventListener("click", () => {
      const inp = $("astApiKey");
      if (!inp) return;
      const show = inp.type === "password";
      inp.type = show ? "text" : "password";
      $("btnToggleKeyVis").textContent = show ? "Скрыть" : "Показать";
    });
  }

  async function triggerAlice() {
    try {
      await api("/api/assistant/trigger", "POST", { reason: "webui" });
      showToast("Алиса слушает...");
    } catch {
      showToast("Не удалось запустить Алису (проверьте ключ)", true);
    }
  }
  async function stopAlice() {
    try {
      await api("/api/assistant/stop", "POST", {});
      showToast("Диалог остановлен");
    } catch (e) {
      showToast("Ошибка: " + e.message, true);
    }
  }
  async function sendAliceText() {
    if (switchingListener || configPushInFlight || saveTimer || dirtySections.has("assistant"))
      return showToast("Дождитесь сохранения настроек",true);
    const inp = $("aliceTextPrompt");
    if (!inp) return;
    const val = inp.value.trim();
    if (!val) return;
    inp.value = "";
    try {
      await api("/api/assistant/text", "POST", { text: val });
    } catch (e) {
      showToast("Ошибка отправки: " + e.message, true);
    }
  }

  if ($("btnQuickAlice")) {
    $("btnQuickAlice").addEventListener("click", () => {
      if (state?.assistant?.active) stopAlice();
      else triggerAlice();
    });
  }
  if ($("btnAliceTrigger")) $("btnAliceTrigger").addEventListener("click", triggerAlice);
  if ($("btnAliceStop")) $("btnAliceStop").addEventListener("click", stopAlice);
  async function toggleNewYearMood() {
    try {
      const curOn = !!(state?.newYearMode ?? state?.hardware?.newYearMode);
      const res = await api("/api/assistant/new_year", "POST", { enabled: !curOn });
      const on = !!res.newYearMode;
      if (state) state.newYearMode = on;
      if ($("btnQuickNewYear")) {
        $("btnQuickNewYear").classList.toggle("active", on);
        $("btnQuickNewYear").textContent = on ? "❄ Новый год: ВКЛ" : "❄ Новый год";
      }
      if ($("btnNewYearMood")) {
        $("btnNewYearMood").classList.toggle("active", on);
        $("btnNewYearMood").textContent = on ? "❄ Выключить снег" : "❄ Новогоднее настроение";
      }
      showToast(on
        ? "Новогоднее настроение включено: снег на экране, гирлянда и музыка!"
        : "Новогоднее настроение выключено");
    } catch (e) {
      showToast("Ошибка: " + e.message, true);
    }
  }
  if ($("btnQuickNewYear")) $("btnQuickNewYear").addEventListener("click", toggleNewYearMood);
  if ($("btnNewYearMood")) $("btnNewYearMood").addEventListener("click", toggleNewYearMood);
  if ($("btnAliceSendText")) $("btnAliceSendText").addEventListener("click", sendAliceText);
  if ($("aliceTextPrompt")) {
    $("aliceTextPrompt").addEventListener("keydown", (e) => {
      if (e.key === "Enter") sendAliceText();
    });
  }

  async function sendMusicCmd(payload, toastOk) {
    try {
      const result = await api("/api/music/command", "POST", payload);
      if (result.ok === false) throw new Error("Не удалось передать команду приложению");
      if (toastOk) showToast(toastOk);
    } catch (e) {
      showToast("Ошибка Яндекс Музыки: " + e.message, true);
    }
  }
  if ($("btnQuickMusic")) {
    $("btnQuickMusic").addEventListener("click", () => {
      const m = state?.music || {};
      if (m.playing || m.paused || m.buffering) {
        if (m.sourceType === "soundcloud") {
          api("/api/music/soundcloud/command", "POST", { action: "play_pause" })
            .catch((e) => showToast("Ошибка SoundCloud: " + e.message, true));
        } else if (m.sourceType === "spotify" || (currentMusicProvider && currentMusicProvider.startsWith("plugin:"))) {
          api("/api/music/control", "POST", { action: "play_pause" })
            .catch((e) => showToast("Ошибка музыки: " + e.message, true));
        } else {
          sendMusicCmd({ cmd: "music_action", action: "PLAY_PAUSE" });
        }
      } else if (currentMusicProvider === "radio") {
        api("/api/radio/command", "POST", { action: "play" })
          .then(() => showToast("Включаем радио..."))
          .catch((e) => showToast("Ошибка радио: " + e.message, true));
      } else if (currentMusicProvider === "soundcloud") {
        api("/api/music/soundcloud/command", "POST", { action: "play_wave" })
          .then(() => showToast("Включаем SoundCloud..."))
          .catch((e) => showToast("Ошибка SoundCloud: " + e.message, true));
      } else if (currentMusicProvider === "spotify" || (currentMusicProvider && currentMusicProvider.startsWith("plugin:"))) {
        api("/api/music/control", "POST", { action: "play", service: currentMusicProvider })
          .then(() => showToast("Включаем музыку..."))
          .catch((e) => showToast("Ошибка музыки: " + e.message, true));
      } else {
        sendMusicCmd({ cmd: "play_my_wave", mood: "any", openUi: false }, "Запускаем Мою волну...");
      }
    });
  }
  if ($("btnLaunchMusic")) $("btnLaunchMusic").addEventListener("click", () => sendMusicCmd({ cmd: "launch_music" }, "Открываем Яндекс Музыку на ТВ"));
  if ($("btnMusicWave")) $("btnMusicWave").addEventListener("click", () => sendMusicCmd({ cmd: "play_my_wave", mood: "any", openUi: false }, "Запускаем Мою волну..."));
  [
    ["btnWaveEnergetic", "energetic", "Бодрая"],
    ["btnWaveJoy", "fun", "Весёлая"],
    ["btnWaveCalm", "calm", "Спокойная"],
    ["btnWaveSad", "sad", "Грустная"]
  ].forEach(([id, mood, label]) => {
    if ($(id)) $(id).addEventListener("click", () => sendMusicCmd({ cmd: "play_my_wave", mood, openUi: false }, `Запускаем волну: ${label}...`));
  });
  if ($("btnMusicPrev")) $("btnMusicPrev").addEventListener("click", () => sendMusicCmd({ cmd: "music_action", action: "PREV" }));
  if ($("btnMusicPlayPause")) $("btnMusicPlayPause").addEventListener("click", () => sendMusicCmd({ cmd: "music_action", action: "PLAY_PAUSE" }));
  if ($("btnMusicNext")) $("btnMusicNext").addEventListener("click", () => sendMusicCmd({ cmd: "music_action", action: "NEXT" }));
  if ($("btnMusicLike")) $("btnMusicLike").addEventListener("click", () => sendMusicCmd({ cmd: "music_action", action: "LIKE" }));
  if ($("btnMusicShuffle")) $("btnMusicShuffle").addEventListener("click", () => sendMusicCmd({ cmd: "music_action", action: "SHUFFLE" }));
  if ($("btnMusicLikedList")) $("btnMusicLikedList").addEventListener("click", () => sendMusicCmd({ cmd: "music_action", action: "PLAY_LIKED" }, "Включаем «Мне нравится»..."));

  function searchAndPlayMusic() {
    const inp = $("musicSearchInput");
    if (!inp) return;
    const q = inp.value.trim();
    if (!q) return;
    inp.value = "";
    sendMusicCmd({ cmd: "play_query", query: q, openUi: false }, `Включаем: ${q}`);
  }
  if ($("btnMusicSearch")) $("btnMusicSearch").addEventListener("click", searchAndPlayMusic);
  if ($("musicSearchInput")) {
    $("musicSearchInput").addEventListener("keydown", (e) => {
      if (e.key === "Enter") searchAndPlayMusic();
    });
  }
  if ($("btnPushMusicOAuth")) {
    $("btnPushMusicOAuth").addEventListener("click", async () => {
      const inp = $("musicOAuthInput");
      const tok = inp ? inp.value.trim() : "";
      if (!tok) return;
      await sendMusicCmd({ cmd: "music_oauth", token: tok, autoPlay: true }, "Токен передан плееру");
      if (inp) inp.value = "";
    });
  }

  if ($("btnQuickMute")) {
    $("btnQuickMute").addEventListener("click", async () => {
      if (ws && ws.readyState === 1) {
        ws.send(JSON.stringify({ cmd: "mute_toggle" }));
      } else {
        try {
          const nextMute = !(state?.config?.audio?.micMuted);
          const next = await api("/api/config", "POST", { audio: { micMuted: nextMute } });
          applyTelemetry(next, false);
        } catch (e) {
          showToast("Ошибка: " + e.message, true);
        }
      }
    });
  }

  if ($("btnQuickBt")) {
    $("btnQuickBt").addEventListener("click", async () => {
      try {
        const res = await api("/api/bluetooth/toggle", "POST");
        if (res.enabled) {
          showToast(res.discoverable ? "Выберите станцию в настройках Bluetooth телефона" : "Bluetooth включён");
        } else {
          showToast("Bluetooth для музыки выключен. Пульт по-прежнему работает.");
        }
      } catch (e) {
        showToast("Ошибка Bluetooth: " + e.message, true);
      }
    });
  }

  if ($("btnResetAudioTrim")) {
    $("btnResetAudioTrim").addEventListener("click", async () => {
      try {
        clearTimeout(ampVolTimer);
        ampVolTimer = null;
        ampVolSeq++;
        ampVolPendingUntil = 0;
        const next = await api("/api/config", "POST", {
          audio: { wooferTrim: 0, tweetersTrim: 0, headphoneTrim: 0 }
        });
        applyTelemetry(next, false);
        showToast("Баланс громкости сброшен (0.0 дБ)");
      } catch (e) {
        showToast("Ошибка сброса баланса: " + e.message, true);
      }
    });
  }

  // Speaker diagnostic tones
  async function playTone(freq, duration, sweep, label) {
    const stat = $("toneStatusText");
    if (stat) stat.textContent = `Воспроизведение: ${label}...`;
    try {
      await api("/api/audio/test_tone", "POST", { freq, duration, sweep: !!sweep });
      showToast(`Тест: ${label}`);
      if (stat) setTimeout(() => { if (stat.textContent && stat.textContent.includes(label)) stat.textContent = ""; }, duration + 500);
    } catch (e) {
      showToast("Ошибка теста тона: " + e.message, true);
      if (stat) stat.textContent = "Ошибка воспроизведения";
    }
  }

  if ($("btnTestSub")) $("btnTestSub").addEventListener("click", () => playTone(60, 900, false, "Сабвуфер 60 Гц"));
  if ($("btnTestSpeech")) $("btnTestSpeech").addEventListener("click", () => playTone(1000, 700, false, "Голосовой СЧ 1000 Гц"));
  if ($("btnTestHigh")) $("btnTestHigh").addEventListener("click", () => playTone(8000, 700, false, "ВЧ Твитеры 8000 Гц"));
  if ($("btnTestSweep")) $("btnTestSweep").addEventListener("click", () => playTone(1000, 1600, true, "Свип-тон 20-15k Гц"));
  if ($("btnTestChime")) {
    $("btnTestChime").addEventListener("click", async () => {
      try {
        await api("/api/assistant/trigger", "POST", { reason: "test_chime" });
        showToast("Воспроизведён звуковой гонг Алисы");
      } catch (e) {
        showToast("Ошибка: " + e.message, true);
      }
    });
  }

  // LED Screen text & pixel test
  function hexToRgb(hex) {
    let c = (hex || "#ffffff").replace("#", "");
    if (c.length === 3) c = c[0] + c[0] + c[1] + c[1] + c[2] + c[2];
    const num = parseInt(c, 16) || 0xffffff;
    return { r: (num >> 16) & 255, g: (num >> 8) & 255, b: num & 255 };
  }

  if ($("btnFlashScreenText")) {
    $("btnFlashScreenText").addEventListener("click", async () => {
      const txt = $("scrText")?.value.trim() || "OPEN STATION";
      const rgb = hexToRgb($("scrColor")?.value || "#ffffff");
      try {
        await api("/api/screen/text", "POST", { text: txt, durationMs: 4500, r: rgb.r, g: rgb.g, b: rgb.b });
        showToast(`Текст «${txt}» отправлен на экран станции`);
      } catch (e) {
        showToast("Ошибка экрана: " + e.message, true);
      }
    });
  }

  if ($("btnScreenPixelTest")) {
    $("btnScreenPixelTest").addEventListener("click", async () => {
      try {
        await api("/api/screen/text", "POST", { text: "█████████████████████████", durationMs: 3500, r: 255, g: 255, b: 255 });
        showToast("Тест матричных светодиодов запущен (3.5 сек)");
      } catch (e) {
        showToast("Ошибка теста: " + e.message, true);
      }
    });
  }

  if ($("btnRecoverAudio")) {
    $("btnRecoverAudio").addEventListener("click", async () => {
      const btn = $("btnRecoverAudio");
      btn.disabled = true;
      try {
        await api("/api/audio/recover", "POST", {});
        showToast("Аудиослужба перезапущена — переподключаем микрофон");
        applyTelemetry(await api("/api/status"), false);
        setTimeout(async () => {
          try { applyTelemetry(await api("/api/status"), false); } catch {}
        }, 1200);
      } catch (e) {
        showToast("Ошибка перезапуска аудиослужбы: " + e.message, true);
      } finally {
        btn.disabled = false;
      }
    });
  }

  if ($("btnSwitchDirectAlsa")) {
    $("btnSwitchDirectAlsa").addEventListener("click", async () => {
      const btn = $("btnSwitchDirectAlsa");
      btn.disabled = true;
      try {
        const next = await api("/api/config", "POST", { audio: { captureMode: "alsa_16ch" } });
        if ($("captureMode")) $("captureMode").value = "alsa_16ch";
        applyTelemetry(next, false);
        showToast("Включён прямой захват ALSA 16ch");
        setTimeout(async () => {
          try { applyTelemetry(await api("/api/status"), false); } catch {}
        }, 1000);
      } catch (e) {
        showToast("Ошибка переключения на ALSA: " + e.message, true);
      } finally {
        btn.disabled = false;
      }
    });
  }

  // Bootanimation actions
  async function setBootanimBusy(busy) {
    bootanimBusy = busy;
    applyBootanimState(state?.bootanim || {});
  }

  if ($("btnBootanimOta")) {
    $("btnBootanimOta").addEventListener("click", async () => {
      setBootanimBusy(true);
      try {
        const r = await api("/api/bootanim/install_ota", "POST", {});
        if (state) {
          state.bootanim = r.bootanim || state.bootanim;
          if (r.ota) state.ota = r.ota;
        }
        applyBootanimState(r.bootanim || {});
        if (r.ota) applyOtaState(r.ota, state?.firmwareVersion);
        showToast(r.message || "Фирменная заставка установлена!");
      } catch (e) {
        showToast("Ошибка: " + e.message, true);
      } finally {
        setBootanimBusy(false);
      }
    });
  }

  if ($("btnBootanimUpload") && $("bootanimFileInput")) {
    $("btnBootanimUpload").addEventListener("click", () => {
      $("bootanimFileInput").value = "";
      $("bootanimFileInput").click();
    });
    $("bootanimFileInput").addEventListener("change", async () => {
      const file = $("bootanimFileInput").files && $("bootanimFileInput").files[0];
      if (!file) return;
      if (file.size > 24 * 1024 * 1024) {
        showToast("Файл слишком большой (максимум 24 МБ)", true);
        return;
      }
      setBootanimBusy(true);
      showToast("Загрузка заставки на станцию...");
      try {
        const headers = { "Content-Type": "application/zip" };
        const res = await fetch("/api/bootanim/upload", {
          method: "POST",
          headers,
          body: file
        });
        let data = null;
        try { data = await res.json(); } catch {}
        if (!res.ok || (data && data.ok === false)) {
          throw new Error((data && (data.message || data.error)) || `HTTP ${res.status}`);
        }
        if (state && data?.bootanim) state.bootanim = data.bootanim;
        applyBootanimState(data?.bootanim || {});
        showToast(data?.message || "Своя заставка установлена!");
      } catch (e) {
        showToast("Не удалось установить заставку: " + e.message, true);
      } finally {
        setBootanimBusy(false);
      }
    });
  }

  if ($("btnBootanimRestore")) {
    $("btnBootanimRestore").addEventListener("click", async () => {
      setBootanimBusy(true);
      try {
        const r = await api("/api/bootanim/restore", "POST", {});
        if (state && r.bootanim) state.bootanim = r.bootanim;
        applyBootanimState(r.bootanim || {});
        showToast(r.message || "Оригинальная заставка восстановлена");
      } catch (e) {
        showToast("Ошибка: " + e.message, true);
      } finally {
        setBootanimBusy(false);
      }
    });
  }

  if ($("btnBootanimPreview")) {
    $("btnBootanimPreview").addEventListener("click", async () => {
      try {
        const r = await api("/api/bootanim/preview", "POST", {});
        showToast(r.message || "Предпросмотр запущен на экране ТВ");
      } catch (e) {
        showToast("Ошибка предпросмотра: " + e.message, true);
      }
    });
  }

  // Remote D-pad & CEC & Text
  const CEC_LABELS = {
    wakeup: "Включение ТВ",
    standby: "Команда выключения отправлена телевизору",
    volume_up: "ТВ громче",
    volume_down: "ТВ тише"
  };
  document.querySelectorAll("[data-key]").forEach((btn) => {
    btn.addEventListener("click", () => {
      if (ws && ws.readyState === 1) ws.send(JSON.stringify({ cmd: "key", action: btn.dataset.key }));
      else api("/api/remote/key", "POST", { action: btn.dataset.key }).catch(() => {});
    });
  });
  document.querySelectorAll("[data-cec]").forEach((btn) => {
    btn.addEventListener("click", async () => {
      try {
        await api("/api/remote/cec", "POST", { cmd: btn.dataset.cec });
        showToast(CEC_LABELS[btn.dataset.cec] || "Команда отправлена ТВ");
      } catch (e) { showToast("Ошибка управления ТВ: " + e.message, true); }
    });
  });
  if ($("btnSendRemoteText")) {
    $("btnSendRemoteText").addEventListener("click", async () => {
      const inp = $("remoteTextInput");
      const val = inp ? inp.value : "";
      if (!val) return;
      try {
        await api("/api/remote/text", "POST", { text: val });
        if (inp) inp.value = "";
        showToast("Текст отправлен на ТВ");
      } catch (e) { showToast("Ошибка отправки текста: " + e.message, true); }
    });
  }
  if ($("remoteTextInput")) {
    $("remoteTextInput").addEventListener("keydown", (e) => {
      if (e.key === "Enter" && $("btnSendRemoteText")) $("btnSendRemoteText").click();
    });
  }

  async function loadApps() {
    const grid = $("appsGrid");
    if (!grid) return;
    try {
      const d = await api("/api/apps");
      grid.innerHTML = "";
      const list = d.apps || [];
      if (!list.length) {
        grid.textContent = "Нет приложений";
        return;
      }
      list.forEach((a) => {
        const tile = document.createElement("button");
        tile.className = "app-tile";
        const nm = document.createElement("div");
        nm.className = "name";
        nm.textContent = a.label || a.package;
        tile.appendChild(nm);
        tile.addEventListener("click", () => {
          api("/api/apps/launch", "POST", { package: a.package })
            .then(() => showToast("Запуск: " + (a.label || a.package)))
            .catch(() => {});
        });
        grid.appendChild(tile);
      });
    } catch {
      grid.textContent = "Не удалось загрузить список приложений";
    }
  }
  if ($("btnRefreshApps")) $("btnRefreshApps").addEventListener("click", loadApps);

  // Touchpad Mode & Mouse Control (via WS / /api/remote/mouse)
  function setRemoteInputMode(mode) {
    const useTouch = mode === "touchpad";
    document.querySelectorAll("#remoteInputMode .seg").forEach((b) => {
      b.classList.toggle("active", b.dataset.rmode === (useTouch ? "touchpad" : "dpad"));
    });
    if ($("remoteDpadWrap")) $("remoteDpadWrap").style.display = useTouch ? "none" : "block";
    if ($("remoteTouchpadWrap")) $("remoteTouchpadWrap").style.display = useTouch ? "block" : "none";
    try { localStorage.setItem("os_remote_mode", useTouch ? "touchpad" : "dpad"); } catch {}
  }

  document.querySelectorAll("#remoteInputMode .seg").forEach((btn) => {
    btn.addEventListener("click", () => setRemoteInputMode(btn.dataset.rmode));
  });
  try {
    const savedMode = localStorage.getItem("os_remote_mode");
    if (savedMode === "touchpad") setRemoteInputMode("touchpad");
  } catch {}

  function sendMouseMove(dx, dy) {
    if (!dx && !dy) return;
    if (ws && ws.readyState === 1) {
      ws.send(JSON.stringify({ cmd: "mouse_move", dx, dy }));
    } else {
      api("/api/remote/mouse", "POST", { dx, dy }).catch(() => {});
    }
  }

  function sendMouseClick(button = 0, count = 1) {
    if (ws && ws.readyState === 1) {
      ws.send(JSON.stringify({ cmd: "mouse_click", button, count }));
    } else {
      api("/api/remote/mouse", "POST", { click: true, button, count }).catch(() => {});
    }
  }

  function sendMouseScroll(dy) {
    if (!dy) return;
    if (ws && ws.readyState === 1) {
      ws.send(JSON.stringify({ cmd: "mouse_scroll", dy }));
    } else {
      api("/api/remote/mouse", "POST", { scroll: dy }).catch(() => {});
    }
  }

  if ($("touchSensitivity")) {
    $("touchSensitivity").addEventListener("input", () => {
      if ($("lblTouchSens")) $("lblTouchSens").textContent = parseFloat($("touchSensitivity").value).toFixed(1) + "×";
    });
  }
  if ($("btnMouseLeft")) $("btnMouseLeft").addEventListener("click", () => sendMouseClick(0, 1));
  if ($("btnMouseDouble")) $("btnMouseDouble").addEventListener("click", () => sendMouseClick(0, 2));
  if ($("btnMouseRight")) $("btnMouseRight").addEventListener("click", () => sendMouseClick(1, 1));
  if ($("btnScrollUp")) $("btnScrollUp").addEventListener("click", () => sendMouseScroll(2));
  if ($("btnScrollDown")) $("btnScrollDown").addEventListener("click", () => sendMouseScroll(-2));

  if ($("touchpadSurface")) {
    const pad = $("touchpadSurface");
    const badge = $("touchpadStateBadge");
    const pointers = new Map();
    let accDx = 0;
    let accDy = 0;
    let accScroll = 0;
    let rafId = 0;
    let gestureStartMs = 0;
    let maxPointers = 0;
    let totalTravel = 0;

    function flushMouse() {
      rafId = 0;
      const dx = Math.trunc(accDx);
      const dy = Math.trunc(accDy);
      if (dx !== 0 || dy !== 0) {
        accDx -= dx;
        accDy -= dy;
        sendMouseMove(dx, dy);
      }
      const sc = Math.trunc(accScroll);
      if (sc !== 0) {
        accScroll -= sc;
        sendMouseScroll(sc);
      }
    }

    function scheduleFlush() {
      if (!rafId) rafId = requestAnimationFrame(flushMouse);
    }

    pad.addEventListener("pointerdown", (e) => {
      if (e.button === 2) {
        e.preventDefault();
        sendMouseClick(1, 1);
        return;
      }
      e.preventDefault();
      try { pad.setPointerCapture(e.pointerId); } catch {}
      if (pointers.size === 0) {
        gestureStartMs = performance.now();
        maxPointers = 1;
        totalTravel = 0;
      }
      pointers.set(e.pointerId, { x: e.clientX, y: e.clientY });
      maxPointers = Math.max(maxPointers, pointers.size);
      pad.classList.add("active");
      if (badge) badge.textContent = pointers.size >= 2 ? "Скролл / ПКМ" : "Курсор";
    });

    pad.addEventListener("pointermove", (e) => {
      const prev = pointers.get(e.pointerId);
      if (!prev) return;
      const rawDx = e.clientX - prev.x;
      const rawDy = e.clientY - prev.y;
      prev.x = e.clientX;
      prev.y = e.clientY;
      totalTravel += Math.hypot(rawDx, rawDy);

      const sens = $("touchSensitivity") ? parseFloat($("touchSensitivity").value) || 1.5 : 1.5;
      if (pointers.size >= 2) {
        accScroll += (-rawDy * sens) / 22;
      } else {
        const gain = sens * 1.45;
        accDx += rawDx * gain;
        accDy += rawDy * gain;
      }
      scheduleFlush();
    });

    function onPointerEnd(e) {
      if (!pointers.has(e.pointerId)) return;
      pointers.delete(e.pointerId);
      try { pad.releasePointerCapture(e.pointerId); } catch {}
      if (pointers.size === 0) {
        pad.classList.remove("active");
        if (badge) badge.textContent = "Готов";
        const elapsed = performance.now() - gestureStartMs;
        if (totalTravel < 8 && elapsed < 260) {
          sendMouseClick(maxPointers >= 2 ? 1 : 0, 1);
        }
        maxPointers = 0;
      }
    }

    pad.addEventListener("pointerup", onPointerEnd);
    pad.addEventListener("pointercancel", onPointerEnd);
    pad.addEventListener("contextmenu", (e) => e.preventDefault());
    pad.addEventListener("wheel", (e) => {
      e.preventDefault();
      sendMouseScroll(e.deltaY < 0 ? 1 : -1);
    }, { passive: false });
  }

  // APK Installer (drag & drop + progress via /api/apps/install)
  let apkInstalling = false;
  function uploadAndInstallApk(file) {
    if (!file) return;
    if (apkInstalling) {
      showToast("Установка APK уже выполняется...", true);
      return;
    }
    if (!/\.apk$/i.test(file.name || "")) {
      showToast("Выберите файл с расширением .apk", true);
      return;
    }
    if (file.size > 160 * 1024 * 1024) {
      showToast("APK слишком большой (максимум 160 МБ)", true);
      return;
    }

    apkInstalling = true;
    const progWrap = $("apkProgressWrap");
    const progFill = $("apkProgressFill");
    const progLbl = $("apkProgressLabel");
    const statusBox = $("apkInstallStatus");
    if (progWrap) progWrap.style.display = "block";
    if (progFill) progFill.style.width = "0%";
    if (progLbl) progLbl.textContent = `Загрузка ${file.name}: 0%`;
    if (statusBox) {
      statusBox.style.display = "block";
      statusBox.className = "status-banner live";
      statusBox.textContent = `Передача ${file.name} на станцию...`;
    }

    const xhr = new XMLHttpRequest();
    xhr.open("POST", "/api/apps/install", true);
    xhr.timeout = 120000;
    xhr.setRequestHeader("Content-Type", "application/vnd.android.package-archive");

    xhr.upload.onprogress = (ev) => {
      if (!ev.lengthComputable) return;
      const pct = Math.min(100, Math.round((ev.loaded / ev.total) * 100));
      if (progFill) progFill.style.width = `${pct}%`;
      if (progLbl) {
        progLbl.textContent = pct >= 100
          ? "Файл передан — выполняется установка на станции..."
          : `Загрузка ${file.name}: ${pct}%`;
      }
    };

    xhr.onload = () => {
      apkInstalling = false;
      let resp = {};
      try { resp = JSON.parse(xhr.responseText || "{}"); } catch {}
      const ok = xhr.status >= 200 && xhr.status < 300 && resp.ok !== false;
      if (progFill) progFill.style.width = ok ? "100%" : "0%";
      if (statusBox) {
        statusBox.className = "status-banner " + (ok ? "ok" : "err");
        if (ok) {
          setSpriteText(statusBox, "check", `Приложение ${file.name} установлено${resp.output ? ": " + resp.output.trim() : ""}`);
        } else {
          statusBox.textContent = `Ошибка установки: ${resp.output || resp.error || "HTTP " + xhr.status}`;
        }
      }
      showToast(ok ? `${file.name} установлено!` : "Не удалось установить APK", !ok, ok ? "check" : "cross");
      if (ok) loadApps();
    };

    xhr.onerror = xhr.ontimeout = () => {
      apkInstalling = false;
      if (statusBox) {
        statusBox.className = "status-banner err";
        statusBox.textContent = "Ошибка передачи APK или превышен таймаут ожидания";
      }
      showToast("Ошибка передачи APK на станцию", true);
    };

    xhr.send(file);
  }

  if ($("btnChooseApk") && $("apkFileInput")) {
    $("btnChooseApk").addEventListener("click", (e) => {
      e.stopPropagation();
      $("apkFileInput").value = "";
      $("apkFileInput").click();
    });
  }
  if ($("apkDropzone") && $("apkFileInput")) {
    $("apkDropzone").addEventListener("click", () => {
      $("apkFileInput").value = "";
      $("apkFileInput").click();
    });
    $("apkDropzone").addEventListener("dragover", (e) => {
      e.preventDefault();
      $("apkDropzone").classList.add("dragover");
    });
    $("apkDropzone").addEventListener("dragleave", () => {
      $("apkDropzone").classList.remove("dragover");
    });
    $("apkDropzone").addEventListener("drop", (e) => {
      e.preventDefault();
      $("apkDropzone").classList.remove("dragover");
      const file = e.dataTransfer?.files?.[0];
      if (file) uploadAndInstallApk(file);
    });
    $("apkFileInput").addEventListener("change", () => {
      const file = $("apkFileInput").files?.[0];
      if (file) uploadAndInstallApk(file);
    });
  }

  // BLE Remote Pair / Find, Matrix Recovery, Startup Show
  async function triggerPairRemote(force = true) {
    try {
      const r = await api("/api/remote/pair", "POST", { force });
      showToast(r.ok !== false ? "Запущен автопоиск штатного BLE-пульта YNDX..." : (r.error || "Не удалось запустить поиск"), r.ok === false);
    } catch (e) { showToast("Ошибка BLE-поиска: " + e.message, true); }
  }
  async function triggerForgetRemote() {
    try {
      const r = await api("/api/remote/forget", "POST", {});
      showToast(r.ok !== false ? "Память пультов очищена — удерживайте «Домой» и «−» на пульте" : (r.error || "Не удалось очистить сопряжение"), r.ok === false);
    } catch (e) { showToast("Ошибка сброса пульта: " + e.message, true); }
  }
  async function triggerFindRemote() {
    try {
      const r = await api("/api/remote/find", "POST", {});
      showToast(r.ok !== false ? "Отправлен звуковой сигнал поиска на BLE-пульт" : (r.error || "Пульт не подключён"), r.ok === false);
    } catch (e) { showToast("Ошибка поиска пульта: " + e.message, true); }
  }
  if ($("btnPairBleRemote")) $("btnPairBleRemote").addEventListener("click", () => triggerPairRemote(true));
  if ($("btnWizPairBle")) $("btnWizPairBle").addEventListener("click", () => triggerPairRemote(true));
  if ($("btnForgetBleRemote")) $("btnForgetBleRemote").addEventListener("click", triggerForgetRemote);
  if ($("btnWizForgetBle")) $("btnWizForgetBle").addEventListener("click", triggerForgetRemote);
  if ($("btnFindBleRemote")) $("btnFindBleRemote").addEventListener("click", triggerFindRemote);
  if ($("btnWizFindBle")) $("btnWizFindBle").addEventListener("click", triggerFindRemote);
  if ($("btnRemoteBtToggle")) $("btnRemoteBtToggle").addEventListener("click", () => $("btnQuickBt")?.click());

  if ($("btnRecoverScreen")) {
    $("btnRecoverScreen").addEventListener("click", async () => {
      try {
        const r = await api("/api/leds/recover", "POST", {});
        showToast(`Экранчик (fb5) переинициализирован (всего восстановлений: ${r.recoveries ?? 1})`);
      } catch (e) { showToast("Ошибка восстановления fb5: " + e.message, true); }
    });
  }
  if ($("btnStartupShow")) {
    $("btnStartupShow").addEventListener("click", async () => {
      try {
        await api("/api/system/startup_show", "POST", {});
        showToast("Запущено стартовое свето-звуковое шоу!");
      } catch (e) { showToast("Ошибка запуска шоу: " + e.message, true); }
    });
  }
  if ($("btnActivateIme")) {
    $("btnActivateIme").addEventListener("click", async () => {
      try {
        const r = await api("/api/system/ime", "POST", {});
        if (r && r.ok) {
          showToast("Клавиатура OpenStation включена и активна на ТВ");
        } else {
          showToast("Не удалось найти OpenStationIME — проверьте OTA-обновление", true);
        }
      } catch (e) { showToast("Ошибка активации клавиатуры: " + e.message, true); }
    });
  }

  function stopHttpFallbackPoll() {
    clearInterval(httpPollTimer);
    httpPollTimer = null;
  }

  function startHttpFallbackPoll() {
    if (httpPollTimer) return;
    httpPollTimer = setInterval(async () => {
      if (document.hidden) return;
      if (ws && ws.readyState === 1 && (Date.now() - lastWsMsgAt) < 12000) {
        stopHttpFallbackPoll();
        return;
      }
      try {
        const s = await api("/api/status");
        setConn(true);
        applyTelemetry(s, state === null);
      } catch {}
    }, 3500);
  }

  function renderSearchSources(result) {
    const box = $("searchSources");
    if (!box || !result?.ok) return;
    box.replaceChildren();
    box.hidden = false;
    const title = document.createElement("strong");
    title.textContent = "Источники поиска · " + (result.engine === "google_search" ? "Google" : "OpenAI");
    box.appendChild(title);
    const answer = document.createElement("p");
    const text = result.answer || "";
    const links = /\[([^\]]+)\]\((https?:\/\/[^\s)]+)\)/g;
    let start = 0;
    for (const match of text.matchAll(links)) {
      answer.appendChild(document.createTextNode(text.slice(start, match.index)));
      const link = document.createElement("a");
      link.textContent = match[1];
      link.href = match[2];
      link.target = "_blank";
      link.rel = "noopener noreferrer";
      answer.appendChild(link);
      start = match.index + match[0].length;
    }
    answer.appendChild(document.createTextNode(text.slice(start)));
    box.appendChild(answer);
    for (const source of result.results || []) {
      try {
        const url = new URL(source.url);
        if (!["https:", "http:"].includes(url.protocol)) continue;
        const row = document.createElement("div");
        const link = document.createElement("a");
        link.href = url.href;
        link.textContent = source.title || url.hostname;
        link.target = "_blank";
        link.rel = "noopener noreferrer";
        row.appendChild(link);
        box.appendChild(row);
      } catch {}
    }
    if (result.engine === "google_search" && result.searchSuggestionsHtml) {
      const suggestions = document.createElement("iframe");
      suggestions.title = "Предложения Google Search";
      suggestions.setAttribute("sandbox", "allow-popups allow-popups-to-escape-sandbox");
      suggestions.srcdoc = result.searchSuggestionsHtml;
      suggestions.style.cssText = "width:100%;height:160px;border:0";
      box.appendChild(suggestions);
    }
  }

  function connectWs() {
    clearTimeout(wsReconnectTimer);
    wsReconnectTimer = null;
    clearInterval(wsWatchdogTimer);
    wsWatchdogTimer = null;
    if (ws) {
      ws.onopen = null;
      ws.onclose = null;
      ws.onerror = null;
      ws.onmessage = null;
      try {
        if (ws.readyState === 0 || ws.readyState === 1) ws.close();
      } catch {}
      ws = null;
    }
    const proto = location.protocol === "https:" ? "wss://" : "ws://";
    ws = new WebSocket(proto + location.host + "/ws");
    ws.binaryType = "arraybuffer";
    ws.onopen = () => {
      lastWsMsgAt = Date.now();
      stopHttpFallbackPoll();
      api("/api/assistant/search_sources").then(renderSearchSources).catch(() => {});
    };
    ws.onerror = () => {
      try { ws?.close(); } catch {}
    };
    ws.onclose = () => {
      setConn(false);
      startHttpFallbackPoll();
      clearInterval(wsWatchdogTimer);
      wsWatchdogTimer = null;
      if (!wsReconnectTimer) {
        wsReconnectTimer = setTimeout(connectWs, 2000);
      }
    };
    wsWatchdogTimer = setInterval(() => {
      if (!document.hidden && ws && ws.readyState === 1 && lastWsMsgAt > 0 && (Date.now() - lastWsMsgAt) > 35000) {
        try { ws.close(); } catch {}
      }
    }, 10000);
    ws.onmessage = (ev) => {
      lastWsMsgAt = Date.now();
      stopHttpFallbackPoll();
      if (typeof ev.data === "string") {
        try {
          const msg = JSON.parse(ev.data);
          if (msg.type === "telemetry") {
            setConn(true);
            applyTelemetry(msg.data, state === null);
          } else if (msg.type === "alarm_fired" || msg.type === "timer_fired") {
            showToast(msg.type === "alarm_fired"
              ? `Будильник ${msg.time || ""} ${msg.label || ""}`
              : `Таймер «${msg.label || ""}» сработал`);
          } else if (msg.type === "ota") {
            if (state) state.ota = msg.data;
            applyOtaState(msg.data, state?.firmwareVersion);
            if (msg.data?.state === "up_to_date" && msg.data?.progressPct === 100 && !msg.data?.updateAvailable && otaPendingRestart) {
              otaPendingRestart = false;
              showToast("Прошивка обновлена до v" + (msg.data.installedVersion || "2.0.9"));
              if (isPostOtaValid(state) && $("wizardModal")?.style.display !== "flex") {
                openWizard(1);
              }
            }
          } else if (msg.type === "search_sources") {
            renderSearchSources(msg);
          } else if (msg.type === "assistant_event") {
            const fakeAst = Object.assign({}, state?.assistant || {}, {
              state: msg.state || "idle",
              active: !["idle", "error"].includes(msg.state || "idle"),
              lastError: msg.lastError || ""
            });
            if (state) state.assistant = fakeAst;
            applyAliceBanner(msg.state || "idle", fakeAst, state?.config?.assistant);
            updateAliceLiveBox(msg.liveUser || "", msg.liveModel || "");
            if (msg.kind === "message" && msg.text) {
              appendAliceHistoryItem(msg.role || "model", msg.text);
            } else if (msg.kind === "tool_call" && msg.text) {
              appendAliceHistoryItem("tool", msg.text);
            } else if (msg.kind === "error" && msg.text) {
              showToast("Алиса: " + msg.text, true);
            }
          } else if (msg.type === "zigbee" && msg.zigbee) {
            if (state) state.zigbee = msg.zigbee;
            applyZigbeeState(msg.zigbee);
          }
        } catch {}
      }
    };
  }

  function buildAssistantTestBody(pid, source) {
    const isOpenAi = pid === "openai";
    const key = $(source === "wiz" ? "wizApiKey" : "astApiKey")?.value.trim() || "";
    const body = {};
    if (isOpenAi) {
      if (key) body.openaiApiKey = key;
      if (source === "wiz") {
        if (state?.config?.assistant?.openaiModel) body.openaiModel = state.config.assistant.openaiModel;
      } else {
        body.openaiModel = $("astModel")?.value.trim() || $("astOpenAiModel")?.value || "";
      }
      if (providerEntry(pid).routeSupported === true && source !== "wiz") {
        const proxy = $("astOpenAiProxyHost")?.value.trim() || "";
        if (proxy) body.openaiProxyHost = proxy;
      }
    } else {
      if (key) body.geminiApiKey = key;
      body.geminiModel = (source === "wiz" ? state?.config?.assistant?.geminiModel : $("astModel")?.value.trim()) || state?.config?.assistant?.geminiModel || GEMINI_MODEL;
      const proxyEl = source === "wiz" ? $("wizProxyHost") : $("astProxyHost");
      body.geminiProxyHost = proxyEl ? proxyEl.value.trim() : "smart-auto";
    }
    return body;
  }

  async function runAssistantTest(provider, body, targetEl) {
    const pid = provider === "openai" ? "openai" : "gemini";
    const label = providerEntry(pid).label || (pid === "openai" ? "OpenAI Realtime" : "Gemini Live");
    const isBanner = !!(targetEl && targetEl.classList.contains("status-banner"));
    if (targetEl) {
      setSpriteText(targetEl, "hourglass", `Проверка связи (${label})...`);
      if (isBanner) targetEl.className = "status-banner warn";
    }
    const show = (text, cls, failed) => {
      if (targetEl) {
        setSpriteText(targetEl, failed ? "cross" : "check", text);
        if (isBanner) targetEl.className = "status-banner " + cls;
      }
      if (isBanner) showToast(text, failed, failed ? "cross" : "check");
    };
    try {
      const r = await api("/api/assistant/test", "POST", Object.assign({ provider: pid }, body || {}));
      if (r.ok) {
        show(`Связь работает (${r.latencyMs} мс)`, "ok", false);
      } else {
        show(`Ошибка${r.code ? " (" + r.code + ")" : ""}: ${r.error || "нет ответа"}`, "err", true);
      }
      return r;
    } catch (e) {
      show("Ошибка проверки: " + e.message, "err", true);
      return null;
    }
  }

  const WIZ_PROMPTS = {
    universal: "Ты — девушка, голосовая помощница Алиса на умной колонке Яндекс Станция Макс с открытой прошивкой OpenStation Max (полный root-доступ и живой доступ в интернет). Отвечай по-русски живо, дружелюбно, естественно и кратко (1-3 предложения, если не просят подробнее). Обязательно используй локальные инструменты: web_search, get_weather, fetch_url, set_volume, set_eq_preset, set_audio_route, set_led_ring, manage_timer, tv_hdmi_cec, remote_control, music_control и manage_apps.",
    concise: "Ты — голосовой ассистент Алиса на Станции Макс. Отвечай максимально кратко и по делу на русском языке (1-2 предложения), сразу выполняй команды управления музыкой, громкостью, ТВ, подсветкой и поиском через доступные инструменты.",
    witty: "Ты — весёлая и остроумная Алиса на Станции Макс. Общайся по-русски тепло, живо и иногда с лёгкой шуткой, оставаясь полезной и используя все встроенные инструменты колонки для музыки, погоды, ТВ и умного дома."
  };
  function matchPromptPresetKey(prompt) {
    const p = (prompt || "").trim();
    if (!p) return "";
    for (const [k, v] of Object.entries(WIZ_PROMPTS)) {
      if (p === v) return k;
    }
    if (
      p.startsWith("Ты — девушка, голосовая помощница ") ||
      p.includes("с открытой прошивкой OpenStation Max (полный root-доступ и живой доступ в интернет)")
    ) {
      return "universal";
    }
    if (p.includes("Отвечай максимально кратко и по делу на русском языке (1-2 предложения)")) {
      return "concise";
    }
    if (p.includes("иногда с лёгкой шуткой, оставаясь полезной")) {
      return "witty";
    }
    return "";
  }
  function syncPromptPresetButtons(prompt) {
    const key = matchPromptPresetKey(prompt);
    document.querySelectorAll("#wizPromptPresets .seg, #astPromptPresets .seg").forEach((b) => {
      b.classList.toggle("active", b.dataset.preset === key);
    });
  }

  const WIZ_TOTAL_STEPS = 7;
  const WIZ_PALETTES = [
    [[56, 189, 248], [16, 185, 129]],
    [[34, 211, 238], [59, 130, 246]],
    [[99, 102, 241], [245, 158, 11]],
    [[139, 92, 246], [232, 198, 134]],
    [[236, 72, 153], [59, 130, 246]],
    [[0, 212, 255], [16, 185, 129]],
    [[16, 185, 129], [251, 191, 36]]
  ];
  const wizWaveBars = new Float32Array(22);
  let wizAuroraMix = [56, 189, 248, 16, 185, 129];

  function hexToRgbTuple(hex) {
    const m = /^#?([0-9a-f]{6})$/i.exec((hex || "").trim());
    if (!m) return [0, 212, 255];
    const v = parseInt(m[1], 16);
    return [(v >> 16) & 255, (v >> 8) & 255, v & 255];
  }

  function spawnWizConfetti() {
    const cols = ["#e8c686", "#38bdf8", "#10b981", "#ec4899", "#a78bfa", "#ffffff"];
    wizConfetti = Array.from({ length: 44 }, () => ({
      x: 0.15 + Math.random() * 0.70,
      y: 0.20 + Math.random() * 0.25,
      vx: (Math.random() - 0.5) * 0.012,
      vy: -0.008 - Math.random() * 0.010,
      size: 3 + Math.random() * 4,
      rot: Math.random() * Math.PI * 2,
      vr: (Math.random() - 0.5) * 0.18,
      color: cols[(Math.random() * cols.length) | 0],
      alpha: 1
    }));
  }

  function ensureCanvasSize(canvas) {
    if (!canvas) return null;
    const rect = canvas.getBoundingClientRect();
    if (!rect.width || !rect.height) return null;
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    const w = Math.max(1, Math.round(rect.width * dpr));
    const h = Math.max(1, Math.round(rect.height * dpr));
    if (canvas.width !== w || canvas.height !== h) {
      canvas.width = w;
      canvas.height = h;
    }
    return { w, h, dpr };
  }

  function drawWizAurora(t) {
    const c = $("wizAuroraCanvas");
    const dim = ensureCanvasSize(c);
    if (!dim) return;
    const ctx = c.getContext("2d");
    const { w, h } = dim;
    ctx.clearRect(0, 0, w, h);

    const tgt = WIZ_PALETTES[Math.max(0, Math.min(WIZ_TOTAL_STEPS - 1, wizStep - 1))];
    const tr = [tgt[0][0], tgt[0][1], tgt[0][2], tgt[1][0], tgt[1][1], tgt[1][2]];
    for (let i = 0; i < 6; i++) wizAuroraMix[i] += (tr[i] - wizAuroraMix[i]) * 0.08;

    const c1 = `rgba(${wizAuroraMix[0] | 0},${wizAuroraMix[1] | 0},${wizAuroraMix[2] | 0},0.22)`;
    const c2 = `rgba(${wizAuroraMix[3] | 0},${wizAuroraMix[4] | 0},${wizAuroraMix[5] | 0},0.18)`;

    const x1 = w * (0.28 + Math.sin(t * 0.45) * 0.16);
    const y1 = h * (0.22 + Math.cos(t * 0.35) * 0.12);
    const g1 = ctx.createRadialGradient(x1, y1, 0, x1, y1, Math.max(w, h) * 0.55);
    g1.addColorStop(0, c1);
    g1.addColorStop(1, "rgba(0,0,0,0)");
    ctx.fillStyle = g1;
    ctx.fillRect(0, 0, w, h);

    const x2 = w * (0.76 + Math.cos(t * 0.38) * 0.14);
    const y2 = h * (0.78 + Math.sin(t * 0.42) * 0.14);
    const g2 = ctx.createRadialGradient(x2, y2, 0, x2, y2, Math.max(w, h) * 0.52);
    g2.addColorStop(0, c2);
    g2.addColorStop(1, "rgba(0,0,0,0)");
    ctx.fillStyle = g2;
    ctx.fillRect(0, 0, w, h);

    if (wizConfetti.length) {
      for (const p of wizConfetti) {
        p.x += p.vx;
        p.y += p.vy;
        p.vy += 0.00035;
        p.rot += p.vr;
        p.alpha -= 0.007;
        if (p.alpha <= 0) continue;
        ctx.save();
        ctx.translate(p.x * w, p.y * h);
        ctx.rotate(p.rot);
        ctx.globalAlpha = Math.max(0, p.alpha);
        ctx.fillStyle = p.color;
        ctx.fillRect(-p.size * 0.6, -p.size * 0.35, p.size * 1.2, p.size * 0.7);
        ctx.restore();
      }
      wizConfetti = wizConfetti.filter((p) => p.alpha > 0);
    }
  }

  function drawWizOrb(t) {
    const c = $("wizOrbCanvas");
    if (!c) return;
    const ctx = c.getContext("2d");
    const w = c.width, h = c.height, cx = w * 0.5, cy = h * 0.5;
    ctx.clearRect(0, 0, w, h);

    const astState = state?.assistant?.state || "idle";
    const rms = Number(state?.audio?.engine?.monoRms || 0);
    const amp = Math.min(1, rms / 1800);
    const R = w * (0.44 + amp * 0.03);

    // 1. Glossy 3D obsidian carbon sphere body
    const bodyGrad = ctx.createRadialGradient(
      cx - R * 0.34, cy - R * 0.36, R * 0.04,
      cx, cy, R
    );
    bodyGrad.addColorStop(0, "rgba(46, 48, 56, 0.98)");
    bodyGrad.addColorStop(0.45, "rgba(12, 13, 17, 0.99)");
    bodyGrad.addColorStop(1, "rgba(2, 2, 4, 1)");
    ctx.fillStyle = bodyGrad;
    ctx.beginPath();
    ctx.arc(cx, cy, R, 0, Math.PI * 2);
    ctx.fill();

    // Subtle metallic studio rim
    ctx.strokeStyle = astState === "listening" ? "rgba(186, 230, 253, 0.55)"
      : astState === "speaking" ? "rgba(224, 231, 255, 0.55)"
      : astState === "thinking" ? "rgba(253, 230, 138, 0.50)"
      : "rgba(255, 255, 255, 0.16)";
    ctx.lineWidth = Math.max(1, w * 0.015);
    ctx.beginPath();
    ctx.arc(cx, cy, R - 0.5, 0, Math.PI * 2);
    ctx.stroke();

    // 2. Curved 3D Spherical Halftone Dot Matrix + sweeping specular lobes
    const N = 6;
    const thetaMax = 1.02;
    const invSinMax = 1 / Math.sin(thetaMax);
    const maxEnv = 0.87;
    const tW = t * (astState === "thinking" ? 2.6 : astState === "idle" ? 0.95 : 1.7);
    const l1x = Math.cos(tW) * 0.48, l1y = Math.sin(tW * 0.72 - 0.35) * 0.48 - 0.10;
    const l2x = Math.sin(tW * 0.8 + 1.85) * 0.54, l2y = Math.cos(tW + 0.9) * 0.44 + 0.06;
    const breath = 0.58 + 0.42 * Math.sin(tW + 0.25);
    const voiceBoost = astState !== "idle" ? (0.35 + amp * 0.65) : 0;

    for (let j = -N; j <= N; j++) {
      for (let i = -N; i <= N; i++) {
        const gx = i / N, gy = j / N;
        const r = Math.hypot(gx, gy);
        if (r > 1.03) continue;
        const angR = r * thetaMax;
        const sx = r > 1e-4 ? (gx / r) * Math.sin(angR) : 0;
        const sy = r > 1e-4 ? (gy / r) * Math.sin(angR) : 0;
        const sz = Math.cos(angR);
        const nx = sx * invSinMax * maxEnv;
        const ny = sy * invSinMax * maxEnv;
        const r2d = Math.hypot(nx, ny);
        if (r2d > maxEnv) continue;

        const d1 = (sx - l1x) ** 2 + (sy - l1y) ** 2;
        const d2 = (sx - l2x) ** 2 + (sy - l2y) ** 2;
        const caustic = (1.12 * Math.exp(-d1 * 7) + 0.95 * Math.exp(-d2 * 6.5)) * (0.32 + 0.68 * breath)
          + voiceBoost * Math.exp(-r2d * r2d * 4.0);
        const rimFade = Math.pow(Math.max(0, Math.min(1, (maxEnv - r2d) / 0.18)), 0.75);
        const inten = Math.max(0, Math.min(1, (0.14 + caustic) * rimFade));

        const px = cx + nx * R;
        const py = cy + ny * R;
        const dr = R * 0.056 * (0.48 + 0.52 * sz) * (0.46 + 0.54 * Math.pow(inten, 0.65));
        const lum = (24 + 231 * Math.pow(inten, 0.88)) | 0;
        const alpha = (0.38 + 0.62 * Math.pow(inten, 0.55) * rimFade).toFixed(2);
        ctx.fillStyle = astState === "listening" && inten > 0.45
          ? `rgba(${(lum * 0.82) | 0},${(lum * 0.95) | 0},${lum},${alpha})`
          : `rgba(${lum},${lum},${lum},${alpha})`;
        ctx.beginPath();
        ctx.arc(px, py, Math.max(0.7, dr), 0, Math.PI * 2);
        ctx.fill();
      }
    }
  }

  function drawWizMicWave(t) {
    if (wizStep !== 4) return;
    const c = $("wizMicWaveCanvas");
    const dim = ensureCanvasSize(c);
    if (!dim) return;
    const ctx = c.getContext("2d");
    const { w, h } = dim;
    ctx.clearRect(0, 0, w, h);

    const eng = state?.audio?.engine || {};
    const ch = Array.isArray(eng.channelRms) ? eng.channelRms : [];
    const monoNorm = Math.min(1, Number(eng.monoRms || 0) / 1800);
    const n = wizWaveBars.length;
    const stepX = w / n;
    const barW = Math.max(3, stepX * 0.56);

    for (let i = 0; i < n; i++) {
      const chVal = ch.length ? Math.min(1, Number(ch[i % ch.length] || 0) / 2000) : monoNorm;
      const env = Math.sin((i / (n - 1)) * Math.PI);
      const idle = 0.08 + 0.08 * Math.abs(Math.sin(t * 2.4 + i * 0.45));
      const target = Math.max(idle, (monoNorm * 0.55 + chVal * 0.45) * (0.55 + 0.45 * env));
      wizWaveBars[i] += (target - wizWaveBars[i]) * 0.25;

      const bh = Math.max(3, wizWaveBars[i] * (h - 6));
      const bx = i * stepX + (stepX - barW) * 0.5;
      const by = (h - bh) * 0.5;
      const grad = ctx.createLinearGradient(0, by, 0, by + bh);
      grad.addColorStop(0, "#e8c686");
      grad.addColorStop(1, "#38bdf8");
      ctx.fillStyle = grad;
      if (ctx.roundRect) {
        ctx.beginPath();
        ctx.roundRect(bx, by, barW, bh, barW * 0.5);
        ctx.fill();
      } else {
        ctx.fillRect(bx, by, barW, bh);
      }
    }
  }

  function drawWizLedRing(t) {
    if (wizStep !== 6) return;
    const c = $("wizLedRingCanvas");
    const dim = ensureCanvasSize(c);
    if (!dim) return;
    const ctx = c.getContext("2d");
    const { w, h } = dim;
    ctx.clearRect(0, 0, w, h);

    const cx = w / 2, cy = h / 2;
    const ringR = Math.min(w, h) * 0.36;
    const mode = $("wizRingMode")?.value || state?.config?.ledRing?.mode || "music";
    const rgb = hexToRgbTuple($("wizRingColor")?.value || state?.config?.ledRing?.color || "#00d4ff");
    const px = Array.isArray(state?.hardware?.ringPixels) ? state.hardware.ringPixels : [];
    const hasHw = px.length === 24 && px.some((p) => (p[0] + p[1] + p[2]) > 18);

    ctx.strokeStyle = "rgba(255,255,255,0.12)";
    ctx.lineWidth = Math.max(1.5, w * 0.02);
    ctx.beginPath();
    ctx.arc(cx, cy, ringR, 0, Math.PI * 2);
    ctx.stroke();

    for (let i = 0; i < 24; i++) {
      const ang = (i / 24) * Math.PI * 2 - Math.PI / 2;
      const lx = cx + Math.cos(ang) * ringR;
      const ly = cy + Math.sin(ang) * ringR;
      let r = rgb[0], g = rgb[1], b = rgb[2], alpha = 0.92;

      if (mode === "off") {
        r = 70; g = 80; b = 100; alpha = 0.25;
      } else if (hasHw) {
        r = px[i][0]; g = px[i][1]; b = px[i][2];
        const mag = Math.max(r, g, b);
        alpha = mag > 10 ? 0.95 : 0.20;
      } else if (mode === "rainbow" || mode === "music") {
        const hue = ((i / 24) * 360 + t * 90) % 360;
        const k = (n) => (n + hue / 30) % 12;
        const f = (n) => 255 * (1 - Math.max(-1, Math.min(k(n) - 3, 9 - k(n), 1)));
        r = f(0) | 0; g = f(8) | 0; b = f(4) | 0;
        if (mode === "music") {
          const beat = 0.55 + 0.45 * Math.sin(t * 5.2 + i * 0.65);
          alpha = Math.max(0.35, beat);
        }
      } else if (mode === "breathe") {
        alpha = 0.25 + 0.70 * (0.5 + 0.5 * Math.sin(t * 2.2));
      } else if (mode === "spinner") {
        const head = (t * 14) % 24;
        const dist = (i - head + 24) % 24;
        alpha = dist < 5 ? (1 - dist * 0.18) : 0.14;
      }

      if (alpha > 0.3) {
        const gg = ctx.createRadialGradient(lx, ly, 0, lx, ly, w * 0.08);
        gg.addColorStop(0, `rgba(${r},${g},${b},${alpha * 0.55})`);
        gg.addColorStop(1, "rgba(0,0,0,0)");
        ctx.fillStyle = gg;
        ctx.beginPath();
        ctx.arc(lx, ly, w * 0.08, 0, Math.PI * 2);
        ctx.fill();
      }
      ctx.fillStyle = `rgba(${r},${g},${b},${alpha})`;
      ctx.beginPath();
      ctx.arc(lx, ly, Math.max(2.5, w * 0.032), 0, Math.PI * 2);
      ctx.fill();
    }
  }

  function startWizardAnimLoop() {
    if (wizAnimRaf) return;
    const tick = (now) => {
      const modal = $("wizardModal");
      if (!modal || modal.style.display === "none") {
        wizAnimRaf = null;
        return;
      }
      const t = now * 0.001;
      drawWizAurora(t);
      drawWizOrb(t);
      drawWizMicWave(t);
      drawWizLedRing(t);
      wizAnimRaf = requestAnimationFrame(tick);
    };
    wizAnimRaf = requestAnimationFrame(tick);
  }

  function stopWizardAnimLoop() {
    if (wizAnimRaf) {
      cancelAnimationFrame(wizAnimRaf);
      wizAnimRaf = null;
    }
  }

  let lastAutoBleScanMs = 0;
  function setWizardStep(step) {
    const target = Math.max(1, Math.min(WIZ_TOTAL_STEPS, step));
    const enterCls = target >= wizPrevStep ? "enter-next" : "enter-prev";
    wizPrevStep = target;
    wizStep = target;
    if (wizStep === 1 && Date.now() - lastAutoBleScanMs > 20000) {
      lastAutoBleScanMs = Date.now();
      api("/api/remote/pair", "POST", { force: false }).catch(() => {});
    }
    document.querySelectorAll(".wiz-step-pill").forEach((b) => {
      const s = parseInt(b.dataset.step, 10);
      b.classList.toggle("active", s === wizStep);
      b.classList.toggle("done", s < wizStep);
      if (s === wizStep) {
        const rail = b.parentElement;
        rail.scrollLeft = b.offsetLeft - rail.offsetLeft - (rail.clientWidth - b.offsetWidth) / 2;
      }
    });
    for (let i = 1; i <= WIZ_TOTAL_STEPS; i++) {
      const p = $("wizStep" + i);
      if (!p) continue;
      p.classList.remove("active", "enter-next", "enter-prev");
      if (i === wizStep) {
        void p.offsetWidth;
        p.classList.add("active", enterCls);
      }
    }
    const body = $("wizStep" + wizStep)?.closest(".wizard-body");
    if (body) body.scrollTop = 0;
    if (wizStep === WIZ_TOTAL_STEPS) spawnWizConfetti();
    if ($("btnWizPrev")) $("btnWizPrev").style.visibility = wizStep > 1 ? "visible" : "hidden";
    if ($("btnWizNext")) $("btnWizNext").style.display = wizStep < WIZ_TOTAL_STEPS ? "inline-flex" : "none";
    if ($("btnWizFinish")) $("btnWizFinish").style.display = wizStep === WIZ_TOTAL_STEPS ? "inline-flex" : "none";
    if ($("wizProgressText")) $("wizProgressText").textContent = `Экран ${wizStep} из ${WIZ_TOTAL_STEPS}`;
    if ($("wizFooterFill")) $("wizFooterFill").style.width = `${Math.round((wizStep / WIZ_TOTAL_STEPS) * 100)}%`;
    if (state) syncWizardTelemetry(state, false);
  }

  function parseWizardHashStep() {
    const m = /^#wizard(?:\/([1-7]))?$/i.exec(location.hash || "");
    return m ? (parseInt(m[1], 10) || 1) : 0;
  }

  function openWizard(step = 1) {
    wizPopulatedOnce = false;
    wizPrevStep = step;
    if (state) syncWizardTelemetry(state, true);
    if ($("wizardModal")) $("wizardModal").style.display = "flex";
    setWizardStep(step);
    startWizardAnimLoop();
  }

  function closeWizard(rememberDismiss = true) {
    stopWizardAnimLoop();
    if ($("wizardModal")) $("wizardModal").style.display = "none";
    if (rememberDismiss) sessionStorage.setItem("os_wiz_dismissed", "1");
    if (state?.postOtaWizardPending) {
      state.postOtaWizardPending = false;
      state.postOtaWizardVersion = "";
      api("/api/setup/dismiss_ota_wizard", "POST", {}).catch(() => {});
    }
    if (parseWizardHashStep()) {
      try { history.replaceState(null, "", location.pathname + location.search); } catch {}
    }
  }

  function syncWizardTelemetry(d, populateFields) {
    const hw = d.hardware || {};
    const cfg = d.config || {};
    const ast = d.assistant || {};
    const ww = ast.wakeWord || {};
    const m = d.music || {};
    const fw = d.firmwareVersion || "2.0.9";

    if ($("wizFwBadge")) {
      $("wizFwBadge").textContent = `v${fw}`;
    }
    if ($("wizOtaBadge") && $("wizOtaBanner")) {
      const postOta = isPostOtaValid(d);
      const postVer = d.postOtaWizardVersion || fw;
      $("wizOtaBadge").style.display = postOta ? "inline-flex" : "none";
      $("wizOtaBadge").textContent = `OTA v${postVer}`;
      $("wizOtaBanner").style.display = postOta ? "block" : "none";
      if (postOta) {
        setSpriteText($("wizOtaBanner"), "sparkle", `Обновление до OpenStation Max v${postVer} успешно установлено! Просмотрите новые возможности: активный ADB Агент, обновлённая Алиса и 24-LED визуализация.`);
      }
    }
    if ($("sysAutoInfo")) {
      $("sysAutoInfo").textContent = `Версия v${fw} · Все службы работают автономно внутри станции (${d.ip || "local"}).`;
    }
    if ($("wizDiagIp")) $("wizDiagIp").textContent = d.ip || "127.0.0.1";
    if ($("wizDiagMdns")) $("wizDiagMdns").textContent = `${d.hostname || "station-max"}.local`;
    if ($("wizDiagHw")) {
      $("wizDiagHw").textContent = hw.fb5Present ? "Активен" : "Отключён";
    }
    if (cfg.assistant && !saveTimer && !configPushInFlight) {
      const storedPid = providerOf(cfg.assistant);
      if ($("astMode") && $("astMode").value !== (cfg.assistant.mode || "gemini")) {
        $("astMode").value = cfg.assistant.mode || "gemini";
      }
      if ($("wizProvider") && $("wizProvider").value !== storedPid) $("wizProvider").value = storedPid;
    }
    applyProviderFields(uiProviderMode(), {});
    const cleanAstName = (cfg.assistant?.name || "").trim() || "Алиса";
    const isAlisaWizard = cleanAstName.toLowerCase() === "алиса" || cleanAstName.toLowerCase() === "alisa";
    const wizAvail = Array.isArray(ww.availablePhrases) ? ww.availablePhrases : null;
    const wizHasStock = isAlisaWizard && (!wizAvail || wizAvail.length > 0);
    const wizStockActive = isAlisaWizard && ww.engine === "stock";
    const activePhrase = (ww.phrase === "яндекс" || cfg.assistant?.wakePhrase === "yandex") ? "яндекс" : "алиса";
    const activePhraseName = wizStockActive && activePhrase === "яндекс" ? "Яндекс" : cleanAstName;
    lastWakeWordStatus = ww;
    syncWakePhraseUI(cfg.assistant?.wakePhrase || "alisa");
    syncWakePhraseVisibility(wizHasStock);
    if ($("wizDiagMic")) {
      $("wizDiagMic").textContent = ww.ready
        ? (ww.stockFallback ? `Фраза «${cleanAstName}» (резерв KWS)` : `Фраза «${activePhraseName}» активна`)
        : (ww.status || "Выкл");
    }
    if ($("wizWakeLabel")) {
      $("wizWakeLabel").textContent = wizStockActive
        ? `Откликаться на «${activePhraseName}» (штатный Yandex-споттер)`
        : (ww.stockFallback
          ? `Откликаться на слово «${cleanAstName}» (резерв OpenStation KWS)`
          : `Откликаться на слово «${cleanAstName}»`);
    }
    document.querySelectorAll("#wizNamePresets .seg").forEach((b) => {
      b.classList.toggle("active", (b.dataset.aname || "").toLowerCase() === cleanAstName.toLowerCase());
    });

    const curPrompt = (cfg.assistant?.systemPrompt || "").trim();
    syncPromptPresetButtons(curPrompt);

    const agentOn = cfg.assistant ? (cfg.assistant.agentMode !== false) : true;
    if ($("wizAgentStep1")) $("wizAgentStep1").checked = agentOn;
    if ($("wizAgentStep2")) $("wizAgentStep2").checked = agentOn;
    if ($("wizAgentHint")) {
      $("wizAgentHint").textContent = agentOn
        ? "Ассистент управляет ADB, настройками Android TV и может сам перезагружать демон."
        : "Агентный ADB-режим выключен (оставлены базовые инструменты и музыка).";
    }

    const monoRms = Math.round(Number(d.audio?.engine?.monoRms || 0));
    if ($("wizMicLiveText")) {
      $("wizMicLiveText").textContent = `${monoRms} RMS · ${micInputLabel(d.audio?.engine)}`;
    }

    const dnsHost = d.privateDnsHost || "";
    const dnsMode = d.privateDnsMode || "";
    if ($("dnsCurrent")) {
      let curTxt = dnsMode === "hostname" && dnsHost
        ? `Текущая настройка: ${dnsHost}` : dnsMode === "off"
          ? "Текущая настройка: защищённый DNS выключен" : "Текущая настройка: DNS системы (авто)";
      if (d.privateDnsAutoBest && d.privateDnsAutoBest === dnsHost && d.privateDnsGeminiOk) {
        const msPart = (d.privateDnsPingMs >= 0) ? ` · ${d.privateDnsPingMs} мс` : "";
        curTxt += ` (Gemini OK${msPart})`;
      }
      $("dnsCurrent").textContent = curTxt;
    }
    if ($("sysAutoDns") && document.activeElement !== $("sysAutoDns")) {
      $("sysAutoDns").checked = d.config?.network?.autoDns !== false;
    }
    if ($("sysDnsChoice")) {
      const choice = $("sysDnsChoice");
      const known = Array.from(choice.options).some(o => o.value === dnsHost);
      const targetVal = dnsMode === "hostname" ? (known ? dnsHost : "custom") : (dnsMode === "off" ? "off" : "opportunistic");
      const serverSig = `${dnsMode}|${dnsHost}`;
      if (!choice.dataset.initialized) {
        choice.value = targetVal;
        if (dnsMode === "hostname" && !known && $("sysDnsHost")) $("sysDnsHost").value = dnsHost;
        if ($("sysDnsHost")) $("sysDnsHost").hidden = choice.value !== "custom";
        choice.dataset.initialized = "1";
        choice.dataset.lastServerSig = serverSig;
        setTimeout(() => checkDnsLatency(false), 0);
      } else if (choice.dataset.lastServerSig !== serverSig) {
        // Server DNS actually changed (e.g. Apply or Auto-DNS): resync control
        choice.dataset.lastServerSig = serverSig;
        dnsChoiceDirty = false;
        if (document.activeElement !== choice && document.activeElement !== $("sysDnsHost")) {
          choice.value = targetVal;
          if (dnsMode === "hostname" && !known && $("sysDnsHost")) $("sysDnsHost").value = dnsHost;
          if ($("sysDnsHost")) $("sysDnsHost").hidden = choice.value !== "custom";
        }
      } else if (!dnsChoiceDirty && document.activeElement !== choice && document.activeElement !== $("sysDnsHost")) {
        choice.value = targetVal;
        if ($("sysDnsHost")) $("sysDnsHost").hidden = choice.value !== "custom";
      }
    }
    if ($("wizDnsHost") && document.activeElement !== $("wizDnsHost") && dnsHost) {
      $("wizDnsHost").value = dnsHost;
    }
    if ($("wizNetBanner")) {
      const dnsLabel = dnsMode === "hostname" && dnsHost ? `DNS: ${dnsHost}` : dnsMode === "off" ? "Защищённый DNS: выкл." : "DNS: авто";
      setSpriteText($("wizNetBanner"), "check", `Автономный режим · IP: ${d.ip || "local"} · ${dnsLabel}`);
    }

    const ota = d.ota || {};
    if ($("wizOtaLiveText")) {
      let otaMsg = `Текущая версия: v${fw} · Нажмите «Проверить обновления».`;
      let otaCls = "status-banner";
      let otaSprite = "";
      if (ota.busy) {
        otaMsg = `${ota.progressText || "Загрузка обновления..."} (${ota.progressPct || 0}%)`;
        otaCls = "status-banner warn";
        otaSprite = "hourglass";
      } else if (ota.updateAvailable && ota.latestVersion) {
        otaMsg = `Доступна новая версия v${ota.latestVersion}${ota.changelog ? ": " + ota.changelog : ""}`;
        otaCls = "status-banner live";
        otaSprite = "download";
      } else if (ota.error) {
        otaMsg = `${ota.error}`;
        otaCls = "status-banner warn";
        otaSprite = "warn";
      } else if (ota.state === "up_to_date") {
        otaMsg = `Установлена актуальная версия OpenStation Max v${fw}`;
        otaCls = "status-banner ok";
        otaSprite = "check";
      }
      setSpriteText($("wizOtaLiveText"), otaSprite, otaMsg);
      $("wizOtaLiveText").className = otaCls;
    }
    if ($("btnWizOtaInstall")) {
      $("btnWizOtaInstall").style.display = (ota.updateAvailable && !ota.busy) ? "inline-flex" : "none";
    }
    if ($("btnWizOtaCheck")) {
      $("btnWizOtaCheck").disabled = !!ota.busy;
    }

    if ($("wizMusicBanner")) {
      if (m.hasAuth) {
        setSpriteText($("wizMusicBanner"), "check", `Яндекс Музыка: @${m.userLogin || "OK"}${m.hasPlus ? " · Плюс" : ""}`);
        $("wizMusicBanner").className = "status-banner ok";
      } else {
        $("wizMusicBanner").textContent = "Аккаунт Яндекс Музыки не подключён — выполните вход по QR-коду на экране станции (ТВ).";
        $("wizMusicBanner").className = "status-banner warn";
      }
    }

    const curColor = ($("wizRingColor")?.value || cfg.ledRing?.color || "#00d4ff").toLowerCase();
    document.querySelectorAll("#wizColorSwatches .wiz-swatch").forEach((b) => {
      b.classList.toggle("active", (b.dataset.color || "").toLowerCase() === curColor);
    });
    if ($("wizLedStudioTitle")) {
      const bri = hw.effectiveBrightness ?? cfg.ledRing?.brightness;
      $("wizLedStudioTitle").textContent = bri !== undefined ? `24 RGB LED Кольцо · Яркость ${Math.round((bri / 255) * 100)}%` : "24 RGB LED Кольцо";
    }

    if ($("wizGeminiBanner")) {
      const wPid = providerOf({ mode: $("wizProvider")?.value || cfg.assistant?.mode });
      const wProv = providerEntry(wPid);
      const wKeySet = providerKeySet(wPid, cfg.assistant);
      const keyRequired = requiresVoiceKey(wPid, cfg.assistant);
      const wSig = [wPid, wKeySet, keyRequired, wProv.keyLabel || ""].join(":");
      if (wSig !== wizBannerSig) {
        wizBannerSig = wSig;
        $("wizGeminiBanner").className = "status-banner" + (wKeySet ? " ok" : "");
        $("wizGeminiBanner").textContent = wKeySet
          ? `✓ ${wProv.keyLabel || "Ключ"} сохранён. Нажмите «Сохранить и проверить связь», чтобы проверить подключение.`
          : !keyRequired ? "Для местных команд ключ Gemini не нужен. Режим обработки запросов выбирается в настройках ассистента."
          : `Укажите ${wProv.keyLabel || "API-ключ ассистента"}${wPid === "gemini" ? " (бесплатно на aistudio.google.com/apikey)" : ""} и нажмите «Сохранить и проверить связь».`;
      }
    }

    if ($("wizChecklist")) {
      const cPid = providerOf(cfg.assistant);
      const cProv = providerEntry(cPid);
      const cKeySet = providerKeySet(cPid, cfg.assistant);
      const checks = [
        { ok: true, txt: "Станция в сети и готова" },
        !cKeySet && !requiresVoiceKey(cPid, cfg.assistant)
          ? { ok: true, txt: "Для местных команд ключ Gemini не нужен" }
          : { ok: cKeySet, txt: cKeySet ? `Ключ (${cleanAstName} / ${cProv.label || "Gemini"}) задан` : `${cProv.keyLabel || "Ключ ассистента"} не задан (Шаг 4)` },
        { ok: !!ww.ready, txt: ww.ready ? `Отклик на фразу «${cleanAstName}» активен` : "Отклик на фразу выключен" },
        { ok: agentOn, txt: agentOn ? "Агент ADB активен по стоку" : "Агент ADB выключен (опц.)" },
        { ok: !!m.hasAuth, txt: m.hasAuth ? `Яндекс Музыка: @${m.userLogin || "OK"}` : "Яндекс Музыка: без входа (опц.)" }
      ];
      // textContent via setSpriteText: userLogin comes from the music account and must not be parsed as HTML
      $("wizChecklist").replaceChildren(...checks.map((c) => {
        const el = document.createElement("div");
        el.className = `wiz-check-item ${c.ok ? "ok" : "warn"}`;
        setSpriteText(el, c.ok ? "check" : "dot_idle", c.txt);
        return el;
      }));
    }

    if ((populateFields || !wizPopulatedOnce) && cfg.assistant) {
      wizPopulatedOnce = true;
      const wCfg = cfg.assistant;
      const wPid = providerOf(wCfg);
      const wProv = providerEntry(wPid);
      if ($("wizName") && document.activeElement !== $("wizName")) $("wizName").value = wCfg.name || "Алиса";
      if ($("wizProvider") && !saveTimer && !configPushInFlight) $("wizProvider").value = wPid;
      if ($("wizApiKey")) $("wizApiKey").value = "";
      if ($("wizProxyHost") && document.activeElement !== $("wizProxyHost")) {
        $("wizProxyHost").value = wCfg.geminiProxyHost !== undefined ? wCfg.geminiProxyHost : "smart-auto";
      }
      if ($("wizVoice") && document.activeElement !== $("wizVoice")) {
        $("wizVoice").value = wPid === "openai" ? (wCfg.openaiVoice || wProv.defaultVoice || "marin") : (wCfg.voiceName || "Aoede");
      }
      if ($("wizWakeEn")) $("wizWakeEn").checked = wCfg.wakeWordEnabled !== false;
      if ($("wizAudioRoute") && document.activeElement !== $("wizAudioRoute")) {
        $("wizAudioRoute").value = cfg.audio?.outputRoute || "auto";
        if (!$("wizAudioRoute").value) $("wizAudioRoute").value = "auto";
      }
      if ($("wizEqPreset") && document.activeElement !== $("wizEqPreset")) {
        $("wizEqPreset").value = cfg.audio?.eqPreset || "balanced";
        if (!$("wizEqPreset").value) $("wizEqPreset").value = "balanced";
      }
      if ($("wizRingMode") && document.activeElement !== $("wizRingMode")) $("wizRingMode").value = cfg.ledRing?.mode || "music";
      if ($("wizRingColor") && document.activeElement !== $("wizRingColor")) $("wizRingColor").value = cfg.ledRing?.color || "#00d4ff";
      if ($("wizAutoBri")) $("wizAutoBri").checked = cfg.ledRing?.autoBrightness !== false;
      if ($("wizActShort") && document.activeElement !== $("wizActShort")) $("wizActShort").value = cfg.input?.actionShort || "assistant";
    }
  }

  async function toggleAgentFromWizard(enabled, sourceEl) {
    try {
      const res = await api("/api/assistant/agent_mode", "POST", { enabled });
      const active = !!res.agentMode;
      if (state?.config?.assistant) state.config.assistant.agentMode = active;
      if (state?.assistant) state.assistant.agentMode = active;
      if ($("astAgentMode")) $("astAgentMode").checked = active;
      if ($("wizAgentStep1")) $("wizAgentStep1").checked = active;
      if ($("wizAgentStep2")) $("wizAgentStep2").checked = active;
      if (state) syncWizardTelemetry(state, false);
      showToast(active
        ? "Режим Агента включён — Алиса управляет ADB и может перезагружать демон"
        : "Режим Агента выключен");
    } catch (e) {
      if (sourceEl) sourceEl.checked = !enabled;
      showToast("Не удалось переключить Режим Агента: " + (e?.message || e), true);
    }
  }

  async function pushPartialConfig(patch, toastMsg = "") {
    let next = null;
    try {
      configPushInFlight++;
      next = await api("/api/config", "POST", patch);
    } catch (e) {
      showToast("Ошибка применения настроек: " + e.message, true);
      return null;
    } finally {
      configPushInFlight--;
    }
    if (next) {
      applyTelemetry(next, true);
      if (toastMsg) showToast(toastMsg);
    }
    return next;
  }

  async function applyDnsHost(hostVal) {
    const clean = (hostVal || "").trim();
    try {
      const payload = clean ? { mode: "hostname", host: clean } : { mode: "opportunistic", host: "" };
      const r = await api("/api/system/dns", "POST", payload);
      showToast(r.ok ? `DNS обновлён: ${r.host || r.mode}` : "Не удалось обновить DNS", !r.ok);
      const s = await api("/api/status");
      applyTelemetry(s, false);
    } catch (e) {
      showToast("Ошибка DNS: " + e.message, true);
    }
  }

  if ($("btnTestAlice")) {
    $("btnTestAlice").addEventListener("click", () => {
      const pid = providerOf({ mode: uiProviderMode() });
      runAssistantTest(pid, buildAssistantTestBody(pid, "ast"), $("aliceTestResult"));
    });
  }
  if ($("btnOpenWizard")) $("btnOpenWizard").addEventListener("click", () => openWizard(1));
  if ($("btnSmartOpenWizard")) $("btnSmartOpenWizard").addEventListener("click", () => openWizard(1));
  if ($("btnWizClose")) $("btnWizClose").addEventListener("click", () => closeWizard(true));
  if ($("btnWizSkip")) $("btnWizSkip").addEventListener("click", () => closeWizard(true));
  document.querySelectorAll(".wiz-step-pill").forEach((b) => {
    b.addEventListener("click", () => setWizardStep(parseInt(b.dataset.step, 10) || 1));
  });
  if ($("btnWizPrev")) $("btnWizPrev").addEventListener("click", () => setWizardStep(wizStep - 1));
  if ($("btnWizNext")) $("btnWizNext").addEventListener("click", () => setWizardStep(wizStep + 1));

  if ($("btnWizToggleKey")) {
    $("btnWizToggleKey").addEventListener("click", () => {
      const inp = $("wizApiKey");
      if (!inp) return;
      const show = inp.type === "password";
      inp.type = show ? "text" : "password";
      $("btnWizToggleKey").textContent = show ? "Скрыть" : "Показать";
    });
  }
  const dnsChoices = {
    "free.pereval.top": "Перевал Smart DNS",
    "dns.malw.link": "Malw DNS",
    "xbox-dns.ru": "Xbox DNS",
    "dns.geohide.ru": "GeoHide DNS",
    "dns.comss.one": "Comss DNS",
    "one.one.one.one": "Cloudflare",
    "dns.google": "Google",
    "dns.quad9.net": "Quad9"
  };
  let dnsChoiceDirty = false;
  if ($("sysDnsChoice")) $("sysDnsChoice").addEventListener("change", () => {
    dnsChoiceDirty = true;
    $("sysDnsHost").hidden = $("sysDnsChoice").value !== "custom";
  });
  if ($("sysDnsHost")) $("sysDnsHost").addEventListener("input", () => {
    dnsChoiceDirty = true;
  });
  if ($("sysAutoDns")) $("sysAutoDns").addEventListener("change", async () => {
    dirtySections.add("network");
    await pushConfig(false);
    if ($("sysAutoDns").checked) await checkDnsLatency(true);
  });
  if ($("btnApplyDns")) $("btnApplyDns").addEventListener("click", async () => {
    dnsChoiceDirty = false;
    const choice = $("sysDnsChoice").value;
    if (choice === "custom") {
      const host = $("sysDnsHost").value.trim();
      if (!host) { showToast("Укажите адрес DNS-сервера", true); return; }
      await applyDnsHost(host);
    } else if (choice === "off" || choice === "opportunistic") {
      try {
        const r = await api("/api/system/dns", "POST", { mode: choice });
        showToast(r.ok ? "Настройки DNS сохранены" : "Не удалось обновить DNS", !r.ok);
        applyTelemetry(await api("/api/status"), false);
      } catch (e) { showToast("Ошибка DNS: " + e.message, true); }
    } else await applyDnsHost(choice);
  });
  function renderDnsProbeDetails(details) {
    const choice = $("sysDnsChoice");
    if (!choice) return;
    for (const option of choice.options) {
      if (!Object.prototype.hasOwnProperty.call(dnsChoices, option.value)) continue;
      const d = details && details[option.value];
      if (!d) continue;
      const pingTxt = Number.isFinite(d.pingMs) && d.pingMs >= 0 ? `${d.pingMs} мс` : "без ping";
      const gemTxt = d.geminiOk ? "Gemini OK" : "Gemini X";
      option.textContent = `${dnsChoices[option.value]} — ${pingTxt}, ${gemTxt}`;
    }
  }
  async function checkDnsLatency(chooseFastest) {
    const info = $("dnsProbeInfo");
    $("btnTestDns").disabled = $("btnFastestDns").disabled = true;
    info.textContent = chooseFastest
      ? "Ищем рабочий DNS для Gemini с минимальным пингом…"
      : "Проверяем пинг и доступность Gemini от станции…";
    try {
      if (chooseFastest) {
        const res = await api("/api/system/dns/auto", "POST", { autoDns: $("sysAutoDns") ? $("sysAutoDns").checked : true });
        const byHost = {};
        for (const c of (res.candidates || [])) byHost[c.host] = c;
        renderDnsProbeDetails(byHost);
        if (res.selectedHost) {
          const choice = $("sysDnsChoice");
          if (choice && Object.prototype.hasOwnProperty.call(dnsChoices, res.selectedHost)) {
            choice.value = res.selectedHost;
            if ($("sysDnsHost")) $("sysDnsHost").hidden = true;
          }
          const pingStr = Number.isFinite(res.pingMs) && res.pingMs >= 0 ? `${res.pingMs} мс` : `TLS ${res.tlsMs} мс`;
          info.textContent = res.geminiOk
            ? `Выбран ${res.selectedHost} (${pingStr}, Gemini работает)`
            : `Выбран ${res.selectedHost} (${pingStr}, без подтверждения Gemini)`;
          showToast(res.geminiOk ? `DNS: ${res.selectedHost} (${pingStr})` : `Переключено на ${res.selectedHost}`, !res.geminiOk);
        } else {
          info.textContent = res.error || "Нет ни одного рабочего DNS для Gemini.";
          showToast("Рабочий DNS для Gemini не найден", true);
        }
        applyTelemetry(await api("/api/status"), false);
        return;
      }
      const data = await api("/api/system/dns/latency");
      const details = data.details || {};
      renderDnsProbeDetails(details);
      if (data.bestHost) {
        const pingStr = Number.isFinite(data.bestPingMs) && data.bestPingMs >= 0 ? `${data.bestPingMs} мс` : "TLS OK";
        info.textContent = `Быстрейший рабочий DNS для Gemini: ${data.bestHost} (${pingStr}).`;
      } else {
        info.textContent = "Пинг проверен; ни один DNS из списка не подтвердил Gemini.";
      }
    } catch (e) { info.textContent = "Не удалось проверить DNS: " + e.message; }
    finally { $("btnTestDns").disabled = $("btnFastestDns").disabled = false; }
  }
  if ($("btnTestDns")) $("btnTestDns").addEventListener("click", () => checkDnsLatency(false));
  if ($("btnFastestDns")) $("btnFastestDns").addEventListener("click", () => checkDnsLatency(true));
  if ($("btnWizApplyDns") && $("wizDnsHost")) $("btnWizApplyDns").addEventListener("click", () => applyDnsHost($("wizDnsHost").value));
  ["wizAgentStep1", "wizAgentStep2"].forEach((id) => {
    if ($(id)) {
      $(id).addEventListener("change", () => toggleAgentFromWizard($(id).checked, $(id)));
    }
  });

  function buildWizAssistantPatch() {
    const key = $("wizApiKey")?.value.trim() || "";
    const stored = state?.config?.assistant || null;
    const storedMode = stored?.mode;
    const voiceModeStored = storedMode === "openai" || storedMode === "gemini";
    const mode = $("wizProvider")?.value || ((storedMode === "openai") ? "openai" : "gemini");
    const astPatch = {
      name: ($("wizName")?.value.trim()) || "Алиса",
      wakePhrase: getWakePhrase(),
      wakeWordEnabled: $("wizWakeEn") ? $("wizWakeEn").checked : true,
      agentMode: $("wizAgentStep2") ? $("wizAgentStep2").checked : ($("wizAgentStep1") ? $("wizAgentStep1").checked : true)
    };
    if (!stored || voiceModeStored || wizProviderTouched) astPatch.mode = mode;
    if (!stored || wizProviderTouched) astPatch.enabled = true;
    if (mode === "openai") {
      astPatch.openaiVoice = $("wizVoice")?.value || "marin";
      if (key) astPatch.openaiApiKey = key;
    } else {
      astPatch.geminiProxyHost = $("wizProxyHost")?.value.trim() ?? "smart-auto";
      astPatch.voiceName = $("wizVoice")?.value || "Aoede";
      if (key) astPatch.geminiApiKey = key;
    }
    return astPatch;
  }

  document.querySelectorAll("#wizPromptPresets .seg, #astPromptPresets .seg").forEach((b) => {
    b.addEventListener("click", async () => {
      const p = WIZ_PROMPTS[b.dataset.preset];
      if (!p) return;
      if ($("astPrompt")) $("astPrompt").value = p;
      syncPromptPresetButtons(p);
      await pushPartialConfig({ assistant: { systemPrompt: p } }, `Характер «${b.textContent}» сохранён`);
    });
  });
  if ($("astPrompt")) {
    $("astPrompt").addEventListener("input", () => syncPromptPresetButtons($("astPrompt").value));
  }

  if ($("wizProvider")) {
    $("wizProvider").addEventListener("change", () => {
      const pid = providerOf({ mode: $("wizProvider").value });
      if ($("astMode") && $("astMode").value !== pid && Array.from($("astMode").options).some((o) => o.value === pid)) {
        $("astMode").value = pid;
      }
      wizBannerSig = "";
      wizProviderTouched = true;
      applyProviderFields(pid);
      pushPartialConfig({ assistant: { mode: pid, enabled: true } },
        pid === "openai" ? "Бэкенд ассистента: ChatGPT (OpenAI Realtime)" : "Встроенный ассистент");
      if (state) syncWizardTelemetry(state, false);
    });
  }
  if ($("btnWizTestGemini")) {
    $("btnWizTestGemini").addEventListener("click", async () => {
      const astPatch = buildWizAssistantPatch();
      const pid = providerOf({ mode: astPatch.mode });
      await pushPartialConfig({ assistant: astPatch });
      await runAssistantTest(pid, buildAssistantTestBody(pid, "wiz"), $("wizGeminiBanner"));
    });
  }
  if ($("btnWizTestSay")) $("btnWizTestSay").addEventListener("click", triggerAlice);

  ["wizName", "wizVoice", "wizWakeEn"].forEach((id) => {
    if ($(id)) {
      $(id).addEventListener("change", () => pushPartialConfig({
        assistant: buildWizAssistantPatch()
      }, "Параметры ассистента сохранены"));
    }
  });
  if ($("btnWizYmOAuth")) {
    $("btnWizYmOAuth").addEventListener("click", async () => {
      const inp = $("wizYmToken");
      const tok = inp ? inp.value.trim() : "";
      if (!tok) return;
      await sendMusicCmd({ cmd: "music_oauth", token: tok, autoPlay: false }, "Токен передан Яндекс Музыке");
      if (inp) inp.value = "";
    });
  }
  if ($("btnWizYmTv")) $("btnWizYmTv").addEventListener("click", () => sendMusicCmd({ cmd: "launch_music", tab: "auth", openLogin: true }, "Запрос на открытие входа на ТВ отправлен"));
  if ($("btnWizYmWave")) $("btnWizYmWave").addEventListener("click", () => sendMusicCmd({ cmd: "play_my_wave", mood: "any", openUi: false }, "Запускаем Мою волну..."));
  if ($("wizAudioRoute")) {
    $("wizAudioRoute").addEventListener("change", () => pushPartialConfig({ audio: { outputRoute: $("wizAudioRoute").value } }, "Выход звука обновлён"));
  }
  if ($("wizEqPreset")) {
    $("wizEqPreset").addEventListener("change", () => pushPartialConfig({ audio: { eqPreset: $("wizEqPreset").value } }, "Эквалайзер применён"));
  }
  document.querySelectorAll("#wizColorSwatches .wiz-swatch").forEach((b) => {
    b.addEventListener("click", () => {
      const col = b.dataset.color || "#00d4ff";
      if ($("wizRingColor")) $("wizRingColor").value = col;
      pushPartialConfig({
        ledRing: {
          mode: $("wizRingMode")?.value || "music",
          color: col,
          autoBrightness: $("wizAutoBri") ? $("wizAutoBri").checked : true
        }
      }, "Цвет кольца обновлён");
    });
  });
  ["wizRingMode", "wizRingColor", "wizAutoBri"].forEach((id) => {
    if ($(id)) {
      $(id).addEventListener("change", () => pushPartialConfig({
        ledRing: {
          mode: $("wizRingMode")?.value || "music",
          color: $("wizRingColor")?.value || "#00d4ff",
          autoBrightness: $("wizAutoBri") ? $("wizAutoBri").checked : true
        }
      }, "Подсветка обновлена"));
    }
  });
  if ($("wizActShort")) {
    $("wizActShort").addEventListener("change", () => pushPartialConfig({ input: { actionShort: $("wizActShort").value } }, "Кнопка обновлена"));
  }
  if ($("btnWizCecWake")) {
    $("btnWizCecWake").addEventListener("click", () => api("/api/remote/cec", "POST", { cmd: "wakeup" }).then(() => showToast("Команда включения отправлена ТВ")).catch(() => {}));
  }
  if ($("btnWizStartupShow")) {
    $("btnWizStartupShow").addEventListener("click", async () => {
      try {
        await api("/api/system/startup_show", "POST", {});
        showToast("Запущено стартовое свето-звуковое шоу!");
      } catch (e) { showToast("Ошибка запуска шоу: " + e.message, true); }
    });
  }
  if ($("btnWizOtaCheck")) {
    $("btnWizOtaCheck").addEventListener("click", async () => {
      try {
        await api("/api/ota/check", "POST", {});
        showToast("Проверяем обновления на GitHub...");
      } catch (e) { showToast("Ошибка проверки OTA: " + e.message, true); }
    });
  }
  if ($("btnWizOtaInstall")) {
    $("btnWizOtaInstall").addEventListener("click", async () => {
      try {
        otaPendingRestart = true;
        await api("/api/ota/install", "POST", { force: false });
        showToast("Запущена установка обновления OTA...");
      } catch (e) { otaPendingRestart = false; showToast("Ошибка установки OTA: " + e.message, true); }
    });
  }
  if ($("btnWizRestartDaemon")) {
    $("btnWizRestartDaemon").addEventListener("click", async () => {
      if (!confirm("Перезапустить демон openstationd сейчас? Панель восстановится через 2-3 секунды.")) return;
      try {
        await api("/api/system/restart_daemon", "POST", {});
        showToast("Демон перезагружается...");
      } catch (e) { showToast("Ошибка рестарта: " + e.message, true); }
    });
  }
  if ($("btnWizFinish")) {
    $("btnWizFinish").addEventListener("click", async () => {
      await pushPartialConfig({
        assistant: buildWizAssistantPatch(),
        ledRing: {
          mode: $("wizRingMode")?.value || "music",
          color: $("wizRingColor")?.value || "#00d4ff",
          autoBrightness: $("wizAutoBri") ? $("wizAutoBri").checked : true
        },
        audio: {
          outputRoute: $("wizAudioRoute")?.value || "auto",
          eqPreset: $("wizEqPreset")?.value || "balanced"
        },
        input: {
          actionShort: $("wizActShort")?.value || "assistant"
        }
      });
      try {
        const next = await api("/api/setup/complete", "POST", {});
        applyTelemetry(next, true);
        closeWizard(true);
        showToast("Настройка завершена! Станция готова.");
      } catch (e) {
        showToast("Ошибка завершения: " + e.message, true);
      }
    });
  }
  async function copyTextSafe(txt, inpEl) {
    if (navigator.clipboard && window.isSecureContext) {
      try {
        await navigator.clipboard.writeText(txt);
        return true;
      } catch {}
    }
    if (inpEl) {
      inpEl.focus();
      inpEl.select();
      try { inpEl.setSelectionRange(0, txt.length); } catch {}
      try {
        if (document.execCommand("copy")) return true;
      } catch {}
    }
    return false;
  }

  async function runWifiAdbAction(payload, toastOk) {
    wifiAdbBusy = true;
    applyWifiAdbState(state?.wifiAdb || {}, state || {});
    try {
      const next = await api("/api/system/wifi_adb", "POST", payload);
      wifiAdbBusy = false;
      applyTelemetry(next, false);
      if (toastOk) showToast(toastOk, next.ok === false);
    } catch (e) {
      wifiAdbBusy = false;
      applyWifiAdbState(state?.wifiAdb || {}, state || {});
      showToast("Ошибка Wi-Fi ADB: " + e.message, true);
    }
  }

  if ($("btnCopyWifiAdb")) {
    $("btnCopyWifiAdb").addEventListener("click", async () => {
      const inp = $("wifiAdbCmd");
      const val = inp ? inp.value.trim() : "";
      if (!val) return;
      const copied = await copyTextSafe(val, inp);
      showToast(copied ? ("Скопировано: " + val) : "Выделите и скопируйте команду вручную", !copied);
    });
  }
  if ($("wifiAdbEnabled")) {
    $("wifiAdbEnabled").addEventListener("change", () => {
      const on = $("wifiAdbEnabled").checked;
      runWifiAdbAction(
        { enabled: on, action: on ? "enable" : "disable" },
        on ? "Wi-Fi ADB включён" : "Wi-Fi ADB отключён (оставлен USB ADB)"
      );
    });
  }
  if ($("btnRestartWifiAdb")) {
    $("btnRestartWifiAdb").addEventListener("click", () => {
      runWifiAdbAction({ action: "restart" }, "Служба ADB перезапущена");
    });
  }
  if ($("btnRestartDaemon")) {
    $("btnRestartDaemon").addEventListener("click", async () => {
      if (!confirm("Перезапустить службу управления на станции? Связь восстановится через 2-3 секунды.")) return;
      try {
        await api("/api/system/restart_daemon", "POST", {});
        showToast("Служба перезапускается...");
      } catch (e) { showToast("Ошибка: " + e.message, true); }
    });
  }
  if ($("btnRebootStation")) {
    $("btnRebootStation").addEventListener("click", async () => {
      if (!confirm("Перезагрузить Яндекс Станцию Макс? Панель станет недоступна на ~30 секунд.")) return;
      try {
        await api("/api/system/reboot", "POST", {});
        showToast("Запрос на перезагрузку отправлен");
      } catch (e) { showToast("Ошибка: " + e.message, true); }
    });
  }
  if ($("badgeOtaUpdate")) {
    $("badgeOtaUpdate").addEventListener("click", () => {
      switchTab("system");
      $("otaCard")?.scrollIntoView({ behavior: "smooth", block: "center" });
    });
  }
  if ($("btnOtaCheck")) {
    $("btnOtaCheck").addEventListener("click", async () => {
      try {
        const body = {
          repo: ($("otaRepo")?.value.trim()) || "Olegu621/OPENSTATION",
          branch: ($("otaBranch")?.value.trim()) || "main",
          autoCheck: $("otaAutoCheck") ? $("otaAutoCheck").checked : true,
          syncBootanimation: $("otaSyncBootanim") ? $("otaSyncBootanim").checked : true
        };
        const r = await api("/api/ota/check", "POST", body);
        if (r.ota) applyOtaState(r.ota, state?.firmwareVersion);
        showToast(r.started ? "Проверка обновлений..." : "Проверка уже выполняется");
      } catch (e) { showToast("Ошибка проверки обновлений: " + e.message, true); }
    });
  }
  async function triggerOtaInstall(force) {
    const ver = state?.ota?.latestVersion || state?.firmwareVersion || "2.0.9";
    const msg = force
      ? `Скачать и переустановить OpenStation Max v${ver}? Все ваши ключи и настройки сохранятся.`
      : `Установить обновление OpenStation Max v${ver}? Все ваши ключи и настройки сохранятся.`;
    if (!confirm(msg)) return;
    otaPendingRestart = true;
    try {
      const r = await api("/api/ota/install", "POST", { force: !!force });
      if (r.ok === false) otaPendingRestart = false;
      if (r.ota) applyOtaState(r.ota, state?.firmwareVersion);
      showToast(r.message || "Запуск обновления...", !r.ok);
    } catch (e) {
      otaPendingRestart = false;
      showToast("Ошибка обновления: " + e.message, true);
    }
  }
  if ($("btnOtaInstall")) $("btnOtaInstall").addEventListener("click", () => triggerOtaInstall(false));
  if ($("btnOtaReinstall")) $("btnOtaReinstall").addEventListener("click", () => triggerOtaInstall(true));
  window.addEventListener("hashchange", () => {
    const hs = parseWizardHashStep();
    if (hs) openWizard(hs);
  });

  // ===================== Связь со станцией и мини-плеер =====================
  let connFails = 0;
  function setConn(ok) {
    connFails = ok ? 0 : connFails + 1;
    const off = !ok && connFails >= 2;
    if ($("connBanner")) $("connBanner").hidden = !off;
    panel.connected(ok);
    if ($("connBannerSub")) $("connBannerSub").textContent = `Переподключаемся… попытка ${connFails} · ${location.host}`;
    document.body.classList.toggle("offline", off);
  }
  if ($("btnConnRetry")) $("btnConnRetry").addEventListener("click", () => { connectWs(); init(); });

  document.querySelectorAll("[data-mini-cmd]").forEach((b) => {
    b.addEventListener("click", () => {
      const t = $(b.dataset.miniCmd);
      if (t) t.click();
    });
  });
  document.querySelectorAll(".mini-player .mini-cover, .mini-player .mini-meta").forEach((el) => {
    el.addEventListener("click", () => {
      const m = state?.music || {};
      if (m.sourceType === "radio") openRadioFromLink = true;
      else if (m.sourceType === "soundcloud") openSoundCloudFromLink = true;
      else if (m.sourceType === "spotify") openSpotifyFromLink = true;
      else if (currentMusicProvider === "radio" || currentMusicProvider === "soundcloud") renderMusicProvider("yandex");
      switchTab("music");
      window.scrollTo({ top: 0, behavior: "smooth" });
    });
  });

  if ($("btnMusicTvLogin")) {
    $("btnMusicTvLogin").addEventListener("click", () => sendMusicCmd({ cmd: "launch_music", tab: "auth", openLogin: true }, "Экран входа открыт на ТВ"));
  }
  if ($("btnPushMusicLoginOAuth")) {
    $("btnPushMusicLoginOAuth").addEventListener("click", async () => {
      const inp = $("musicLoginOAuthInput");
      const tok = inp ? inp.value.trim() : "";
      if (!tok) return;
      await sendMusicCmd({ cmd: "music_oauth", token: tok, autoPlay: true }, "Токен передан плееру");
      if (inp) inp.value = "";
    });
  }

  // ===================== Имя ассистента и подбор голоса =====================
  const MALE_VOICES = new Set(["Puck", "Charon", "Fenrir", "Orus"]);
  const FEMALE_VOICES = new Set(["Aoede", "Kore", "Leda", "Zephyr"]);
  function inferGender(name, hintGender) {
    if (hintGender === "male" || hintGender === "female") return hintGender;
    const l = (name || "").trim().toLowerCase();
    if (/(джарвис|jarvis|макс|max|марк|алекс|олег|иван|арт[её]м|борис|денис|виктор|дмитрий|орион|orion|кеша|барс|робот|greg|alex|steve|tony|ultron|david|john|peter)/.test(l)) return "male";
    return "female";
  }
  async function applyAssistantNameChoice(rawName, hintGender) {
    if (personaStudioOwns) return;
    const clean = (rawName || "").trim() || "Алиса";
    const wantGender = inferGender(clean, hintGender);
    if ($("astName")) $("astName").value = clean;
    if ($("wizName")) $("wizName").value = clean;

    const pid = providerOf({ mode: uiProviderMode() });
    const voiceEl = $("astVoice") || $("wizVoice");
    let voice = voiceEl ? voiceEl.value : "";
    const genderOk = wantGender === "male" ? isMaleVoice(voice, pid) : isFemaleVoice(voice, pid);
    if (!genderOk) voice = defaultVoiceFor(pid, wantGender);
    if ($("astVoice")) $("astVoice").value = voice;
    if ($("wizVoice")) $("wizVoice").value = voice;

    syncAssistantNameLabels(clean);
    const patch = { name: clean };
    if (pid === "openai") patch.openaiVoice = voice; else patch.voiceName = voice;
    await pushPartialConfig({ assistant: patch }, `Ассистент переименован: «${clean}»`);
  }
  if ($("btnApplyAstName")) {
    $("btnApplyAstName").addEventListener("click", () => applyAssistantNameChoice($("astName")?.value, ""));
  }
  if ($("astName")) {
    $("astName").addEventListener("keydown", (e) => {
      if (e.key === "Enter") {
        e.preventDefault();
        applyAssistantNameChoice($("astName").value, "");
      }
    });
  }
  document.querySelectorAll("#astNamePresets .seg, #wizNamePresets .seg").forEach((b) => {
    b.addEventListener("click", () => applyAssistantNameChoice(b.dataset.aname, b.dataset.gender));
  });
  document.querySelectorAll("#astWakePhrasePresets .seg, #wizWakePhrasePresets .seg").forEach((b) => {
    b.addEventListener("click", async () => {
      if (b.disabled) return;
      const phrase = b.dataset.wphrase === "yandex" ? "yandex" : "alisa";
      syncWakePhraseUI(phrase);
      syncAssistantNameLabels($("astName")?.value || "Алиса");
      await pushPartialConfig(
        { assistant: { wakePhrase: phrase } },
        `Слово активации: «${phrase === "yandex" ? "Яндекс" : "Алиса"}»`
      );
    });
  });

  // ===================== Таймеры и будильники =====================
  const DAY_RU = ["пн", "вт", "ср", "чт", "пт", "сб", "вс"];
  const SOUND_RU = { wave: "Моя волна", calm: "Спокойная волна", chime: "Мелодия станции", music: "Музыка / радио" };
  let alarmsCache = [];
  let lastTimersSig = "";

  const pad2 = (n) => String(n).padStart(2, "0");
  const fmtSec = (s) => {
    s = Math.max(0, s | 0);
    const h = Math.floor(s / 3600), m = Math.floor((s % 3600) / 60), r = s % 60;
    return h ? `${h}:${pad2(m)}:${pad2(r)}` : `${pad2(m)}:${pad2(r)}`;
  };
  function daysLabel(days) {
    const d = Array.isArray(days) ? days.map(Boolean) : [];
    const n = d.filter(Boolean).length;
    if (!n) return "один раз";
    if (n === 7) return "каждый день";
    if (n === 5 && d.slice(0, 5).every(Boolean)) return "пн–пт";
    if (n === 2 && d[5] && d[6]) return "сб, вс";
    return DAY_RU.filter((_, i) => d[i]).join(", ");
  }

  async function saveAlarms(list, okMsg) {
    try {
      const r = await api("/api/alarms", "POST", { alarms: list });
      alarmsCache = r.alarms || list;
      lastTimersSig = "";
      renderTimers(Object.assign({}, state || {}, { alarms: alarmsCache }));
      if (okMsg) showToast(okMsg);
    } catch (e) {
      showToast("Будильники: " + e.message, true);
    }
  }

  function renderTimers(d) {
    const box = $("timerList");
    if (!box || !d) return;
    const timers = d.timers || d.activeTimers || [];
    if (Array.isArray(d.alarms)) alarmsCache = d.alarms;
    else if (Array.isArray(d.config?.alarms)) alarmsCache = d.config.alarms;

    const ring = d.ringingAlarm;
    if ($("alarmBanner")) {
      $("alarmBanner").hidden = !ring;
      if (ring) {
        if (ring.isTimer) {
          $("alarmBannerTitle").textContent = "Таймер сработал";
          $("alarmBannerSub").textContent = ring.label || "Время вышло";
          if ($("btnAlarmSnooze")) $("btnAlarmSnooze").textContent = "+5 мин";
        } else {
          $("alarmBannerTitle").textContent = `Будильник ${ring.time || ""}`;
          $("alarmBannerSub").textContent = ring.label || "Звонит сейчас";
          if ($("btnAlarmSnooze")) $("btnAlarmSnooze").textContent = "Отложить 5 мин";
        }
      }
    }

    const sig = JSON.stringify([timers, alarmsCache]);
    if (sig === lastTimersSig) return;
    lastTimersSig = sig;
    box.innerHTML = "";
    if (!timers.length && !alarmsCache.length) {
      box.innerHTML = '<div class="hint">Нет активных таймеров и будильников.</div>';
      return;
    }
    const row = (cls, time, sub, ctrl) => {
      const it = document.createElement("div");
      it.className = "timer-item " + cls;
      const main = document.createElement("div");
      main.className = "t-main";
      const t = document.createElement("span"); t.className = "t-time"; t.textContent = time;
      const s = document.createElement("span"); s.className = "t-sub"; s.textContent = sub;
      main.append(t, s);
      it.append(main, ...ctrl);
      box.appendChild(it);
    };
    timers.forEach((t) => {
      const b = document.createElement("button");
      b.className = "btn btn-sm";
      b.textContent = "Отменить";
      b.addEventListener("click", () => api("/api/timers/cancel", "POST", { id: t.id })
        .then((r) => { lastTimersSig = ""; renderTimers(Object.assign({}, state || {}, { timers: r.timers || [] })); showToast("Таймер отменён"); })
        .catch((e) => showToast("Таймер: " + e.message, true)));
      row("running", fmtSec(t.remainingSec), `Таймер${t.label ? " «" + t.label + "»" : ""} · из ${fmtSec(t.totalSec)}`, [b]);
    });
    alarmsCache.forEach((a, idx) => {
      const sw = document.createElement("input");
      sw.type = "checkbox";
      sw.checked = !!a.enabled;
      sw.setAttribute("aria-label", `Будильник ${a.time}`);
      sw.addEventListener("change", () => {
        const next = alarmsCache.map((x, i) => (i === idx ? Object.assign({}, x, { enabled: sw.checked }) : x));
        saveAlarms(next);
      });
      const del = document.createElement("button");
      del.className = "icon-btn";
      del.setAttribute("aria-label", `Удалить будильник ${a.time}`);
      del.replaceChildren(createSpriteImg("close", "sp-ico sp-ico-btn"));
      del.addEventListener("click", () => saveAlarms(alarmsCache.filter((_, i) => i !== idx), "Будильник удалён"));
      const soundDesc = a.musicQuery
        ? `Музыка: «${a.musicQuery}»`
        : (SOUND_RU[a.sound] || "Моя волна");
      row(a.enabled ? "" : "off", a.time || "--:--",
        `Будильник · ${daysLabel(a.days)} · ${soundDesc}${a.morning ? " · Плавный свет" : ""}${a.label ? " · " + a.label : ""}`, [sw, del]);
    });
  }

  let tmKind = "timer";
  document.querySelectorAll("#tmKind .seg").forEach((b) => b.addEventListener("click", () => {
    tmKind = b.dataset.kind;
    document.querySelectorAll("#tmKind .seg").forEach((x) => x.classList.toggle("active", x === b));
    if ($("tmTimerFields")) $("tmTimerFields").hidden = tmKind !== "timer";
    if ($("tmAlarmFields")) $("tmAlarmFields").hidden = tmKind !== "alarm";
    $("btnTmAdd").textContent = tmKind === "alarm" ? "Добавить будильник" : "Запустить таймер";
  }));
  document.querySelectorAll("#alDays .seg").forEach((b) => b.addEventListener("click", () => b.classList.toggle("active")));
  if ($("alSound") && $("alMusicRow")) {
    const syncAlMusicRow = () => {
      $("alMusicRow").hidden = $("alSound").value !== "music";
    };
    $("alSound").addEventListener("change", syncAlMusicRow);
    syncAlMusicRow();
  }
  if ($("btnTmAdd")) {
    $("btnTmAdd").addEventListener("click", async () => {
      if (tmKind === "timer") {
        const sec = (parseInt($("tmMin").value, 10) || 0) * 60 + (parseInt($("tmSec").value, 10) || 0);
        if (sec <= 0) { showToast("Укажите время таймера", true); return; }
        try {
          const r = await api("/api/timers", "POST", { seconds: sec, label: $("tmLabel").value.trim() });
          lastTimersSig = "";
          renderTimers(Object.assign({}, state || {}, { timers: r.timers || [] }));
          showToast("Таймер запущен: " + fmtSec(sec));
        } catch (e) { showToast("Таймер: " + e.message, true); }
      } else {
        const time = $("alTime").value;
        if (!/^\d{2}:\d{2}$/.test(time)) { showToast("Укажите время будильника", true); return; }
        const days = [...document.querySelectorAll("#alDays .seg")].map((b) => b.classList.contains("active"));
        const alSound = $("alSound").value;
        const musicQuery = (alSound === "music" && $("alMusicQuery")) ? $("alMusicQuery").value.trim() : "";
        const entry = { time, days, label: $("alLabel").value.trim(), enabled: true, sound: alSound, morning: $("alMorning").checked };
        if (musicQuery) entry.musicQuery = musicQuery;
        saveAlarms(alarmsCache.concat([entry]),
          `Будильник на ${time} · ${daysLabel(days)}`);
      }
    });
  }
  if ($("btnAlarmStop")) $("btnAlarmStop").addEventListener("click", () => api("/api/alarms/stop", "POST", {}).then(() => { $("alarmBanner").hidden = true; }).catch((e) => showToast(e.message, true)));
  if ($("btnAlarmSnooze")) $("btnAlarmSnooze").addEventListener("click", () => api("/api/alarms/snooze", "POST", { minutes: 5 }).then(() => { $("alarmBanner").hidden = true; showToast("Отложено на 5 минут"); }).catch((e) => showToast(e.message, true)));

  // ===================== Умный дом (Home Assistant) =====================
  const HA_ICONS = {
    light: "M9 18h6M10 21h4M12 3a6 6 0 0 0-4 10.5c.8.7 1 1.5 1 2.5h6c0-1 .2-1.8 1-2.5A6 6 0 0 0 12 3z",
    switch: "M12 3a9 9 0 1 0 0 18 9 9 0 0 0 0-18zM9.5 9v3M14.5 9v3M10 15.5h4",
    fan: "M12 12m-2 0a2 2 0 1 0 4 0 2 2 0 1 0-4 0M12 10c0-4 1-7 4-7s2 5-2 7M14 12c4 0 7 1 7 4s-5 2-7-2M12 14c0 4-1 7-4 7s-2-5 2-7M10 12c-4 0-7-1-7-4s5-2 7 2",
    cover: "M4 4h16M5 4v16M19 4v16M9 4v9M15 4v9",
    climate: "M3 7h18v8H3zM7 19l1-2M12 19v-2M17 19l-1-2",
    vacuum: "M12 3a9 9 0 1 0 0 18 9 9 0 0 0 0-18zM12 7.5a1.5 1.5 0 1 0 0 3 1.5 1.5 0 0 0 0-3z",
    media_player: "M3 5h18v12H3zM8 21h8"
  };
  const HA_ON = ["on", "open", "opening", "heat", "cool", "heat_cool", "auto", "dry", "fan_only", "cleaning", "playing"];
  let haEntities = [];
  let haRoom = "";
  let haLoading = false;

  function haSetup(show, reason) {
    if ($("haSetupCard")) $("haSetupCard").hidden = !show;
    if ($("haMain")) $("haMain").hidden = show;
    const ha = state?.config?.homeAssistant || {};
    if (show && $("haUrl") && !$("haUrl").value) $("haUrl").value = ha.url || "";
    if (show && reason && reason !== "not_configured") showToast("Home Assistant: " + reason, true);
  }

  let localHaTimer;
  let localHaRequest = false;

  function renderLocalHa(result) {
    $("haLocalCard").hidden = false;
    const texts = {
      not_installed: result.installerAvailable ?
        "Home Assistant можно установить на колонку." :
        "Установка Home Assistant недоступна в этой сборке OpenStation.",
      stopped: "Home Assistant остановлен.",
      starting: "Home Assistant запускается…",
      stopping: "Home Assistant останавливается…",
      start_failed: "Home Assistant завершился при запуске.",
      running: result.managed ? "Home Assistant работает." : "Home Assistant запущен отдельно.",
    };
    const operations = {
      checking: "Проверяем последнюю стабильную версию…",
      downloading: "Скачиваем и распаковываем официальный ARM64-образ… Это может занять до часа.",
      switching: "Переключаем версию Home Assistant и проверяем запуск…",
      rolling_back: "Возвращаем предыдущую версию и её настройки…",
      starting: "Home Assistant запускается…",
    };
    const errors = {
      installer_unavailable: "Загрузчик Home Assistant недоступен в этой сборке.",
      installer_download_failed: "Не удалось скачать загрузчик Home Assistant. Проверьте интернет и повторите.",
      directory_failed: "Не удалось открыть каталог Home Assistant.",
      disk_full: "Для установки или обновления требуется 4 ГиБ свободного места.",
      check_failed: "Не удалось проверить последнюю версию.",
      download_failed: "Не удалось скачать или распаковать образ.",
      version_unknown: "Не удалось определить версию Home Assistant.",
      stop_failed: "Не удалось остановить текущий Home Assistant. Обновление не применено.",
      start_failed: "Не удалось запустить Home Assistant.",
      reverted: "Новая версия не запустилась. Возвращены предыдущая версия и настройки.",
      recovery_failed: "Не удалось восстановить предыдущий запуск.",
      cleanup_failed: "Home Assistant запущен. Не удалось завершить очистку файлов обновления.",
      external_instance: "Сначала остановите отдельно запущенный Home Assistant.",
    };
    const actions = {
      not_installed: result.installerAvailable ? ["install", "Установить"] : null,
      stopped: ["start", "Запустить"],
      start_failed: ["start", "Повторить запуск"],
      running: result.managed ? ["stop", "Остановить"] : null,
    };
    const busy = localHaRequest || !!result.operation || ["starting", "stopping"].includes(result.state);
    $("haLocalStatus").textContent = operations[result.operation] || texts[result.state] || "";
    $("haLocalError").textContent = errors[result.error] || "";
    const versions = [];
    if (result.installedVersion) versions.push("Установлена " + result.installedVersion);
    if (result.latestVersion) {
      versions.push(result.installedVersion === result.latestVersion ?
        "Последняя стабильная версия" : "Последняя стабильная " + result.latestVersion);
    }
    $("haLocalVersion").textContent = versions.join(" · ");
    $("haLocalOnboarding").hidden = !result.onboardingPending;
    $("haLocalAuto").hidden = !(result.autostart && result.installedVersion);
    $("haLocalNote").hidden = !!result.installedVersion && result.state !== "not_installed";
    const free = Number(result.freeBytes || 0);
    $("haLocalFree").textContent = free > 0 ? " Сейчас свободно " + (free / 1073741824).toFixed(1) + " ГБ." : "";

    const button = $("haLocalAction");
    const action = actions[result.state];
    button.hidden = !action;
    button.disabled = busy;
    if (action) {
      button.dataset.action = action[0];
      button.textContent = action[1];
    }
    $("haLocalCheck").hidden = !result.installerAvailable;
    $("haLocalCheck").disabled = busy;
    $("haLocalUpdate").hidden = !result.installerAvailable || !result.installedVersion;
    $("haLocalUpdate").disabled = busy || !result.updateAvailable;
    const setup = $("haLocalSetup");
    const setupUrl = new URL("/", location.href);
    setupUrl.protocol = "http:";
    setupUrl.port = "8123";
    setup.href = setupUrl.href;
    setup.hidden = result.state !== "running";
  }

  function displayLocalHa(result) {
    renderLocalHa(result);
    clearTimeout(localHaTimer);
    if (result.operation || ["starting", "stopping"].includes(result.state)) {
      localHaTimer = setTimeout(() => loadLocalHa().catch(() => {}), 2500);
    }
  }

  async function loadLocalHa() {
    displayLocalHa(await api("/api/ha/local"));
  }

  for (const id of ["haLocalAction", "haLocalCheck", "haLocalUpdate"]) {
    $(id)?.addEventListener("click", async (event) => {
      if (localHaRequest) return;
      localHaRequest = true;
      const button = event.currentTarget;
      button.disabled = true;
      clearTimeout(localHaTimer);
      try {
        const result = await api("/api/ha/local", "POST", { action: button.dataset.action });
        localHaRequest = false;
        displayLocalHa(result);
      } catch (error) {
        localHaRequest = false;
        button.disabled = false;
        showToast(error.message, true);
      }
    });
  }

  async function loadHome() {
    loadLocalHa().catch(() => {});
    api("/api/zigbee/status").then((zb) => {
      if (state) state.zigbee = zb;
      applyZigbeeState(zb);
    }).catch(() => {});
    if (haLoading) return;
    haLoading = true;
    try {
      const r = await api("/api/ha/states");
      if (r.ok === false) { haSetup(true, r.error); return; }
      haEntities = Array.isArray(r) ? r : (r.entities || r.states || []);
      haSetup(false);
      if ($("haStatus")) {
        $("haStatus").textContent = `Home Assistant · ${haEntities.length} объектов`;
        $("haStatus").classList.remove("off");
      }
      renderHome();
    } catch (e) {
      haSetup(true, e.message);
    } finally {
      haLoading = false;
    }
  }

  function haStateText(e) {
    const s = e.state;
    if (e.domain === "light" && s === "on") return e.brightness_pct != null ? `Вкл · ${e.brightness_pct}%` : "Вкл";
    if (e.domain === "cover") return { open: "Открыто", closed: "Закрыто", opening: "Открывается", closing: "Закрывается" }[s] || s;
    if (e.domain === "vacuum") return { cleaning: "Убирает", docked: "На базе", returning: "Едет на базу", paused: "Пауза", idle: "Ждёт" }[s] || s;
    if (e.domain === "climate") return s === "off" ? "Выкл" : s;
    if (e.domain === "media_player") return { playing: "Играет", paused: "Пауза", off: "Выкл", idle: "Ждёт" }[s] || s;
    if (s === "unavailable") return "Недоступно";
    return s === "on" ? "Вкл" : s === "off" ? "Выкл" : s;
  }

  function haCall(domain, service, entity_id, tile) {
    if (tile) tile.classList.add("busy");
    return api("/api/ha/service", "POST", { domain, service, entity_id })
      .then(() => setTimeout(loadHome, 600))
      .catch((err) => { showToast("Home Assistant: " + err.message, true); if (tile) tile.classList.remove("busy"); });
  }

  function haToggle(e, tile) {
    const on = HA_ON.includes(e.state);
    if (e.domain === "cover") return haCall("cover", on ? "close_cover" : "open_cover", e.entity_id, tile);
    if (e.domain === "vacuum") return haCall("vacuum", e.state === "cleaning" ? "return_to_base" : "start", e.entity_id, tile);
    if (e.domain === "climate") return haCall("climate", on ? "turn_off" : "turn_on", e.entity_id, tile);
    if (e.domain === "media_player") return haCall("media_player", "media_play_pause", e.entity_id, tile);
    return haCall(e.domain, "toggle", e.entity_id, tile);
  }

  function renderHome() {
    const areas = [...new Set(haEntities.map((e) => e.area).filter(Boolean))];
    if (haRoom && !areas.includes(haRoom)) haRoom = "";
    const inRoom = (e) => !haRoom || e.area === haRoom;

    const rooms = $("haRooms");
    if (rooms) {
      rooms.innerHTML = "";
      ["", ...areas].forEach((a) => {
        const b = document.createElement("button");
        b.className = "seg" + (a === haRoom ? " active" : "");
        b.textContent = a || "Все";
        b.addEventListener("click", () => { haRoom = a; renderHome(); });
        rooms.appendChild(b);
      });
      rooms.hidden = !areas.length;
    }

    const scenes = haEntities.filter((e) => e.domain === "scene" || e.domain === "script");
    if ($("haScenesCard")) $("haScenesCard").hidden = !scenes.length;
    const sc = $("haScenes");
    if (sc) {
      sc.innerHTML = "";
      scenes.forEach((e) => {
        const b = document.createElement("button");
        b.className = "seg";
        b.textContent = e.name || e.entity_id;
        b.addEventListener("click", () => haCall(e.domain, "turn_on", e.entity_id).then(() => showToast("Сценарий: " + (e.name || e.entity_id))));
        sc.appendChild(b);
      });
    }

    const grid = $("haDevices");
    if (grid) {
      grid.innerHTML = "";
      haEntities.filter((e) => HA_ICONS[e.domain] && inRoom(e)).forEach((e) => {
        const on = HA_ON.includes(e.state);
        const b = document.createElement("button");
        b.className = "device" + (on ? " on" : "");
        b.setAttribute("aria-pressed", on ? "true" : "false");
        b.innerHTML = `<svg class="ico" width="26" height="26" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="${HA_ICONS[e.domain]}"/></svg>`;
        const meta = document.createElement("span");
        meta.style.cssText = "display:flex;flex-direction:column;gap:2px";
        const n = document.createElement("span"); n.className = "d-name"; n.textContent = e.name || e.entity_id;
        const st = document.createElement("span"); st.className = "d-state"; st.textContent = haStateText(e);
        meta.append(n, st);
        if (e.area && !haRoom) { const ar = document.createElement("span"); ar.className = "d-area"; ar.textContent = e.area; meta.append(ar); }
        b.appendChild(meta);
        if (e.state !== "unavailable") b.addEventListener("click", () => haToggle(e, b));
        grid.appendChild(b);
      });
      if (!grid.children.length) grid.innerHTML = '<div class="hint">Нет управляемых устройств' + (haRoom ? " в этой комнате" : "") + ".</div>";
    }

    const sens = $("haSensors");
    if (sens) {
      sens.innerHTML = "";
      haEntities.filter((e) => (e.domain === "sensor" || e.domain === "binary_sensor") && inRoom(e)).forEach((e) => {
        let val = `${e.state}${e.unit ? " " + e.unit : ""}`;
        if (e.domain === "binary_sensor") {
          const on = e.state === "on";
          val = e.device_class === "motion" ? (on ? "Движение" : "Тихо") : (on ? "Открыто" : "Закрыто");
        }
        const c = document.createElement("div");
        c.className = "sensor";
        const n = document.createElement("span"); n.className = "s-name"; n.textContent = e.name || e.entity_id;
        const v = document.createElement("span"); v.className = "s-val"; v.textContent = val;
        c.append(n, v);
        sens.appendChild(c);
      });
    }
  }

  if ($("btnHaSave")) {
    $("btnHaSave").addEventListener("click", async () => {
      const url = $("haUrl").value.trim().replace(/\/+$/, "");
      const token = $("haToken").value.trim();
      if (!/^https?:\/\//.test(url)) { showToast("Адрес должен начинаться с http:// или https://", true); return; }
      const patch = { homeAssistant: { url } };
      if (token) patch.homeAssistant.token = token;
      const r = await pushPartialConfig(patch, "Home Assistant сохранён");
      if (r) { $("haToken").value = ""; loadHome(); }
    });
  }
  if ($("btnHaReconfig")) $("btnHaReconfig").addEventListener("click", () => haSetup(true));

  // ===================== Встроенный Zigbee 3.0 Хаб =====================
  let lastZigbeeSig = "";

  function applyZigbeeState(zb) {
    house.zigbee(zb);
    const card = $("zigbeeCard");
    if (!card) return;
    if (!zb || !zb.hardwarePresent) {
      const expectedHw = !!(zb && zb.expectedByHardware);
      if ($("zbBadge")) {
        $("zbBadge").className = expectedHw ? "badge warn" : "badge";
        $("zbBadge").textContent = expectedHw ? "Требуется UART / DTB" : "Нет радиомодуля";
      }
      if ($("zbMetaHint")) {
        $("zbMetaHint").textContent = (zb && zb.diagnosticError)
          ? zb.diagnosticError
          : "Аппаратный Zigbee-модуль (/dev/zigbee_uart) на этой ревизии станции не обнаружен (версия без Zigbee, например YNDX-0008).";
      }
      if ($("zbControlsRow")) $("zbControlsRow").hidden = true;
      if ($("zbDevicesGrid")) $("zbDevicesGrid").innerHTML = "";
      if ($("zbEmptyHint")) $("zbEmptyHint").hidden = true;
      return;
    }

    if ($("zbControlsRow")) $("zbControlsRow").hidden = false;
    const ready = !!zb.ready;
    const pj = !!zb.permitJoin;
    const rem = zb.permitJoinRemainingSec || 0;
    const ch = zb.channel || 15;
    const devs = Array.isArray(zb.devices) ? zb.devices : [];

    if ($("zbBadge")) {
      $("zbBadge").className = "badge " + (ready ? (pj ? "live" : "ok") : "");
      $("zbBadge").textContent = ready
        ? (pj ? `Поиск (${rem}с) · Канал ${ch}` : `Готов · Канал ${ch} · ${devs.length} устр.`)
        : "Инициализация...";
    }
    if ($("zbMetaHint")) {
      const uart = zb.uartPath ? ` · ${zb.uartPath}` : "";
      const ncp = zb.ncpVersion ? ` · ${zb.ncpVersion.split(";")[0]}` : "";
      const diag = !ready && zb.diagnosticError ? ` · ${zb.diagnosticError}` : "";
      $("zbMetaHint").textContent = `IEEE: ${zb.ieee || "--"} · PAN: ${zb.panId || "--"}${uart}${ncp}${diag}`;
    }
    if ($("btnZbPermitJoin")) {
      $("btnZbPermitJoin").disabled = !ready;
      $("btnZbPermitJoin").textContent = pj ? `Идёт поиск (${rem}с) · Стоп` : "Поиск устройств (120с)";
      $("btnZbPermitJoin").className = "btn btn-sm " + (pj ? "btn-danger" : "btn-accent");
    }
    if ($("zbChannelSelect") && document.activeElement !== $("zbChannelSelect")) {
      $("zbChannelSelect").value = String(ch);
    }

    const grid = $("zbDevicesGrid");
    if (!grid) return;
    if (document.activeElement && grid.contains(document.activeElement) &&
        /^(INPUT|SELECT|TEXTAREA)$/.test(document.activeElement.tagName)) {
      return;
    }
    const sig = JSON.stringify(devs);
    if (sig === lastZigbeeSig) return;
    lastZigbeeSig = sig;
    grid.innerHTML = "";
    if ($("zbEmptyHint")) $("zbEmptyHint").hidden = devs.length > 0;

    devs.forEach((d) => {
      const st = d.state || {};
      const box = document.createElement("div");
      box.className = "device" + (st.on ? " on" : "");
      box.style.cssText = "display:flex;flex-direction:column;align-items:stretch;gap:8px;text-align:left;cursor:default;";

      const top = document.createElement("div");
      top.className = "row-between";
      const nm = document.createElement("span");
      nm.className = "d-name";
      nm.textContent = d.name || d.ieee;
      const dot = document.createElement("span");
      dot.className = "badge " + (d.online ? "ok" : "");
      dot.textContent = d.online ? `LQI ${d.lqi || 0}` : "Офлайн";
      top.append(nm, dot);

      const sub = document.createElement("div");
      sub.className = "d-state";
      const parts = [];
      if (d.model) parts.push(d.model);
      else parts.push(d.shortAddr || d.ieee);
      if (typeof st.temperature === "number") parts.push(`${st.temperature.toFixed(1)}°C`);
      if (typeof st.targetTemperature === "number") parts.push(`🎯 ${st.targetTemperature.toFixed(1)}°C`);
      if (st.hvacMode) parts.push(st.hvacMode === "heat" ? "Нагрев" : (st.hvacMode === "off" ? "Выкл" : st.hvacMode));
      if (typeof st.humidity === "number") parts.push(`${Math.round(st.humidity)}%`);
      if (typeof st.voltage === "number") parts.push(Math.round(st.voltage)+" В");
      if (typeof st.power === "number") parts.push(`${Math.round(st.power)} Вт`);
      if (typeof st.battery === "number") parts.push(`🔋${st.battery}%`);
      if (typeof st.contact === "boolean") parts.push(st.contact ? "Закрыто" : "Открыто");
      if (typeof st.occupancy === "boolean" && st.occupancy) parts.push("Движение");
      if (st.action) {
        const labels = {single:"Одно нажатие", double:"Два нажатия", triple:"Три нажатия",
          quadruple:"Четыре нажатия", quintuple:"Пять нажатий", many:"Несколько нажатий",
          hold:"Удержание", release:"Отпускание"};
        parts.push(labels[st.action] || st.action);
      }
      if (typeof st.on === "boolean" && !st.hvacMode && parts.length <= 1) parts.push(st.on ? "Вкл" : "Выкл");
      sub.textContent = parts.join(" · ");

      const act = document.createElement("div");
      act.style.cssText = "display:flex;flex-wrap:wrap;gap:6px;align-items:center;";
      if (d.category === "thermostat" || typeof st.targetTemperature === "number") {
        const curT = typeof st.targetTemperature === "number" ? st.targetTemperature : 22.0;
        const isYndx = /YNDX[-]?00518/i.test(String(d.model || "") + " " + String(d.name || ""));
        const maxT = isYndx ? 30.0 : 40.0;
        const minus = document.createElement("button");
        minus.type = "button";
        minus.className = "btn btn-sm";
        minus.textContent = "−0.5°";
        minus.addEventListener("click", () => {
          const nv = Math.round(Math.max(5.0, curT - 0.5) * 10);
          api("/api/zigbee/device/control", "POST", { ieee: d.ieee, command: "target_temp", value: nv })
            .then((r) => { lastZigbeeSig = ""; applyZigbeeState(r); })
            .catch((e) => showToast("Zigbee: " + e.message, true));
        });
        const plus = document.createElement("button");
        plus.type = "button";
        plus.className = "btn btn-sm";
        plus.textContent = "+0.5°";
        plus.addEventListener("click", () => {
          const nv = Math.round(Math.min(maxT, curT + 0.5) * 10);
          api("/api/zigbee/device/control", "POST", { ieee: d.ieee, command: "target_temp", value: nv })
            .then((r) => { lastZigbeeSig = ""; applyZigbeeState(r); })
            .catch((e) => showToast("Zigbee: " + e.message, true));
        });
        const inp = document.createElement("input");
        inp.type = "number";
        inp.min = "5";
        inp.max = String(maxT);
        inp.step = "0.5";
        inp.value = curT.toFixed(1);
        inp.style.cssText = "width:64px;height:30px;padding:0 6px;border-radius:8px;border:1px solid var(--border);background:var(--surface2);color:var(--text);font-size:0.85rem;";
        const setBtn = document.createElement("button");
        setBtn.type = "button";
        setBtn.className = "btn btn-sm";
        setBtn.textContent = "Установить";
        setBtn.addEventListener("click", () => {
          const v = parseFloat(inp.value);
          if (!Number.isFinite(v) || v < 5.0 || v > maxT) {
            showToast("Температура должна быть от 5 до " + maxT + " °C", true);
            return;
          }
          const nv = Math.round(v * 10);
          api("/api/zigbee/device/control", "POST", { ieee: d.ieee, command: "target_temp", value: nv })
            .then((r) => { lastZigbeeSig = ""; applyZigbeeState(r); })
            .catch((e) => showToast("Zigbee: " + e.message, true));
        });
        const mode = document.createElement("select");
        mode.className = "btn btn-sm";
        mode.setAttribute("aria-label", "Режим термостата");
        mode.title = "На YNDX-00518 нагрев открывает клапан. Для регулирования температуры выберите Авто.";
        const current = st.on === false ? "off" : st.hvacMode;
        const choices = [["off", "Выкл", 0], ["auto", "Авто", 1], ["heat", "Нагрев", 4]];
        if (current === "cool") choices.push(["cool", "Охлаждение", 3]);
        if (!choices.some(([key]) => key === current)) {
          const unknown = new Option("Режим", "", true, true);
          unknown.disabled = true;
          mode.add(unknown);
        }
        for (const [key, title, code] of choices) {
          mode.add(new Option(title, String(code), false, key === current));
        }
        const previous = mode.value;
        mode.addEventListener("change", async () => {
          mode.disabled = true;
          try {
            const r = await api("/api/zigbee/device/control", "POST", {
              ieee: d.ieee, command: "hvac_mode", value: Number(mode.value)
            });
            lastZigbeeSig = "";
            applyZigbeeState(r);
            showToast("Команда отправлена. Режим обновится после ответа термостата.");
          } catch (e) {
            mode.value = previous;
            showToast("Zigbee: " + e.message, true);
          } finally {
            mode.disabled = false;
          }
        });
        inp.setAttribute("aria-label", "Целевая температура, °C");
        act.append(minus, inp, plus, setBtn, mode);
      } else if (typeof st.on === "boolean" || d.category === "light" || d.category === "switch" || d.category === "plug") {
        const tg = document.createElement("button");
        tg.type = "button";
        tg.className = "btn btn-sm " + (st.on ? "btn-accent" : "");
        tg.textContent = st.on ? "Выключить" : "Включить";
        tg.addEventListener("click", () => {
          api("/api/zigbee/device/control", "POST", { ieee: d.ieee, command: "toggle" })
            .then((r) => applyZigbeeState(r))
            .catch((e) => showToast("Zigbee: " + e.message, true));
        });
        act.appendChild(tg);
      }
      if (d.category === "light" && typeof st.brightness === "number") {
        const sl = document.createElement("input");
        sl.type = "range";
        sl.min = "1";
        sl.max = "100";
        sl.value = String(st.brightness);
        sl.style.width = "88px";
        sl.addEventListener("change", () => {
          api("/api/zigbee/device/control", "POST", { ieee: d.ieee, command: "brightness", value: parseInt(sl.value, 10) })
            .then((r) => applyZigbeeState(r))
            .catch((e) => showToast("Zigbee: " + e.message, true));
        });
        act.appendChild(sl);
      }

      const ren = document.createElement("button");
      ren.type = "button";
      ren.className = "btn btn-sm";
      ren.textContent = "Имя";
      ren.addEventListener("click", () => {
        const nextName = prompt("Новое имя Zigbee-устройства:", d.name || "");
        if (!nextName || !nextName.trim()) return;
        api("/api/zigbee/device/rename", "POST", { ieee: d.ieee, name: nextName.trim() })
          .then((r) => { lastZigbeeSig = ""; applyZigbeeState(r); })
          .catch((e) => showToast("Zigbee: " + e.message, true));
      });

      const del = document.createElement("button");
      del.type = "button";
      del.className = "btn btn-sm";
      del.textContent = "Удалить";
      del.addEventListener("click", () => {
        api("/api/zigbee/device/remove", "POST", { ieee: d.ieee })
          .then((r) => { lastZigbeeSig = ""; applyZigbeeState(r); })
          .catch((e) => showToast("Zigbee: " + e.message, true));
      });

      if (d.category === "button" && ["lumi.remote.b1acn02", "WXKG13LM"].includes(d.model)) {
        const setup = document.createElement("button");
        setup.type = "button";
        setup.className = "btn btn-sm";
        setup.textContent = "Настроить нажатия";
        setup.addEventListener("click", async () => {
          setup.disabled = true;
          try {
            await api("/api/zigbee/device/interview", "POST", {ieee: d.ieee});
            showToast("Нажмите кнопку несколько раз, чтобы она приняла настройки");
          } catch (e) {
            showToast("Zigbee: " + e.message, true);
          } finally {
            setup.disabled = false;
          }
        });
        act.appendChild(setup);
      }
      act.append(ren, del);
      box.append(top, sub, act);
      grid.appendChild(box);
    });
  }

  if ($("btnZbPermitJoin")) {
    $("btnZbPermitJoin").addEventListener("click", () => {
      const active = !!(state?.zigbee?.permitJoin);
      api("/api/zigbee/permit_join", "POST", { seconds: active ? 0 : 120 })
        .then((r) => {
          if (state) state.zigbee = r;
          applyZigbeeState(r);
          showToast(active ? "Поиск Zigbee остановлен" : "Режим сопряжения Zigbee включён на 2 мин");
        })
        .catch((e) => showToast("Zigbee: " + e.message, true));
    });
  }
  if ($("zbChannelSelect")) {
    $("zbChannelSelect").addEventListener("change", () => {
      const ch = parseInt($("zbChannelSelect").value, 10) || 15;
      api("/api/zigbee/channel", "POST", { channel: ch })
        .then((r) => {
          if (state) state.zigbee = r;
          applyZigbeeState(r);
          showToast("Канал Zigbee изменён на " + ch);
        })
        .catch((e) => showToast("Zigbee: " + e.message, true));
    });
  }
  if ($("btnZbRefresh")) {
    $("btnZbRefresh").addEventListener("click", () => {
      api("/api/zigbee/status")
        .then((r) => { lastZigbeeSig = ""; applyZigbeeState(r); })
        .catch((e) => showToast("Zigbee: " + e.message, true));
    });
  }

  // ===================== Wi-Fi / Bluetooth Misc Revision Repair =====================
  let selectedMiscRevision = "";
  let selectedRestoreDt = "";
  let miscInfo = null;
  let miscStatusRequest = 0;
  let miscModalAutoShown = false;
  let miscFlashInFlight = false;

  function formatMiscRevLabel(rev) {
    if (rev === "0008_00052") return "0008 / 00052 (Intel)";
    if (rev === "0008_ti") return "ранняя 0008 (TI)";
    if (rev === "00053") return "00053 (Realtek / Unisoc)";
    return "не определена";
  }

  function miscBlockReason(mr) {
    if (!mr?.miscReadable) return "Не удалось прочитать misc. Обновите диагностику.";
    if (mr.miscKind === "other") return "В misc есть служебная команда. Запись недоступна.";
    if (mr.flashing || miscFlashInFlight) return "Запись уже выполняется.";
    if (state?.ota?.busy || state?.ota?.awaitingBoot) return "Дождитесь завершения обновления.";
    return "";
  }

  function savedProfileActive(mr) {
    return !!mr?.restoreDtId && mr.restoreDtId === mr.currentDtId && mr.loadedDtId === mr.restoreDtId;
  }

  function selectMiscRevision(rev, restoreDt = "") {
    selectedRestoreDt = restoreDt;
    $("btnMiscRestore").classList.toggle("active",!!restoreDt);
    $("btnMiscRestore").setAttribute("aria-pressed",String(!!restoreDt));
    selectedMiscRevision = (rev === "0008_00052" || rev === "00053" || rev === "0008_ti") ? rev : "";
    document.querySelectorAll("#miscRevCards .misc-rev-card").forEach((c) => {
      c.classList.toggle("active", !restoreDt && c.dataset.rev === selectedMiscRevision);
    });
    if ($("miscTiVariantRow")) $("miscTiVariantRow").style.display = selectedMiscRevision === "0008_ti" && !restoreDt ? "" : "none";
    if ($("btnMiscFlashConfirm")) {
      $("btnMiscFlashConfirm").disabled = !selectedMiscRevision || !!miscBlockReason(miscInfo);
      $("btnMiscFlashConfirm").textContent = restoreDt ? "Восстановить и перезагрузить" : "Прошить misc и перезагрузить";
    }
  }

  function renderMiscDiagIntoModal(mr) {
    if (!mr) return;
    miscInfo = mr;
    const block = miscBlockReason(mr);
    const restore = $("btnMiscRestore");
    const hasSaved = !!(mr.restoreDtId && mr.restoreRevision);
    const same = savedProfileActive(mr);
    if (selectedRestoreDt && (!hasSaved || mr.restoreDtId !== selectedRestoreDt || same))
      selectMiscRevision("");
    restore.hidden = !hasSaved || same;
    restore.disabled = !!block || !hasSaved || same;
    restore.textContent = "Выбрать " + formatMiscRevLabel(mr.restoreRevision);
    const source = mr.restoreFromImage ? "Профиль из старой копии misc" : "Профиль до изменения";
    $("miscRestoreHint").textContent = block || (same
      ? "Сохранённый профиль " + mr.restoreDtId + " уже активен."
      : hasSaved ? source + " — " + mr.restoreDtId + ". Восстановится только профиль оборудования. Заводская ОС не устанавливается."
      : "Прежний профиль не удалось подтвердить. Выберите его вручную ниже, только если точно знаете, какой работал до смены. По номеру 0008 определить профиль нельзя.");
    $("btnMiscFlashConfirm").disabled = !selectedMiscRevision || !!block;
    const rec = mr.recommendedRevision || "";
    if ($("miscRec0008")) $("miscRec0008").style.display = rec === "0008_00052" ? "inline-flex" : "none";
    if ($("miscRec00053")) $("miscRec00053").style.display = rec === "00053" ? "inline-flex" : "none";
    if ($("miscRecTi")) $("miscRecTi").style.display = rec === "0008_ti" ? "inline-flex" : "none";

    const badge = $("miscModalBadge");
    if (badge) {
      if (mr.flashing || miscFlashInFlight) {
        badge.textContent = "Прошивка misc...";
        badge.className = "badge warn";
      } else if (mr.needsRepair) {
        badge.textContent = "Требуется проверка";
        badge.className = "badge warn";
      } else {
        badge.textContent = "Wi-Fi и BT работают";
        badge.className = "badge ok";
      }
    }

    const diag = $("miscDiagBanner");
    if (diag) {
      const chipLabel = mr.chip === "intel" ? "Intel 7265" : (mr.chip === "realtek" ? "Realtek 8822ES" : (mr.chip === "unisoc" ? "Unisoc UWE5621" : "не определён"));
      diag.textContent =
        `Wi-Fi: ${mr.wifiOk ? "OK" : "не работает"} · Bluetooth: ${mr.btOk ? "OK" : "не работает"} · ` +
        `DT: ${mr.currentDtId || "?"} (${formatMiscRevLabel(mr.currentRevision)})` +
        (mr.loadedDtId && mr.loadedDtId !== mr.currentDtId ? ` · загружен DTB ${mr.loadedDtId}` : "") +
        ` · Чип: ${chipLabel}` +
        (rec ? ` · Рекомендуется: ${formatMiscRevLabel(rec)}` : "") +
        (mr.tiAudio && rec !== "0008_ti"
          ? " · Нет ответа от усилителей. Это не подтверждает наличие TI. Не меняйте профиль только из-за отсутствия звука."
          : "");
      diag.className = "status-banner " + (mr.needsRepair ? "warn" : "ok");
    }
    const legacy = $("miscLegacyBanner");
    if (legacy) {
      const isLegacy = mr.miscKind === "legacy";
      legacy.style.display = isLegacy ? "" : "none";
      if (isLegacy && $("miscLegacyText")) {
        $("miscLegacyText").textContent =
          `В misc записан старый образ: он подменяет параметры загрузки (серийник ${mr.legacySerial || "шаблонный"}, ` +
          "без MAC-адреса, recovery и сброс к заводским не работают). Универсальный misc оставит станции её собственный " +
          "серийник и MAC, ревизия платы сохранится. Изменения применятся после перезагрузки.";
      }
    }

  }

  function openMiscRepairModal(mr) {
    const modal = $("miscRepairModal");
    if (!modal) return;
    selectMiscRevision("");
    renderMiscDiagIntoModal(mr || {});
    modal.querySelector(".misc-modal-body").scrollTop = 0;
    if ($("miscFlashBanner")) {
      $("miscFlashBanner").style.display = "none";
      $("miscFlashBanner").textContent = "";
    }
    modal.style.display = "flex";
  }

  async function closeMiscRepairModal(sendDismiss) {
    if (miscFlashInFlight) return;
    ++miscStatusRequest;
    const modal = $("miscRepairModal");
    if (modal) modal.style.display = "none";
    miscModalAutoShown = true;
    try { sessionStorage.setItem("os_misc_dismissed", "1"); } catch {}
    if (sendDismiss) {
      try { await api("/api/misc/dismiss", "POST", {}); } catch {}
    }
  }

  function handleMiscRepairState(mr) {
    if (!mr) return;
    if ($("miscStatusHint")) {
      const chipLabel = mr.chip === "intel" ? "Intel" : (mr.chip === "realtek" ? "Realtek" : (mr.chip === "unisoc" ? "Unisoc" : "не определён"));
      const kind = { legacy: "старый образ", universal: "универсальный", empty: "пусто (штатно)" }[mr.miscKind] || "";
      $("miscStatusHint").textContent =
        `DT: ${mr.currentDtId || "?"} · чип: ${chipLabel} · Wi-Fi: ${mr.wifiOk ? "OK" : "Нет"} · BT: ${mr.btOk ? "OK" : "Нет"}` +
        (kind ? ` · misc: ${kind}` : "");
    }
    if ($("miscRepairModal")?.style.display === "flex") {
      renderMiscDiagIntoModal(mr);
    }
    let locallyDismissed = false;
    try { locallyDismissed = sessionStorage.getItem("os_misc_dismissed") === "1"; } catch {}
    if (mr.showPopup && !miscModalAutoShown && !locallyDismissed && !miscFlashInFlight) {
      miscModalAutoShown = true;
      selectedMiscRevision = "";
      openMiscRepairModal(mr);
    }
  }

  document.querySelectorAll("#miscRevCards .misc-rev-card").forEach((card) => {
    card.addEventListener("click", () => selectMiscRevision(card.dataset.rev || ""));
  });
  $("btnMiscRestore").onclick = () => {
    if (!miscBlockReason(miscInfo) && miscInfo.restoreDtId && !savedProfileActive(miscInfo))
      selectMiscRevision(miscInfo.restoreRevision,miscInfo.restoreDtId);
  };
  async function openMiscSettings(chooseSaved) {
    if (miscFlashInFlight) return;
    const request = ++miscStatusRequest;
    openMiscRepairModal(state?.miscRepair);
    try {
      const fresh = await api("/api/misc/status");
      if (request !== miscStatusRequest) return;
      if (state) state.miscRepair = fresh;
      renderMiscDiagIntoModal(fresh);
      if (chooseSaved && !selectedMiscRevision && !$("btnMiscRestore").disabled)
        selectMiscRevision(fresh.restoreRevision,fresh.restoreDtId);
    } catch {
      if (request === miscStatusRequest) renderMiscDiagIntoModal({});
    }
  }
  $("btnOpenMiscModal").onclick = () => openMiscSettings(false);
  $("btnOpenMiscRestore").onclick = () => openMiscSettings(true);
  if ($("btnMiscClose")) $("btnMiscClose").addEventListener("click", () => closeMiscRepairModal(true));
  if ($("btnMiscDismiss")) $("btnMiscDismiss").addEventListener("click", () => closeMiscRepairModal(true));
  if ($("btnMiscConvert")) {
    $("btnMiscConvert").addEventListener("click", async () => {
      const btn = $("btnMiscConvert");
      btn.disabled = true;
      try {
        const r = await api("/api/misc/convert", "POST", { confirm: true });
        showToast(r.converted ? "misc переведён на универсальный — перезагрузите станцию" : (r.detail || "Без изменений"));
        const fresh = await api("/api/misc/status");
        if (state) state.miscRepair = fresh;
        renderMiscDiagIntoModal(fresh);
      } catch (e) {
        showToast("Ошибка: " + (e?.message || e), true);
      } finally {
        btn.disabled = false;
      }
    });
  }
  if ($("btnMiscFlashConfirm")) {
    $("btnMiscFlashConfirm").addEventListener("click", async () => {
      if (!selectedMiscRevision || miscBlockReason(miscInfo)) return;
      const restoring = !!selectedRestoreDt;
      const rev = selectedMiscRevision;
      const label = formatMiscRevLabel(rev);
      const body = { revision: rev, confirm: true };
      if (restoring) body.dtId = selectedRestoreDt;
      else if (rev === "0008_ti") body.dtId = $("miscTiVariant").value;
      const target = label + (body.dtId ? " · " + body.dtId : "");
      const message = (restoring ? "Вернуть сохранённый профиль " : "Установить профиль вручную ") +
        target + "?\n\nСейчас — " + (miscInfo.loadedDtId || miscInfo.currentDtId || "неизвестно") +
        ".\nСтанция сразу перезагрузится. При неверном выборе могут пропасть Wi-Fi, Bluetooth и звук. " +
        "Проверьте доступ по Ethernet. Продолжить?";
      if (!confirm(message)) return;
      miscFlashInFlight = true;
      $("btnMiscRestore").disabled = $("btnMiscConvert").disabled = $("btnMiscClose").disabled = true;
      $("miscTiVariant").disabled = true;
      document.querySelectorAll("#miscRevCards button").forEach(el => {el.disabled = true;});
      $("btnMiscFlashConfirm").disabled = true;
      if ($("btnMiscDismiss")) $("btnMiscDismiss").disabled = true;
      const fb = $("miscFlashBanner");
      if (fb) {
        fb.style.display = "block";
        fb.className = "status-banner warn";
        fb.textContent = `Прошивка misc для ревизии ${formatMiscRevLabel(selectedMiscRevision)}...`;
      }
      try {
        const r = await api(restoring ? "/api/misc/restore" : "/api/misc/flash", "POST", body);
        if (!r.ok) throw Error(r.error || "Запись отменена");
        if (fb) {
          fb.className = "status-banner ok";
          fb.textContent = r.rebooting
            ? `misc прошит (${formatMiscRevLabel(selectedMiscRevision)}), станция перезагружается (~35 сек)...`
            : `misc прошит: ${r.detail || "OK"}`;
        }
        showToast("misc прошит, станция перезагружается...");
      } catch (e) {
        miscFlashInFlight = false;
        $("btnMiscConvert").disabled = $("btnMiscClose").disabled = false;
        $("miscTiVariant").disabled = false;
        document.querySelectorAll("#miscRevCards button").forEach(el => {el.disabled = false;});
        selectMiscRevision("");
        renderMiscDiagIntoModal(miscInfo || {});
        if ($("btnMiscDismiss")) $("btnMiscDismiss").disabled = false;
        if (fb) {
          fb.className = "status-banner err";
          fb.textContent = "Ошибка прошивки misc: " + (e?.message || e);
        }
        showToast("Ошибка прошивки misc: " + (e?.message || e), true);
      }
    });
  }

  function wakewordServiceUrl(locationLike) {
    const protocol = locationLike?.protocol || "http:";
    const host = locationLike?.hostname || "";
    return `${protocol}//${host}:8780/`;
  }
  function wakewordFrameSrc(current, next, reload) {
    if (!next) return current || "";
    if (!reload && current) return current;
    return next;
  }
  function livePersonaRuntime(plugins) {
    const list = Array.isArray(plugins) ? plugins : plugins?.plugins;
    const item = Array.isArray(list) ? list.find(plugin => plugin && plugin.id === "live-personas") : null;
    const runtime = item?.runtime || {};
    return { enabled: runtime.enabled === true };
  }
  function describeWakeword(state) {
    const words = Array.isArray(state?.words) ? state.words : [];
    const shown = words.map(word => word?.name).filter(Boolean);
    if (!shown.length) return "Сервис доступен · слов пока нет";
    return "Сервис доступен · " + shown.join(", ");
  }
  function airplayControl(item) {
    if (!item) return { hidden: false, disabled: true, pressed: false, label: "Статус недоступен", action: "" };
    if (item.state === "unsupported") {
      return { hidden: false, disabled: true, pressed: false, label: item.message || "Недоступен", action: "" };
    }
    const action = item.state === "running" ? "stop" : item.installed ? "start" : "install";
    const label = {
      running: "Включён",
      stopped: "Выключен",
      installing: "Установка…",
      missing: "Установить",
      error: "Ошибка",
    }[item.state] || "Неизвестно";
    return {
      hidden: false,
      disabled: item.state === "installing",
      pressed: item.state === "running",
      label,
      action,
    };
  }
  const mediaReceiverRows = [
    ["airplay", "Airplay", "В AirPlay на устройстве в той же сети выберите «Яндекс станция Макс»."],
  ];
  let mediaReceiverTimer;
  let mediaReceiverRefreshing = false;
  let mediaReceiverAction = false;

  function paintAirplay(item, installing) {
    const view = airplayControl(item);
    const dash = $("btnQuickAirplay");
    const small = $("dashAirplay");
    if (dash) {
      dash.hidden = view.hidden;
      dash.disabled = view.hidden || view.disabled || installing || mediaReceiverAction || !view.action;
      dash.setAttribute("aria-pressed", String(view.pressed));
      dash.title = view.label;
      if (small) small.textContent = view.label;
      dash.onclick = () => {
        if (!view.action || dash.disabled) return;
        toggleReceiver("airplay", view.action, "AirPlay 2");
      };
    }
    return view;
  }
  async function toggleReceiver(key, action, label) {
    if (mediaReceiverAction || !action) return;
    mediaReceiverAction = true;
    if ($("btnQuickAirplay")) $("btnQuickAirplay").disabled = true;
    for (const [, name] of mediaReceiverRows) {
      const button = $("media" + name + "Toggle");
      if (button) button.disabled = true;
    }
    try {
      await api("/api/music/receivers", "POST", { receiver: key, action });
      if (label) {
        if (action === "start") showToast(label + " включён");
        else if (action === "stop") showToast(label + " выключен");
        else if (action === "install") showToast("Установка " + label + " запущена…");
      }
    } catch (error) {
      showToast(error.message || "Не удалось переключить приёмник", true);
    } finally {
      mediaReceiverAction = false;
      refreshMediaReceivers();
    }
  }
  async function refreshMediaReceivers() {
    if ((!$("mediaReceivers") && !$("btnQuickAirplay")) || mediaReceiverRefreshing || mediaReceiverAction) return;
    clearTimeout(mediaReceiverTimer);
    mediaReceiverRefreshing = true;
    try {
      const data = await api("/api/music/receivers");
      const installing = mediaReceiverRows.some(([key]) => data[key]?.state === "installing");
      paintAirplay(data.airplay, installing);
      for (const [key, suffix, instructions] of mediaReceiverRows) {
        const item = data[key];
        const status = $("media" + suffix + "Status");
        const button = $("media" + suffix + "Toggle");
        if (!status || !button) continue;
        const current = item?.state;
        const text = {
          missing: "Требуется установка",
          installing: "Скачивание и установка…",
          running: instructions,
          stopped: "Выключен",
          error: "Приёмник не отвечает",
        };
        status.textContent = item?.message || text[current] || "Статус недоступен";
        button.hidden = !item || current === "unsupported" || current === "installing";
        button.disabled = installing;
        const action = current === "running" ? "stop" : item?.installed ? "start" : "install";
        button.textContent = { install: "Установить", start: "Включить", stop: "Выключить" }[action];
        button.onclick = () => toggleReceiver(key, action, key === "airplay" ? "AirPlay 2" : suffix);
      }
      if (installing) mediaReceiverTimer = setTimeout(refreshMediaReceivers, 1500);
    } catch (_) {
      const dash = $("btnQuickAirplay");
      if (dash) {
        dash.hidden = false;
        dash.disabled = true;
        dash.setAttribute("aria-pressed", "false");
        if ($("dashAirplay")) $("dashAirplay").textContent = "Статус недоступен";
      }
      for (const [, suffix] of mediaReceiverRows) {
        if ($("media" + suffix + "Status")) $("media" + suffix + "Status").textContent = "Статус недоступен";
        if ($("media" + suffix + "Toggle")) $("media" + suffix + "Toggle").hidden = true;
      }
      mediaReceiverTimer = setTimeout(refreshMediaReceivers, 5000);
    } finally {
      mediaReceiverRefreshing = false;
    }
  }

  let currentMusicProvider = "yandex";
  let providerChoice = 0;
  let musicServices = [];
  let providerWrites = Promise.resolve();
  const musicDeepLink = new URLSearchParams(location.search).get("music");
  const spotifyDeepLink = musicDeepLink === "spotify";
  const soundCloudDeepLink = musicDeepLink === "soundcloud";
  const radioDeepLink = musicDeepLink === "radio";
  let openSpotifyFromLink = spotifyDeepLink;
  let openSoundCloudFromLink = soundCloudDeepLink;
  let openRadioFromLink = radioDeepLink;

  let radioStations = [];
  let radioOnlineStations = [];
  let radioHiddenPresetsCount = 0;
  let radioLastStationId = "";
  let radioGenre = "all";
  let radioRevision = -1;
  let radioLoaded = false;

  function renderRadioList() {
    const box = $("radioStationList");
    if (!box) return;
    const m = state?.music || {};
    const activeId = (m.sourceType === "radio" && typeof m.trackId === "string" && m.trackId.startsWith("radio:"))
      ? m.trackId.slice(6)
      : "";
    const filterQ = ($("radioSearchInput")?.value || "").trim().toLowerCase();

    let items = [];
    if (radioGenre === "online") {
      items = radioOnlineStations;
    } else {
      items = radioStations.filter((st) => {
        if (radioGenre === "fav" && !st.favorite) return false;
        if (radioGenre !== "all" && radioGenre !== "fav" &&
            (st.genre || "").toLowerCase() !== radioGenre.toLowerCase()) return false;
        if (filterQ) {
          const hay = `${st.name || ""} ${st.genre || ""} ${st.codec || ""}`.toLowerCase();
          if (!hay.includes(filterQ)) return false;
        }
        return true;
      });
    }

    box.textContent = "";
    if (!items.length) {
      const empty = document.createElement("div");
      empty.className = "hint";
      empty.textContent = radioGenre === "online"
        ? "Введите название или жанр и нажмите «Найти в мире»."
        : "В этом фильтре пока нет станций.";
      box.appendChild(empty);
    } else {
      for (const st of items) {
        const row = document.createElement("div");
        const isCurrent = activeId && st.id === activeId;
        row.className = "radio-item" + (isCurrent ? " active" : "");

        const info = document.createElement("div");
        info.className = "radio-item-info";
        const nameEl = document.createElement("div");
        nameEl.className = "radio-item-name";
        nameEl.textContent = (st.favorite ? "★ " : "") + (st.name || "Без названия");
        const metaEl = document.createElement("div");
        metaEl.className = "radio-item-meta";
        const parts = [];
        if (st.genre) parts.push(st.genre);
        if (st.codec) parts.push(st.bitrate > 0 ? `${st.codec} ${st.bitrate}k` : st.codec);
        if (st.country) parts.push(st.country);
        if (isCurrent && m.playing) parts.push("в эфире");
        metaEl.textContent = parts.join(" · ");
        info.appendChild(nameEl);
        info.appendChild(metaEl);

        const acts = document.createElement("div");
        acts.className = "radio-item-actions";

        const favBtn = document.createElement("button");
        favBtn.type = "button";
        favBtn.className = "radio-icon-btn" + (st.favorite ? " fav" : "");
        favBtn.textContent = radioGenre === "online" ? "+ Мои" : (st.favorite ? "★" : "☆");
        favBtn.title = radioGenre === "online" ? "Сохранить станцию" : "Избранное";
        favBtn.addEventListener("click", (ev) => {
          ev.stopPropagation();
          toggleRadioStationFavorite(st, radioGenre === "online");
        });
        acts.appendChild(favBtn);

        if (radioGenre !== "online") {
          const delBtn = document.createElement("button");
          delBtn.type = "button";
          delBtn.className = "radio-icon-btn";
          delBtn.textContent = "×";
          delBtn.title = st.custom ? "Удалить станцию" : "Скрыть встроенную станцию";
          delBtn.addEventListener("click", (ev) => {
            ev.stopPropagation();
            removeRadioStation(st);
          });
          acts.appendChild(delBtn);
        }

        row.appendChild(info);
        row.appendChild(acts);
        row.addEventListener("click", () => playRadioStation(st));
        box.appendChild(row);
      }
    }

    if ($("radioCatalogMeta")) {
      $("radioCatalogMeta").textContent = radioGenre === "online"
        ? `Найдено в мире: ${radioOnlineStations.length}`
        : `Станций в каталоге: ${radioStations.length}`;
    }
    if ($("btnRadioResetDefaults")) {
      $("btnRadioResetDefaults").hidden = radioHiddenPresetsCount <= 0;
    }
  }

  function applyRadioPlaybackState(m) {
    m = m || {};
    const isRadio = m.sourceType === "radio";
    const stEl = $("radioNowStation");
    const trEl = $("radioNowTrack");
    const ban = $("radioStatusBanner");
    const btnT = $("btnRadioToggle");
    const btnF = $("btnRadioFav");

    if (stEl) {
      stEl.textContent = isRadio ? (m.sourceLabel || "Интернет-радио") : "Интернет-радио";
    }
    if (trEl) {
      if (!isRadio) {
        trEl.textContent = "Выберите станцию из списка или найдите в мире";
      } else if (m.error) {
        trEl.textContent = m.error;
      } else if (m.buffering) {
        trEl.textContent = "Подключение к потоку...";
      } else if (m.title) {
        trEl.textContent = (m.artist && m.artist !== m.sourceLabel) ? `${m.artist} — ${m.title}` : m.title;
      } else {
        trEl.textContent = "Прямой эфир";
      }
    }
    if (ban) {
      if (isRadio && m.error) {
        setSpriteText(ban, "warn", m.error);
        ban.className = "status-banner warn";
      } else if (isRadio && m.buffering) {
        setSpriteText(ban, "hourglass", `Буферизация: ${m.sourceLabel || "Радио"}...`);
        ban.className = "status-banner warn";
      } else if (isRadio && m.playing) {
        const codec = m.codecLabel ? ` · ${m.codecLabel}` : "";
        setSpriteText(ban, "antenna", `В эфире: ${m.sourceLabel || "Радио"}${codec}`);
        ban.className = "status-banner ok";
      } else if (isRadio && m.paused) {
        setSpriteText(ban, "pause", `Пауза: ${m.sourceLabel || "Радио"}`);
        ban.className = "status-banner";
      } else {
        ban.textContent = "Готово · выберите станцию или скажите «Алиса, включи радио»";
        ban.className = "status-banner";
      }
    }
    if (btnT) {
      const playing = isRadio && (m.playing || m.buffering);
      setSpriteText(btnT, playing ? "pause" : "play", playing ? "Пауза" : "Играть");
    }
    if (btnF) {
      const liked = isRadio && !!m.liked;
      btnF.textContent = liked ? "★" : "☆";
      btnF.classList.toggle("btn-accent", liked);
    }
    if (currentMusicProvider === "radio" && radioLoaded) {
      renderRadioList();
    }
  }

  async function loadRadioState() {
    try {
      const data = await api("/api/radio/state");
      radioStations = Array.isArray(data.stations) ? data.stations : [];
      radioLastStationId = data.lastStationId || "";
      radioHiddenPresetsCount = Number(data.hiddenPresetsCount || 0);
      if (typeof data.revision === "number") radioRevision = data.revision;
      radioLoaded = true;
      renderRadioList();
      if (data.music) applyRadioPlaybackState(data.music);
    } catch (e) {
      if ($("radioStatusBanner")) {
        setSpriteText($("radioStatusBanner"), "warn", "Ошибка загрузки списка радио: " + e.message);
      }
    }
  }

  function handleRadioRevision(rev) {
    if (typeof rev !== "number" || rev <= 0) return;
    if (rev !== radioRevision) {
      radioRevision = rev;
      if (currentMusicProvider === "radio") loadRadioState();
      else radioLoaded = false;
    }
  }

  async function playRadioStation(st) {
    try {
      const res = await api("/api/radio/play", "POST", {
        id: st.id || "",
        url: st.url,
        name: st.name,
        genre: st.genre || ""
      });
      if (!res.ok) throw new Error(res.error || "Ошибка запуска");
      showToast("Радио: " + (st.name || "поток"));
    } catch (e) {
      showToast("Ошибка радио: " + e.message, true);
    }
  }

  async function sendRadioCommand(action) {
    try {
      const res = await api("/api/radio/command", "POST", { action });
      if (res && res.ok === false) throw new Error(res.error || "Сервис не ответил");
    } catch (e) {
      showToast("Ошибка радио: " + e.message, true);
    }
  }

  async function toggleRadioStationFavorite(st, addOnline) {
    try {
      const body = addOnline
        ? {
            action: "add",
            name: st.name,
            url: st.url,
            genre: st.genre || "Мир",
            codec: st.codec || "",
            bitrate: st.bitrate || 0,
            favorite: true
          }
        : {
            action: "favorite",
            id: st.id,
            favorite: !st.favorite
          };
      const res = await api("/api/radio/stations", "POST", body);
      radioStations = Array.isArray(res.stations) ? res.stations : radioStations;
      radioHiddenPresetsCount = Number(res.hiddenPresetsCount || 0);
      if (typeof res.revision === "number") radioRevision = res.revision;
      renderRadioList();
      showToast(addOnline ? `Сохранено: ${st.name}` : (!st.favorite ? `В избранном: ${st.name}` : "Убрано из избранного"));
    } catch (e) {
      showToast("Ошибка радио: " + e.message, true);
    }
  }

  async function removeRadioStation(st) {
    try {
      const res = await api("/api/radio/stations", "POST", { action: "delete", id: st.id });
      radioStations = Array.isArray(res.stations) ? res.stations : radioStations;
      radioHiddenPresetsCount = Number(res.hiddenPresetsCount || 0);
      if (typeof res.revision === "number") radioRevision = res.revision;
      renderRadioList();
      showToast(st.custom ? "Станция удалена" : "Встроенная станция скрыта");
    } catch (e) {
      showToast("Ошибка удаления: " + e.message, true);
    }
  }

  async function searchRadioOnline() {
    const q = ($("radioSearchInput")?.value || "").trim();
    const onlineBtn = $("radioGenreFilter")?.querySelector('[data-genre="online"]');
    if (onlineBtn) {
      radioGenre = "online";
      $("radioGenreFilter").querySelectorAll("[data-genre]").forEach((b) => {
        b.classList.toggle("active", b.dataset.genre === "online");
      });
    }
    if ($("radioCatalogMeta")) $("radioCatalogMeta").textContent = "Поиск в Radio-Browser...";
    try {
      const data = await api(`/api/radio/search?q=${encodeURIComponent(q)}&limit=30`);
      radioOnlineStations = Array.isArray(data.stations) ? data.stations : [];
      renderRadioList();
    } catch (e) {
      showToast("Ошибка поиска Radio-Browser: " + e.message, true);
    }
  }

  async function addCustomRadioStation() {
    const name = ($("radioAddName")?.value || "").trim();
    const genre = ($("radioAddGenre")?.value || "").trim();
    const url = ($("radioAddUrl")?.value || "").trim();
    if (!name || !url) {
      showToast("Укажите название и URL потока", true);
      return;
    }
    try {
      const res = await api("/api/radio/stations", "POST", { action: "add", name, genre, url, favorite: true });
      radioStations = Array.isArray(res.stations) ? res.stations : radioStations;
      if (typeof res.revision === "number") radioRevision = res.revision;
      if ($("radioAddName")) $("radioAddName").value = "";
      if ($("radioAddGenre")) $("radioAddGenre").value = "";
      if ($("radioAddUrl")) $("radioAddUrl").value = "";
      if (radioGenre === "online") {
        radioGenre = "all";
        $("radioGenreFilter")?.querySelectorAll("[data-genre]").forEach((b) => {
          b.classList.toggle("active", b.dataset.genre === "all");
        });
      }
      renderRadioList();
      showToast(`Станция добавлена: ${name}`);
    } catch (e) {
      showToast("Не удалось добавить: " + e.message, true);
    }
  }

  if ($("btnRadioPrev")) $("btnRadioPrev").addEventListener("click", () => sendRadioCommand("prev"));
  if ($("btnRadioToggle")) $("btnRadioToggle").addEventListener("click", () => sendRadioCommand("toggle"));
  if ($("btnRadioStop")) $("btnRadioStop").addEventListener("click", () => sendRadioCommand("stop"));
  if ($("btnRadioNext")) $("btnRadioNext").addEventListener("click", () => sendRadioCommand("next"));
  if ($("btnRadioTv")) $("btnRadioTv").addEventListener("click", () => sendRadioCommand("open"));
  if ($("btnRadioFav")) {
    $("btnRadioFav").addEventListener("click", () => {
      const m = state?.music || {};
      const activeId = (m.sourceType === "radio" && typeof m.trackId === "string" && m.trackId.startsWith("radio:"))
        ? m.trackId.slice(6)
        : radioLastStationId;
      const st = radioStations.find((s) => s.id === activeId);
      if (st) toggleRadioStationFavorite(st, false);
    });
  }
  if ($("radioGenreFilter")) {
    $("radioGenreFilter").addEventListener("click", (ev) => {
      const btn = ev.target.closest("[data-genre]");
      if (!btn) return;
      radioGenre = btn.dataset.genre || "all";
      $("radioGenreFilter").querySelectorAll("[data-genre]").forEach((b) => {
        b.classList.toggle("active", b === btn);
      });
      if (radioGenre === "online" && radioOnlineStations.length === 0) {
        searchRadioOnline();
      } else {
        renderRadioList();
      }
    });
  }
  if ($("radioSearchInput")) {
    $("radioSearchInput").addEventListener("input", () => {
      if (radioGenre !== "online") renderRadioList();
    });
    $("radioSearchInput").addEventListener("keydown", (ev) => {
      if (ev.key === "Enter") searchRadioOnline();
    });
  }
  if ($("btnRadioOnlineSearch")) $("btnRadioOnlineSearch").addEventListener("click", searchRadioOnline);
  if ($("btnRadioAdd")) $("btnRadioAdd").addEventListener("click", addCustomRadioStation);
  if ($("btnRadioResetDefaults")) {
    $("btnRadioResetDefaults").addEventListener("click", async () => {
      try {
        const res = await api("/api/radio/stations", "POST", { action: "reset_defaults" });
        radioStations = Array.isArray(res.stations) ? res.stations : radioStations;
        radioHiddenPresetsCount = Number(res.hiddenPresetsCount || 0);
        renderRadioList();
        showToast("Встроенные станции восстановлены");
      } catch (e) {
        showToast("Ошибка: " + e.message, true);
      }
    });
  }

  function setSpotifyFrameVisibility() {
    const frame = $("musicSpotify");
    if (frame && frame.hasAttribute("src")) {
      frame.contentWindow?.postMessage({
        type: "openstation-spotify-visibility",
        active: currentMusicProvider === "spotify" && $("tab-music").classList.contains("active"),
      }, location.origin);
    }
    const scFrame = $("musicSoundCloud");
    if (scFrame && scFrame.hasAttribute("src")) {
      scFrame.contentWindow?.postMessage({
        type: "openstation-sc-visibility",
        active: currentMusicProvider === "soundcloud" && $("tab-music").classList.contains("active"),
      }, location.origin);
    }
  }

  function renderMusicProvider(provider) {
    currentMusicProvider = provider || "yandex";
    const spotify = currentMusicProvider === "spotify";
    const soundcloud = currentMusicProvider === "soundcloud";
    const radio = currentMusicProvider === "radio";
    $("tab-music").classList.toggle("spotify-selected", spotify || (currentMusicProvider !== "yandex" && !soundcloud && !radio));
    $("tab-music").classList.toggle("soundcloud-selected", soundcloud);
    $("tab-music").classList.toggle("radio-selected", radio);
    $("musicYandexLogin").hidden = currentMusicProvider !== "yandex";
    renderPluginMusic();
    const frame = $("musicSpotify");
    frame.hidden = !spotify;
    if (spotify && !frame.hasAttribute("src")) frame.src = "/spotify.html";
    const scFrame = $("musicSoundCloud");
    if (scFrame) {
      scFrame.hidden = !soundcloud;
      if (soundcloud && !scFrame.hasAttribute("src")) scFrame.src = "/soundcloud.html";
    }
    if ($("musicRadio")) $("musicRadio").hidden = !radio;
    if (radio && !radioLoaded) loadRadioState();
    $("musicProvider").querySelectorAll("[data-provider]").forEach((btn) => {
      const active = btn.dataset.provider === currentMusicProvider;
      btn.classList.toggle("active", active);
      btn.setAttribute("aria-pressed", String(active));
    });
    setSpotifyFrameVisibility();
  }

  async function syncMusicProvider() {
    let overrideProvider = "";
    if (openSpotifyFromLink) {
      openSpotifyFromLink = false;
      overrideProvider = "spotify";
    } else if (openSoundCloudFromLink) {
      openSoundCloudFromLink = false;
      overrideProvider = "soundcloud";
    } else if (openRadioFromLink) {
      openRadioFromLink = false;
      overrideProvider = "radio";
    }
    if (overrideProvider) renderMusicProvider(overrideProvider);
    const choice = providerChoice;
    try {
      await providerWrites;
      const data = await api("/api/music/provider");
      if (choice === providerChoice) {
        musicServices = data.services || [];
        const group = $("musicProvider"); group.replaceChildren();
        for (const service of musicServices) {
          const btn = document.createElement("button"); btn.type = "button"; btn.className = "seg";
          btn.dataset.provider = service.id; btn.textContent = service.name; group.append(btn);
        }
        renderMusicProvider(overrideProvider || data.provider);
      }
    } catch (_) {}
  }

  $("musicProvider").addEventListener("click", (event) => {
    const button = event.target.closest("[data-provider]");
    if (!button) return;
    const provider = button.dataset.provider;
    const choice = ++providerChoice;
    renderMusicProvider(provider);
    providerWrites = providerWrites.then(async () => {
      try { await api("/api/music/provider", "POST", { provider }); }
      catch (error) {
        if (choice === providerChoice) {
          showToast(error.message, true);
          try { const saved = await api("/api/music/provider"); renderMusicProvider(saved.provider); } catch (_) {}
        }
      }
    });
  });
  function renderPluginMusic() {
    const panel = $("musicPlugin"); if (!panel) return;
    panel.hidden = ["yandex", "spotify", "soundcloud", "radio"].includes(currentMusicProvider);
    if (panel.hidden) return;
    panel.replaceChildren();
    const service = musicServices.find(s => s.id === currentMusicProvider);
    const title = document.createElement("h3"); title.textContent = service?.name || "Выбранный сервис недоступен"; panel.append(title);
    const hint = document.createElement("p"); hint.className = "hint";
    hint.textContent = "Выбран для новых запусков. Голосовые команды «пауза» и «дальше» управляют текущим проигрывателем."; panel.append(hint);
    if (!service) return;
    const status = document.createElement("p"); status.setAttribute("aria-live", "polite"); panel.append(status);
    const buttons = document.createElement("div"); buttons.className = "btn-row"; panel.append(buttons);
    async function command(action, extra = {}) {
      buttons.querySelectorAll("button").forEach(b => b.disabled = true);
      try { await api("/api/music/control", "POST", {service: service.id, action, ...extra}); await refresh(); }
      catch(e) { showToast(e.message, true); }
      finally { buttons.querySelectorAll("button").forEach(b => b.disabled = false); }
    }
    for (const [action,label] of [["play_my_wave","Включить музыку"],["prev","Назад"],["play","Продолжить"],["pause","Пауза"],["next","Дальше"],["stop","Стоп"]]) {
      if (!service.actions.includes(action)) continue;
      const b = document.createElement("button"); b.type="button"; b.className="btn btn-sm"; b.textContent=label;
      b.addEventListener("click", () => command(action)); buttons.append(b);
    }
    if(service.actions.includes("play_query")) {
      const form=document.createElement("form"), input=document.createElement("input"), b=document.createElement("button");
      form.className="input-send-row"; input.placeholder="Название песни"; input.setAttribute("aria-label","Найти песню"); b.textContent="Включить"; b.className="btn btn-sm";
      form.append(input,b); panel.append(form); form.addEventListener("submit", async e=>{e.preventDefault();if(input.value.trim()){b.disabled=true;await command("play_query",{query:input.value.trim()});b.disabled=false;}});
    }
    async function refresh() {
      try { const data=await api("/api/music/services"), state=data.services.find(s=>s.id===service.id)?.status;
        if (!panel.contains(status)) return;
        status.textContent=state?.ok ? ({playing:"Играет",paused:"На паузе",idle:"Остановлено"}[state.state] || "") + (state.title ? ": " + state.title : "") : "Не удалось получить состояние сервиса";
      } catch (_) { status.textContent="Сервис недоступен"; }
    }
    refresh();
  }
  $("musicSpotify").addEventListener("load", setSpotifyFrameVisibility);
  if ($("musicSoundCloud")) $("musicSoundCloud").addEventListener("load", setSpotifyFrameVisibility);
  window.addEventListener("message", (event) => {
    const frame = $("musicSpotify");
    const scFrame = $("musicSoundCloud");
    if (event.origin === location.origin && frame && event.source === frame.contentWindow &&
        event.data?.type === "openstation-spotify-height") {
      const height = Number(event.data.height);
      if (Number.isFinite(height)) frame.style.height = Math.max(280, Math.min(height, 14000)) + "px";
    }
    if (event.origin === location.origin && scFrame && event.source === scFrame.contentWindow &&
        event.data?.type === "openstation-sc-height") {
      const height = Number(event.data.height);
      if (Number.isFinite(height)) scFrame.style.height = Math.max(280, Math.min(height, 14000)) + "px";
    }
  });

  let wakewordOpened = false;
  let wakewordUp = false;
  function applyPersonaVoiceMode(runtime) {
    const next = !!runtime?.enabled;
    personaStudioOwns = next;
    const manual = $("manualVoiceFields");
    if (manual) manual.hidden = next;
    const card = $("wakewordCard");
    if (card) card.classList.toggle("studio", next);
    const toggle = $("wakewordToggle");
    if (toggle) toggle.disabled = next;
    if (next && toggle && toggle.getAttribute("aria-expanded") !== "true") openWakeword(false);
  }
  async function probeWakeword() {
    const base = wakewordServiceUrl(location);
    const summary = $("wakewordSummary");
    const unavailable = $("wakewordUnavailable");
    if ($("btnOpenWakewordTab")) $("btnOpenWakewordTab").href = base;
    let up = false;
    try {
      await fetch(base, { mode: "no-cors", cache: "no-store" });
      up = true;
    } catch { up = false; }
    let text = up ? "Сервис доступен · слова внутри обучения" : "Сервис не запущен";
    if (up) {
      for (const url of ["/api/wakeword/state", base + "api/state"]) {
        try {
          const res = await fetch(url, { cache: "no-store" });
          if (!res.ok) continue;
          text = describeWakeword(await res.json());
          break;
        } catch { /* cross-origin state stays inside the trainer */ }
      }
    }
    wakewordUp = up;
    if (summary) summary.textContent = text;
    if (unavailable) unavailable.hidden = up;
    const frame = $("wakewordFrame");
    const wrap = $("wakewordFrameWrap");
    const show = up && wakewordOpened;
    if (frame) frame.hidden = !show;
    if (wrap) wrap.hidden = !show;
    return up;
  }
  function openWakeword(reload) {
    const toggle = $("wakewordToggle");
    const panel = $("wakewordPanel");
    const frame = $("wakewordFrame");
    if (!toggle || !panel || !frame) return;
    toggle.setAttribute("aria-expanded", "true");
    panel.hidden = false;
    const nextSrc = wakewordServiceUrl(location) + "?embed=1";
    const kept = wakewordFrameSrc(frame.getAttribute("src") || "", wakewordUp ? nextSrc : "", reload);
    if (wakewordUp && kept && kept !== (frame.getAttribute("src") || "")) {
      frame.src = kept;
      wakewordOpened = true;
    } else if (frame.getAttribute("src")) {
      wakewordOpened = true;
    }
    const show = wakewordUp && wakewordOpened;
    frame.hidden = !show;
    if ($("wakewordFrameWrap")) $("wakewordFrameWrap").hidden = !show;
  }
  function mountWakeword() {
    const toggle = $("wakewordToggle");
    if (!toggle) return;
    probeWakeword();
    toggle.addEventListener("click", () => {
      if (personaStudioOwns) return;
      const open = toggle.getAttribute("aria-expanded") === "true";
      if (open) {
        toggle.setAttribute("aria-expanded", "false");
        if ($("wakewordPanel")) $("wakewordPanel").hidden = true;
        return;
      }
      openWakeword(false);
      probeWakeword();
    });
    if ($("wakewordRetry")) {
      $("wakewordRetry").addEventListener("click", () => {
        openWakeword(true);
        probeWakeword();
      });
    }
  }
  let personaCheckAt = 0;
  async function syncPersonaStudio() {
    const now = Date.now();
    if (now - personaCheckAt < 4000) return;
    personaCheckAt = now;
    try {
      applyPersonaVoiceMode(livePersonaRuntime(await api("/api/plugins")));
    } catch { /* keep the last known studio state; do not write voice settings */ }
  }
  window.addEventListener("openstation-personas", (event) => {
    personaCheckAt = Date.now();
    applyPersonaVoiceMode(event.detail || {});
  });
  mountWakeword();
  const house = window.createHouse({api,showToast,haCall,loadHome});
  const panel = window.createStationPanel({api,switchTab,showToast,pushSystemVolume,loadApps,safeMediaUrl});
  async function init() {
    let savedTab = null;
    try { savedTab = localStorage.getItem("os_tab"); } catch {}
    switchTab((openSpotifyFromLink || openSoundCloudFromLink || openRadioFromLink) ? "music" : (savedTab || "overview"));
    try {
      const s = await api("/api/status");
      setConn(true);
      applyTelemetry(s, true);
      const hs = parseWizardHashStep();
      if (hs || isPostOtaValid(s) || (s.config?.setupCompleted === false && !sessionStorage.getItem("os_wiz_dismissed"))) {
        openWizard(hs || 1);
      }
      loadApps();
      syncMusicProvider();
    } catch {
      setConn(false);
      showToast("Нет связи со станцией, переподключение...", true);
    }
    connectWs();
  }

  init();
})();

