// Run with node --test daemon/tests/web_controls_test.js. No browser dependencies.
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

function fragment(file, start, end) {
  const src = fs.readFileSync(path.join(__dirname, "../web_ui", file), "utf8");
  const a = src.indexOf(start), b = src.indexOf(end, a);
  assert.ok(a >= 0 && b > a, "Can't locate " + start);
  return src.slice(a, b);
}

test("system panel keeps the JSON report and offers a separate log attachment", () => {
  const html = fs.readFileSync(path.join(__dirname, "../web_ui/index.html"), "utf8");
  assert.match(html, /id="healthDownload"/);
  assert.match(html, /id="logDownload"[^>]+href="\/api\/logs\/download"[^>]+download="OpenStation-Max\.log">[^<]*1 МБ/);
});

test("settings search ranks specific actions first and skips unavailable controls", () => {
  const catalogue = fragment("settings.js", "const entries = [", "// Navigate without");
  const search = fragment("settings.js", "function normalize(value)", "function render()");
  const hidden = new Set();
  const lookup = vm.runInNewContext(catalogue + search + "\nq => findSettings(normalize(q))", {
    $: id => ({closest: selector => selector === "[hidden]" && hidden.has(id)})
  });
  assert.equal(lookup("").length, 8);
  assert.equal(lookup("Где скачать лог?")[0].id, "logDownload");
  assert.equal(lookup("добавить будильник")[0].kind, "alarm");
  assert.equal(lookup("таймер")[0].kind, undefined);
  assert.equal(lookup("подсветка")[0].id, "ringModes");
  assert.equal(lookup("Wi-Fi")[0].id, "devHost");
  assert.equal(lookup("шепот")[0].id, "astQuietWhisper");
  hidden.add("logDownload");
  assert.equal(lookup("скачать лог").some(x => x.id === "logDownload"), false);
  assert.equal(lookup("несуществующий запрос").length, 0);
});

test("APK picker allows iOS files and filters unsupported and oversized files before upload", () => {
  const html = fs.readFileSync(path.join(__dirname, "../web_ui/index.html"), "utf8");
  const input = html.match(/<input[^>]*id="apkFileInput"[^>]*>/);
  assert.ok(input);
  assert.doesNotMatch(input[0], /\baccept=/);
  const code = fragment("app.js", "let apkInstalling = false", 'if ($("btnChooseApk")');
  const errors = [];
  const upload = vm.runInNewContext(code + "\nuploadAndInstallApk", {
    showToast: msg => errors.push(msg)
  });
  upload(null);
  upload({ name: "test.apk.txt", size: 20 });
  upload({ name: "TEST.APK", size: 160 * 1024 * 1024 + 1 });
  assert.equal(errors.length, 2);
  assert.match(errors[0], /\.apk/);
  assert.match(errors[1], /160 МБ/);
});

test("studio mode hides manual voice fields and does not write them", () => {
  const html = fs.readFileSync(path.join(__dirname, "../web_ui/index.html"), "utf8");
  const nameAt = html.indexOf('id="astName"');
  const voiceAt = html.indexOf('id="astVoice"');
  const manualAt = html.indexOf('id="manualVoiceFields"');
  const trainerAt = html.indexOf('id="wakewordFrame"');
  assert.ok(manualAt < nameAt && nameAt < voiceAt && voiceAt < html.indexOf("</div>\n            <section class=\"wakeword-card\""));
  assert.ok(trainerAt > voiceAt);
  assert.match(html, /id="btnOpenWakewordTab"[\s\S]{0,80}Открыть отдельно \(:8780\)/);
  assert.doesNotMatch(html, /id="wakewordFrame"[^>]+src=/);
  const bt = html.indexOf('id="dashBt"');
  const air = html.indexOf('id="btnQuickAirplay"');
  const talk = html.indexOf('id="dashTalk"');
  assert.ok(bt < air && air < talk);
  const logic = fragment("app.js", "function livePersonaRuntime", "function describeWakeword");
  const runtime = vm.runInNewContext(logic + "\nlivePersonaRuntime", {});
  const on = runtime({ plugins: [{ id: "live-personas", enabled: true, runtime: { enabled: true, activeName: "Джарвис", activeVoice: "Charon", activePersona: "jarvis" } }] });
  assert.equal(on.enabled, true);
  assert.equal(on.name, undefined);
  assert.equal(on.voice, undefined);
  assert.equal(runtime({ plugins: [{ id: "live-personas", enabled: true, runtime: { enabled: false } }] }).enabled, false);
  assert.equal(runtime({ plugins: [] }).enabled, false);
  const url = fragment("app.js", "function wakewordServiceUrl", "function livePersonaRuntime");
  const serviceUrl = vm.runInNewContext(url + "\nwakewordServiceUrl", {});
  assert.equal(serviceUrl({ protocol: "http:", hostname: "172.20.100.14" }), "http://172.20.100.14:8780/");
  const airFn = fragment("app.js", "function airplayControl", "const mediaReceiverRows");
  const control = vm.runInNewContext(airFn + "\nairplayControl", {});
  assert.equal(JSON.stringify(control({ state: "running", installed: true })),
    JSON.stringify({ hidden: false, disabled: false, pressed: true, label: "Включён", action: "stop" }));
  assert.equal(control({ state: "stopped", installed: true }).action, "start");
  assert.equal(control({ state: "missing", installed: false }).action, "install");
  assert.equal(control({ state: "unsupported", message: "Нет root" }).hidden, false);
  assert.equal(control({ state: "unsupported", message: "Нет root" }).label, "Нет root");
  assert.equal(control({ state: "unsupported", message: "Нет root" }).action, "");
  const src = fs.readFileSync(path.join(__dirname, "../web_ui/app.js"), "utf8");
  assert.match(src, /if \(!personaStudioOwns\) \{\s*ast\.name/);
  assert.match(src, /if \(!personaStudioOwns\) ast\.voiceName/);
  assert.match(src, /if \(!personaStudioOwns\) ast\.openaiVoice/);
  assert.match(src, /ast\.geminiTtsProvider/);
  assert.match(src, /if \(personaStudioOwns\) return/);
  assert.doesNotMatch(src, /enroll\/start|api\/listen/);
  assert.doesNotMatch(src, /activeName|activeVoice|wakewordStudioNote/);
  const keep = fragment("app.js", "function wakewordFrameSrc", "function livePersonaRuntime");
  const frameSrc = vm.runInNewContext(keep + "\nwakewordFrameSrc", {});
  const loaded = "http://172.20.100.14:8780/?embed=1";
  assert.equal(frameSrc(loaded, loaded, false), loaded);
  assert.equal(frameSrc("", loaded, false), loaded);
  assert.equal(frameSrc(loaded, "", false), loaded);
  const ww = fs.readFileSync(path.join(__dirname, "../../wakeword/internal/daemon/ui/index.html"), "utf8");
  assert.match(ww, /background: #232329/);
  assert.match(ww, /html\.embed h1/);
  assert.doesNotMatch(ww, /html\.embed h2/);
  assert.match(ww, /«\$\{esc\(w\.name\)\}»/);
});

test("wake protection displays separate counters only when running", () => {
  const block = fragment("app.js", "const wakeStats =", "const bww =");
  const hint = {};
  const render = ww => vm.runInNewContext(block, { ww, $: id => id === "astWakeStats" && hint });
  render({ready:true, idleGuard:true, ignoredMentions:5, ignoredPlayback:2});
  assert.match(hint.textContent, /упоминаний — 5, шумов — 0, повторов из динамика — 2/);
  render({ready:true, idleGuard:false});
  assert.equal(hint.textContent, "");
  render({ready:false, idleGuard:true});
  assert.equal(hint.textContent, "");
});

const queue = fragment("plugins.js", "let dspPushTimer", "const DSP_PRESETS");
function makeQueue() {
  const errors = [];
  const schedule = vm.runInNewContext(queue + "\nscheduleDspWrite", {
    setTimeout, clearTimeout, toast: msg => errors.push(msg)
  });
  return { schedule, errors };
}
const turn = () => new Promise(resolve => setImmediate(resolve));

test("a slow DSP response never overwrites newer slider edits", async () => {
  const { schedule } = makeQueue();
  const sent = [], rendered = [];
  let release;
  const wait = new Promise(resolve => { release = resolve; });
  for (const value of [1, 2, 3]) {
    schedule(async current => {
      sent.push(value);
      if (value === 1) await wait;
      if (current()) rendered.push(value);
    }, 0, true);
  }
  assert.deepEqual(sent, [1]);
  release();
  await turn();
  assert.deepEqual(sent, [1, 3]);
  assert.deepEqual(rendered, [3]);
});

test("actions stay ordered and a failed request does not stall the queue", async () => {
  const { schedule, errors } = makeQueue();
  const events = [];
  schedule(() => events.push(1), 300, true);
  schedule(() => events.push(2), 300, true);
  schedule(async () => { events.push("reset"); throw Error("offline"); });
  schedule(() => events.push(3), 0, true);
  await turn();
  assert.deepEqual(events, [2, "reset", 3]);
  assert.equal(errors.length, 1);
});

test("vertical scroll rolls back, an immediate new horizontal drag still works", () => {
  const events = {};
  const root = { dataset: {}, addEventListener(name, fn) { events[name] = fn; } };
  class Element {
    constructor() { this.value = "1"; this.dataset = {}; }
    matches(selector) { return selector === 'input[type="range"]'; }
    closest() { return null; }
    dispatchEvent(e) { events[e.type]({ target: this }); }
  }
  const slider = new Element();
  const guard = fragment("plugins.js", "let activeTouchRollback", "guardTouchScrollControls(tabEl);");
  vm.runInNewContext(guard + "\nguardTouchScrollControls(root)", { Element, Event, root, document: root });
  const touch = (type, x, y) => events[type]({ target: slider, touches: [{clientX: x, clientY: y}] });
  touch("touchstart", 10, 10);
  slider.value = "4";
  touch("touchmove", 12, 32);
  touch("touchend");
  assert.equal(slider.value, "1");
  touch("touchstart", 10, 10);
  slider.value = "6";
  touch("touchmove", 40, 11);
  events.scroll();
  touch("touchend");
  assert.equal(slider.value, "6");
  assert.equal(slider.dataset.touchPending, undefined);
});

test("leaving radio resets all covers and re-enables shuffle", () => {
  const controls = [0, 1, 2].map(() => ({
    classList: { toggle() {} }, setAttribute(name, val) { this[name] = val; }
  }));
  const covers = [0, 1, 2].map(() => ({ getAttribute(name) { return this[name]; } }));
  const document = {
    body: { classList: { toggle() {} } },
    getElementById(id) { return { playerCoverImg: covers[0], btnMusicShuffle: controls[0] }[id]; },
    querySelectorAll(sel) {
      if (sel === '[data-mini="cover"]') return covers.slice(1);
      if (sel === '[data-mini="shuffle"]') return controls.slice(1);
      return [];
    }
  };
  const apply = vm.runInNewContext(
    fragment("app.js", "const $ =", "const isPostOtaValid") +
    fragment("app.js", "function applyMusicState(", "function applyBootanimState(") +
    "\napplyMusicState", { document });
  apply({sourceType: "radio", shuffle: true});
  assert.ok(controls.every(e => e.disabled && e["aria-pressed"] === "false"));
  assert.ok(covers.every(e => e.src === "/sprites/antenna.svg"));
  apply({sourceType: "playlist", shuffle: true});
  assert.ok(controls.every(e => !e.disabled && e["aria-pressed"] === "true"));
  assert.ok(covers.every(e => e.src === "/sprites/vinyl.png"));
});

test("muted microphones are distinct from an unavailable capture device", () => {
  const label = vm.runInNewContext(fragment("app.js", "function micInputLabel(", "function applyAliceBanner(") + "\nmicInputLabel");
  assert.equal(label({ backend: "paused_muted", channels: 0 }), "Микрофон выключен");
  assert.equal(label({ backend: "alsa_unavailable", channels: 0 }), "Микрофон недоступен");
  assert.equal(label({ backend: "paused_for_app", channels: 0 }), "Захват приостановлен");
});

test("room recommendations require reliable data and can only trim bass", () => {
  const proposal = vm.runInNewContext(fragment("plugins.js", "function roomProposal", "function syncDspDomValues") + "\nroomProposal");
  for (const state of ["timeout", "noisy", "weak", "clipping", "cancelled", "measuring"]) {
    assert.throws(() => proposal({state, roomLowDb:-2, roomMidDb:0}));
  }
  for (const value of [-4, 1, NaN, Infinity, "0", null]) {
    assert.throws(() => proposal({state:"ready", roomLowDb:value, roomMidDb:0}));
  }
  const settings = proposal({state:"ready", roomLowDb:-2.5, roomMidDb:0, extra:true});
  assert.deepEqual({...settings}, {roomLowDb:-2.5, roomMidDb:0});
});

test("dashboard clock uses four bounded glyphs and two separator dots", () => {
  const script=fragment("panel.js","function drawTime(","function draw(canvas");
  const points=[];
  const draw=vm.runInNewContext(script+"\ndrawTime", {buf:{fillRect:(x,y)=>points.push([x,y])}});
  for(const time of ["00:00","12:34","15:56","17:08","23:59"]){
    points.length=0;
    draw(time);
    assert.ok(points.length>30);
    assert.ok(points.every(([x,y])=>x>=0&&x<25&&y>=0&&y<16));
    assert.equal(points.filter(([x])=>x===12).length,2);
  }
});

test("dashboard handles old browser preferences and drops invalid entries", () => {
  const script=fragment("panel.js","const defaults=()=>Object.entries(labels)","function arrange()");
  const restore=old=>JSON.parse(vm.runInNewContext(script+"\nJSON.stringify(widgets)",{
    labels:{music:"Music",volume:"Volume",screen:"Screen"},read:()=>old
  }));
  assert.deepEqual(restore(null).map(w=>w.id),["music","volume","screen"]);
  const widgets=restore([{id:"screen",hidden:true},null,{id:"screen"},{id:"bad"}]);
  assert.deepEqual(widgets.map(w=>w.id),["screen","music","volume"]);
  assert.equal(widgets[0].hidden,true);
});

test("Home readings distinguish power, energy and contact states", () => {
  const ui = vm.runInNewContext(fragment("house.js","const metrics=","let home=")+"\n({reading,title})");
  assert.equal(ui.reading({key:"zb:meter/power",value:0}), "0 Вт");
  assert.equal(ui.reading({key:"ha:sensor.m/energy",value:0.123}), "0,123 кВт·ч");
  assert.equal(ui.reading({key:"zb:door/open",value:0}), "Закрыто");
  assert.equal(ui.title({key:"zb:door/open",label:"Окно"}), "Zigbee · Окно · Контакт");
});

test("Home history respects time range, gaps, energy reset and empty data", () => {
  const nodes=[], caption={};
  const svg={style:{},replaceChildren:()=>{nodes.length=0;},append:n=>nodes.push(n)};
  const plot=vm.runInNewContext(fragment("house.js","function plot(","async function sensorChanged")+"\nplot",{
    $:id=>id==="houseChart"?svg:caption, fmt:String, stamp:String, metrics:{energy:["","кВт·ч"]},
    document:{createElementNS:(_,tag)=>({tag,setAttribute(k,v){this[k]=v;}})}
  });
  const now=100000;
  plot([[0,500],[90000,120],[90600,123],[99400,0],[now,2],[now+1,60]],24,"energy",now);
  assert.match(caption.textContent,/4 точек · прирост 5 кВт·ч/);
  assert.equal(nodes.find(n=>n.tag==="path").d.match(/M/g).length,2);
  const smallLeft=nodes.find(n=>n.tag==="line").x1;
  plot([[now-60,12345.678],[now,12346.678]],24,"energy",now);
  const axis=nodes.find(n=>n.tag==="line");
  const tick=nodes.find(n=>n.tag==="text");
  assert.ok(axis.x1>smallLeft);
  assert.ok(tick.x>=tick.textContent.length*7 && tick.x<axis.x1);
  assert.equal(nodes.find(n=>n.tag==="path").d.split("L").pop().trim().split(/[ ,]/)[0],"350");
  plot([],24,"energy",now);
  assert.equal(svg.style.display,"none");
  assert.equal(nodes.length,0);
});

function quickVolume(api) {
  const elements = {};
  const memory = new Map();
  const $ = id => elements[id] ||= {
    value: "0", classList: { toggle(name, flag) { this[name] = flag; } },
    parentElement: { style: { setProperty() {} } },
    setAttribute() {}, addEventListener() {}
  };
  const ctx = {
    $, api, clearTimeout, setTimeout, showToast() {},
    localStorage: {getItem: k=>memory.get(k), setItem:(k,v)=>memory.set(k,v)}
  };
  const source = fragment("app.js","let volTimer = null;", "let ampVolTimer") +
    fragment("app.js","function renderVolume(pct)", 'if ($("sysVol")) $("sysVol").addEventListener');
  vm.runInNewContext(source,ctx);
  return {...ctx, memory};
}

test("speaker mute restores the last volume without a microphone configuration write",async()=>{
  const requests = [];
  const ui = quickVolume(async (url,method,data)=>{
    requests.push([url,method,data.percent]);
    return {volumePercent:data.percent};
  });
  ui.confirmVolume(29);
  ui.$("volSilence").onclick();
  await turn();
  assert.equal(ui.$("badgeVol").classList["btn-danger"],true);
  assert.equal(ui.$("dashPercent").textContent,"0%");
  ui.$("volSilence").onclick();
  await turn();
  assert.equal(ui.$("sysVol").value,29);
  assert.equal(ui.$("badgeVol").classList["btn-danger"],false);
  assert.deepEqual(requests,[["/api/audio/volume","POST",0],["/api/audio/volume","POST",29]]);
});

test("volume keeps the latest edit, respects the night cap and rolls back a failed write",async()=>{
  const sent = [];
  let release;
  const ui = quickVolume(async (url,method,data)=>{
    sent.push(data.percent);
    if(sent.length===1) await new Promise(resolve=>{release=resolve;});
    if(sent.length===3) throw Error("offline");
    return {volumePercent:Math.min(data.percent,12)};
  });
  ui.confirmVolume(10);
  ui.pushSystemVolume(14,true);
  ui.pushSystemVolume(23,true);
  ui.pushSystemVolume(30,true);
  assert.deepEqual(sent,[14]);
  release();
  await turn();
  assert.deepEqual(sent,[14,30]);
  assert.equal(ui.$("volReadout").textContent,"12%");
  ui.pushSystemVolume(0,true);
  await turn();
  assert.equal(ui.$("dashPercent").textContent,"12%");
  assert.equal(ui.$("volQuick").value,12);
});

test("misc restore requires readable state and a matching active profile to skip writing",()=>{
  const source = fragment("app.js","function miscBlockReason(", "function selectMiscRevision(");
  const scope = {state:{ota:{}},miscFlashInFlight:false};
  vm.runInNewContext(source,scope);
  const {miscBlockReason,savedProfileActive} = scope;
  const dt = "g12a_s905x2_rev35f";
  const mr = {miscReadable:true,miscKind:"empty",currentDtId:dt,loadedDtId:dt};
  assert.ok(miscBlockReason({}));
  assert.ok(miscBlockReason({...mr,miscKind:"other"}));
  assert.ok(miscBlockReason({...mr,flashing:true}));
  assert.equal(miscBlockReason(mr),"");
  assert.equal(savedProfileActive(mr),false);
  assert.equal(savedProfileActive({...mr,restoreDtId:dt}),true);
  assert.equal(savedProfileActive({...mr,restoreDtId:dt,loadedDtId:"g12a_s905x2_rev3f"}),false);
  scope.state.ota.awaitingBoot=true;
  assert.ok(miscBlockReason(mr));
});

test("microphone status distinguishes playback, loopback and an idle echo estimator", () => {
  const label = vm.runInNewContext(fragment("app.js", "function micInputLabel", "// ===================== Бэкенд ассистента") + "\nmicInputLabel");
  const e = { backend: "aaudio_1ch_16k_vqe", channels: 1, sampleRate: 16000, aecEngine: "WebRTC AEC3",
              aecReference: "playback", nsEngine: "WebRTC NS2", aecActive: true, erleDb: 5.2, aecDelayMs: 42 };
  assert.match(label(e), /Yandex VQE.*AEC3.*звук станции.*NS2.*5.2 дБ.*42 мс/);
  assert.match(label({...e, aecActive:false}), /ожидание/);
  assert.match(label({...e, nsLevel:"adaptive"}), /NS2 .*адаптивный/);
  assert.match(label({...e, aecAligned:true}), /синхронизирован/);
  assert.doesNotMatch(label({...e, aecAligned:true, aecActive:false}), /синхронизирован/);
  assert.doesNotMatch(label({...e, aecActive:false}), /ERLE|мс/);
  assert.match(label({...e, backend:"alsa_16ch", aecReference:"loopback"}), /AEC3.*loopback/);
  assert.doesNotMatch(label({...e, aecEngine:"OFF", aecActive:false}), /AEC3/);
  assert.match(label({...e, backend:"paused_muted"}), /выключен/);
});
