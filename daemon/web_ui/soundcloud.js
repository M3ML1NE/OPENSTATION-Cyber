(() => {
  "use strict";

  const byId = (id) => document.getElementById(id);
  const tv = new URLSearchParams(location.search).get("tv") === "1";
  document.body.classList.toggle("spotify-tv", tv);

  let section = "discover";
  let loggedIn = false;
  let currentTrack = null;
  let currentItems = [];
  let playlistReturnItems = null;
  let nextCursor = "";
  let inPlaylistView = false;
  let seekDrag = false;
  let pollTimer = null;
  let visible = document.visibilityState !== "hidden";
  let refreshPending = false;
  let actionPending = false;
  let browseSeq = 0;

  let playPosBaseMs = 0;
  let playPosAtMs = 0;
  let playDurMs = 0;
  let playIsActive = false;

  const pluralTracks = (n) => {
    const a = Math.abs(Number(n) || 0) % 100;
    const m = a % 10;
    const w = (a >= 11 && a <= 14) ? "треков" : (m === 1 ? "трек" : (m >= 2 && m <= 4 ? "трека" : "треков"));
    return n + " " + w;
  };
  const safeHttpUrl = (u) => {
    if (typeof u !== "string") return "";
    const t = u.trim();
    return /^https?:\/\//i.test(t) ? t : "";
  };
  const thumbUrl = (u) => {
    const clean = safeHttpUrl(u);
    if (!clean) return "";
    const qIdx = clean.indexOf("?");
    const base = qIdx >= 0 ? clean.slice(0, qIdx) : clean;
    const qs = qIdx >= 0 ? clean.slice(qIdx) : "";
    return base.replace(/-t500x500\.(jpg|jpeg|png|webp)$/i, "-t120x120.$1") + qs;
  };

  async function api(path, body) {
    const opts = body === undefined ? { credentials: "same-origin" } : {
      method: "POST",
      credentials: "same-origin",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(body),
    };
    const r = await fetch(path, opts);
    const data = await r.json().catch(() => ({}));
    if (!r.ok || data.ok === false) throw new Error(data.error || "Ошибка запроса к SoundCloud");
    return data;
  }

  function reportHeight() {
    if (parent !== window) {
      const main = document.querySelector("main");
      const h = main ? Math.ceil(main.scrollHeight) + 4 : document.documentElement.scrollHeight;
      parent.postMessage({ type: "openstation-sc-height", height: h }, location.origin);
    }
  }

  if (parent !== window) {
    const mainEl = document.querySelector("main");
    if (window.ResizeObserver && mainEl) {
      new ResizeObserver(reportHeight).observe(mainEl);
    }
    window.addEventListener("resize", reportHeight);
  }

  function showNotice(msg) {
    byId("scNotice").textContent = msg || "";
    byId("scNotice").hidden = !msg;
    reportHeight();
  }

  function fmtTime(ms) {
    const s = Math.floor(Math.max(0, ms || 0) / 1000);
    return Math.floor(s / 60) + ":" + String(s % 60).padStart(2, "0");
  }

  function updateClockUi() {
    if (seekDrag || !currentTrack) return;
    const elapsed = playIsActive ? Math.max(0, performance.now() - playPosAtMs) : 0;
    const dur = Math.max(1000, playDurMs || 1000);
    const pos = Math.min(dur, playPosBaseMs + elapsed);
    byId("scSeek").max = String(dur);
    byId("scSeek").value = String(Math.round(pos));
    byId("scPosition").textContent = fmtTime(pos);
    byId("scDuration").textContent = fmtTime(dur);
  }

  function renderPlayback(music) {
    const isSc = music && music.sourceType === "soundcloud" && (music.playing || music.paused || music.buffering || music.title);
    if (!isSc) {
      currentTrack = null;
      playIsActive = false;
      playPosBaseMs = 0;
      playDurMs = 0;
      byId("scTitle").textContent = "Музыка SoundCloud";
      byId("scArtist").textContent = "Тренды, поиск без входа, личная лента и лайки аккаунта.";
      byId("scCover").hidden = true;
      byId("scTrackLink").hidden = true;
      byId("scTransport").hidden = true;
      reportHeight();
      return;
    }
    currentTrack = {
      id: music.trackId || "",
      title: music.title || "",
      artist: music.artist || "",
      liked: !!music.liked,
    };
    byId("scTitle").textContent = music.title || "SoundCloud";
    byId("scArtist").textContent = (music.artist || "SoundCloud") + (music.buffering ? " · загрузка..." : "");
    const cov = safeHttpUrl(music.coverUrl);
    const img = byId("scCover");
    if (cov) {
      img.onerror = () => { img.hidden = true; img.removeAttribute("src"); };
      if (img.getAttribute("src") !== cov) img.src = cov;
      img.hidden = false;
    } else {
      img.hidden = true;
      img.removeAttribute("src");
    }
    const perm = safeHttpUrl(music.permalinkUrl || (music.currentTrack && music.currentTrack.permalinkUrl));
    const linkEl = byId("scTrackLink");
    if (perm) {
      linkEl.href = perm;
      linkEl.hidden = false;
    } else {
      linkEl.removeAttribute("href");
      linkEl.hidden = true;
    }
    byId("scTransport").hidden = false;
    const ppBtn = byId("scPlayPause");
    if (music.buffering && !music.playing && !music.paused) {
      ppBtn.textContent = "Загрузка...";
    } else {
      ppBtn.textContent = music.playing ? "Пауза" : "Играть";
    }
    playDurMs = Math.max(1000, music.durationMs || 1000);
    playPosBaseMs = Math.min(playDurMs, music.positionMs || 0);
    playPosAtMs = performance.now();
    playIsActive = !!music.playing && !music.paused && !music.buffering;
    updateClockUi();
    const heart = byId("scLikeBtn").querySelector("img");
    if (heart) heart.src = music.liked ? "/sprites/heart_fill.svg" : "/sprites/heart.svg";
    reportHeight();
  }

  function renderAccount(st) {
    loggedIn = !!(st && st.loggedIn);
    byId("scLogin").hidden = loggedIn;
    byId("scLinked").hidden = !loggedIn;
    if (loggedIn) {
      byId("scUserName").textContent = st.fullName || st.username || "Аккаунт SoundCloud";
      byId("scUserSub").textContent = "@" + (st.username || "") + " · лайки, лента и плейлисты активны";
      const av = byId("scAvatar");
      const avUrl = safeHttpUrl(st.avatarUrl);
      if (avUrl) {
        av.onerror = () => { av.hidden = true; av.removeAttribute("src"); };
        if (av.getAttribute("src") !== avUrl) av.src = avUrl;
        av.hidden = false;
      } else {
        av.hidden = true;
      }
    }
    reportHeight();
  }

  function renderItems(items, append = false, cursor = "") {
    const incoming = Array.isArray(items) ? items : [];
    currentItems = append ? currentItems.concat(incoming) : incoming;
    nextCursor = cursor || "";
    const moreRow = byId("scMoreRow");
    if (moreRow) moreRow.hidden = !nextCursor;

    const list = byId("scList");
    if (!append) while (list.firstChild) list.removeChild(list.firstChild);
    byId("scEmpty").hidden = currentItems.length > 0;
    const baseIdx = append ? (currentItems.length - incoming.length) : 0;
    incoming.forEach((item, localIdx) => {
      const idx = baseIdx + localIdx;
      const row = document.createElement("div");
      row.className = "sp-result";
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "sp-item";
      const art = safeHttpUrl(item.artworkUrl);
      const thumb = thumbUrl(art);
      if (thumb) {
        const im = document.createElement("img");
        let triedFull = (thumb === art);
        im.src = thumb;
        im.alt = "";
        im.loading = "lazy";
        im.onerror = () => {
          if (!triedFull) {
            triedFull = true;
            im.src = art;
            return;
          }
          const ph = document.createElement("span");
          ph.className = "sp-art-placeholder";
          im.replaceWith(ph);
        };
        btn.appendChild(im);
      } else {
        const ph = document.createElement("span");
        ph.className = "sp-art-placeholder";
        btn.appendChild(ph);
      }
      const txt = document.createElement("span");
      txt.className = "sp-item-text";
      const tEl = document.createElement("strong");
      tEl.textContent = item.title || "Без названия";
      const sEl = document.createElement("span");
      sEl.className = "hint";
      if (item.kind === "playlist") {
        sEl.textContent = (item.artist || "SoundCloud") + (item.trackCount ? " · " + pluralTracks(item.trackCount) : "");
      } else {
        const tag = item.drmProtected ? " · Go+ DRM" : (item.snip ? " · фрагмент" : "");
        sEl.textContent = (item.artist || "SoundCloud") + (item.durationMs ? ` · ${fmtTime(item.durationMs)}` : "") + tag;
      }
      txt.append(tEl, sEl);
      btn.appendChild(txt);
      btn.addEventListener("click", () => {
        if (item.kind === "playlist") {
          playlistReturnItems = currentItems.slice();
          openPlaylist(item.id, item.title);
        } else {
          playFromIndex(idx);
        }
      });
      row.appendChild(btn);
      list.appendChild(row);
    });
    reportHeight();
  }

  async function runGuardedAction(fn) {
    if (actionPending) return;
    actionPending = true;
    try {
      await fn();
    } catch (err) {
      showNotice(err.message || "Ошибка команды SoundCloud");
    } finally {
      actionPending = false;
    }
  }

  async function openPlaylist(id, title) {
    const seq = ++browseSeq;
    inPlaylistView = true;
    showNotice("");
    try {
      byId("scPlBackRow").hidden = false;
      byId("scPlTitle").textContent = title || "Плейлист";
      const r = await api("/api/music/soundcloud/browse", { section: "playlist", id });
      if (seq !== browseSeq) return;
      renderItems(r.items, false, "");
    } catch (e) {
      if (seq !== browseSeq) return;
      showNotice(e.message);
    }
  }

  async function playFromIndex(idx) {
    showNotice("");
    const tr = currentItems[idx];
    if (!tr || !tr.playable) {
      showNotice("Этот трек защищён DRM (SoundCloud Go+) или недоступен.");
      return;
    }
    const allPlayable = [];
    let targetPlayPos = 0;
    for (let i = 0; i < currentItems.length; i++) {
      const it = currentItems[i];
      if (it.kind === "track" && it.playable) {
        if (i === idx) targetPlayPos = allPlayable.length;
        allPlayable.push(it);
      }
    }
    const sliceStart = allPlayable.length <= 35 ? 0 : Math.max(0, targetPlayPos - 10);
    const queue = allPlayable.slice(sliceStart, sliceStart + 35);
    await runGuardedAction(async () => {
      await api("/api/music/soundcloud/command", {
        action: "play",
        track: tr,
        queue,
        sourceLabel: section === "likes" ? "SoundCloud · Лайки" : (section === "feed" ? "SoundCloud · Лента" : "SoundCloud")
      });
      setTimeout(refreshStatus, 250);
    });
  }

  async function loadSection(sec) {
    const seq = ++browseSeq;
    section = sec;
    inPlaylistView = false;
    playlistReturnItems = null;
    nextCursor = "";
    byId("scPlBackRow").hidden = true;
    if (byId("scMoreRow")) byId("scMoreRow").hidden = true;
    document.querySelectorAll("#scSections [data-sec]").forEach((b) => {
      const active = b.dataset.sec === sec;
      b.classList.toggle("active", active);
      b.setAttribute("aria-pressed", String(active));
    });
    showNotice("");
    if (sec === "search") {
      if (!byId("scQuery").value.trim()) {
        renderItems([], false, "");
        byId("scEmpty").hidden = true;
        byId("scQuery").focus();
        return;
      }
      return runSearch();
    }
    if ((sec === "likes" || sec === "feed") && !loggedIn) {
      renderItems([], false, "");
      byId("scAccount").hidden = false;
      showNotice("Войдите в аккаунт SoundCloud выше, чтобы открыть лайки и ленту подписок.");
      return;
    }
    try {
      const r = await api("/api/music/soundcloud/browse", { section: sec });
      if (seq !== browseSeq) return;
      renderItems(r.items, false, r.nextCursor || "");
    } catch (e) {
      if (seq !== browseSeq) return;
      showNotice(e.message);
      renderItems([], false, "");
    }
  }

  async function runSearch() {
    const q = byId("scQuery").value.trim();
    if (!q) return;
    const seq = ++browseSeq;
    inPlaylistView = false;
    playlistReturnItems = null;
    nextCursor = "";
    byId("scPlBackRow").hidden = true;
    if (byId("scMoreRow")) byId("scMoreRow").hidden = true;
    showNotice("");
    section = "search";
    document.querySelectorAll("#scSections [data-sec]").forEach((b) => {
      const active = b.dataset.sec === "search";
      b.classList.toggle("active", active);
      b.setAttribute("aria-pressed", String(active));
    });
    try {
      const r = await api("/api/music/soundcloud/browse", { section: "search", query: q });
      if (seq !== browseSeq) return;
      renderItems(r.items, false, r.nextCursor || "");
    } catch (e) {
      if (seq !== browseSeq) return;
      showNotice(e.message);
      renderItems([], false, "");
    }
  }

  async function loadMore() {
    if (!nextCursor || inPlaylistView) return;
    const seq = ++browseSeq;
    const btn = byId("scLoadMore");
    if (btn) btn.disabled = true;
    try {
      const payload = { section, cursor: nextCursor };
      if (section === "search") payload.query = byId("scQuery").value.trim();
      const r = await api("/api/music/soundcloud/browse", payload);
      if (seq !== browseSeq) return;
      renderItems(r.items, true, r.nextCursor || "");
    } catch (e) {
      if (seq === browseSeq) showNotice(e.message);
    } finally {
      if (btn) btn.disabled = false;
    }
  }

  async function refreshStatus() {
    if (refreshPending) return;
    refreshPending = true;
    try {
      const [sc, sys] = await Promise.all([
        api("/api/music/soundcloud/status"),
        api("/api/status").catch(() => ({}))
      ]);
      renderAccount(sc);
      renderPlayback(sys.music || {});
    } catch (_) {} finally {
      refreshPending = false;
    }
  }

  byId("scSections").addEventListener("click", (e) => {
    const b = e.target.closest("[data-sec]");
    if (b) loadSection(b.dataset.sec);
  });
  byId("scSearchForm").addEventListener("submit", (e) => { e.preventDefault(); runSearch(); });
  byId("scPlBack").addEventListener("click", () => {
    inPlaylistView = false;
    byId("scPlBackRow").hidden = true;
    if (playlistReturnItems) {
      renderItems(playlistReturnItems, false, "");
      playlistReturnItems = null;
    } else {
      loadSection("playlists");
    }
  });
  if (byId("scLoadMore")) {
    byId("scLoadMore").addEventListener("click", loadMore);
  }
  byId("scAccountToggle").addEventListener("click", () => {
    byId("scAccount").hidden = !byId("scAccount").hidden;
    reportHeight();
  });
  byId("scAuthForm").addEventListener("submit", async (e) => {
    e.preventDefault();
    showNotice("");
    const tok = byId("scTokenInput").value.trim();
    if (!tok) return;
    await runGuardedAction(async () => {
      const r = await api("/api/music/soundcloud/auth", { oauthToken: tok });
      byId("scTokenInput").value = "";
      renderAccount(r);
      byId("scAccount").hidden = true;
      showNotice("Аккаунт SoundCloud подключён!");
      if (section === "likes" || section === "feed" || section === "playlists") await loadSection(section);
    });
  });
  byId("scLogout").addEventListener("click", async () => {
    await runGuardedAction(async () => {
      const r = await api("/api/music/soundcloud/auth", { action: "logout" });
      if (window.OpenStationScBridge && typeof window.OpenStationScBridge.onSignOut === "function") {
        window.OpenStationScBridge.onSignOut();
      }
      renderAccount(r);
      showNotice("Вышли из аккаунта SoundCloud.");
      if (section === "likes" || section === "feed") {
        renderItems([], false, "");
      } else if (section === "playlists") {
        await loadSection("playlists");
      }
    });
  });
  byId("scTvSignIn").addEventListener("click", async () => {
    if (window.OpenStationScBridge && typeof window.OpenStationScBridge.openSignIn === "function") {
      window.OpenStationScBridge.openSignIn();
      return;
    }
    try {
      await api("/api/music/command", { cmd: "launch_sc_login" });
      showNotice("Окно входа SoundCloud открыто на экране ТВ.");
    } catch (err) {
      showNotice(err.message);
    }
  });
  byId("scPlayWave").addEventListener("click", () => runGuardedAction(async () => {
    showNotice("");
    await api("/api/music/soundcloud/command", { action: "play_wave" });
    setTimeout(refreshStatus, 250);
  }));
  document.querySelectorAll("[data-sc-act]").forEach((b) => {
    b.addEventListener("click", () => runGuardedAction(async () => {
      await api("/api/music/soundcloud/command", { action: b.dataset.scAct });
      setTimeout(refreshStatus, 180);
    }));
  });
  byId("scLikeBtn").addEventListener("click", () => {
    if (!currentTrack || !currentTrack.id) return;
    if (!loggedIn) {
      byId("scAccount").hidden = false;
      showNotice("Войдите в аккаунт SoundCloud, чтобы ставить лайки.");
      reportHeight();
      return;
    }
    runGuardedAction(async () => {
      await api("/api/music/soundcloud/command", {
        action: currentTrack.liked ? "unlike" : "like",
        trackId: currentTrack.id,
      });
      setTimeout(refreshStatus, 180);
    });
  });
  const seek = byId("scSeek");
  seek.addEventListener("pointerdown", () => { seekDrag = true; });
  seek.addEventListener("pointerup", () => { seekDrag = false; });
  seek.addEventListener("pointercancel", () => { seekDrag = false; });
  seek.addEventListener("input", () => {
    seekDrag = true;
    const ms = parseInt(seek.value, 10) || 0;
    const posEl = byId("scPosition");
    if (posEl) posEl.textContent = fmtTime(ms);
  });
  seek.addEventListener("change", async () => {
    seekDrag = false;
    const targetMs = parseInt(seek.value, 10) || 0;
    try {
      await api("/api/music/soundcloud/command", { action: "seek", positionMs: targetMs });
      playPosBaseMs = targetMs;
      playPosAtMs = performance.now();
      setTimeout(refreshStatus, 220);
    } catch (_) {}
  });

  if (tv) {
    document.addEventListener("keydown", (event) => {
      const directions = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, -1], ArrowDown: [0, 1] };
      const direction = directions[event.key];
      if (!direction) return;
      const focused = document.activeElement;
      if (focused && focused.tagName === "INPUT" && direction[0]) return;
      const candidates = Array.from(document.querySelectorAll("button, input, a[href], summary"))
        .filter((node) => !node.disabled && node.getClientRects().length && node !== focused);
      if (!focused || focused === document.body) {
        if (candidates.length) {
          event.preventDefault();
          candidates[0].focus({ preventScroll: true });
        }
        return;
      }
      const current = focused.getBoundingClientRect();
      const cx = (current.left + current.right) / 2;
      const cy = (current.top + current.bottom) / 2;
      let best = null;
      let score = Infinity;
      for (const candidate of candidates) {
        const rect = candidate.getBoundingClientRect();
        const dx = (rect.left + rect.right) / 2 - cx;
        const dy = (rect.top + rect.bottom) / 2 - cy;
        const along = dx * direction[0] + dy * direction[1];
        const across = Math.abs(dx * direction[1] + dy * direction[0]);
        const rank = along + across * 3;
        if (along > 4 && rank < score) { best = candidate; score = rank; }
      }
      if (best) {
        event.preventDefault();
        best.focus({ preventScroll: true });
        best.scrollIntoView({ block: "nearest" });
      }
    });
  }

  document.addEventListener("visibilitychange", () => {
    visible = document.visibilityState !== "hidden";
    if (visible) refreshStatus();
  });

  window.scVisible = (active) => {
    visible = !!active;
    if (visible) refreshStatus();
  };
  window.scRefresh = async (reloadActive) => {
    await refreshStatus();
    if (loggedIn) {
      byId("scAccount").hidden = true;
      if (reloadActive && (section === "likes" || section === "feed" || section === "playlists")) {
        await loadSection(section);
      }
    }
  };

  window.addEventListener("message", (ev) => {
    if (ev.origin !== location.origin || !ev.data) return;
    if (ev.data.type === "openstation-sc-visibility") {
      visible = !!ev.data.active;
      if (visible) refreshStatus();
    }
  });

  refreshStatus().then(() => loadSection("discover"));
  setInterval(() => { if (visible) updateClockUi(); }, 500);
  pollTimer = setInterval(() => { if (visible) refreshStatus(); }, 1800);
})();
