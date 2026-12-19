"use strict";
(()=>{
const $=id=>document.getElementById(id);
const local=location.protocol!=="file:";
const node=(tag,text,cls="")=>{const el=document.createElement(tag);el.className=cls;if(text!=null)el.textContent=text;return el;};
const button=(name,action)=>{const b=node("button",name);b.onclick=action;return b;};
let notice;
function alertUser(message){
  clearTimeout(notice);$("alert").textContent=message;$("alert").hidden=false;
  notice=setTimeout(()=>$("alert").hidden=true,5200);
}
const warn=e=>alertUser(e.message||"Нет связи со станцией");
async function api(data,path="/api/connect"){
  const res=await fetch(path,data?{method:"POST",body:JSON.stringify(data),headers:{"Content-Type":"application/json"}}:{});
  const out=await res.json();
  if(!res.ok||out.error)throw Error(out.error||"Ошибка станции");return out;
}
if(local&&location.search==="?guest"){
  $("host").hidden=true;$("guest").hidden=false;
  document.querySelector("header a").hidden=true;
  const refresh=async()=>{
    const {songs}=await api({op:"guest"});$("choices").replaceChildren();
    if(!songs.length)$("choices").append(node("p","Ведущий пока не открыл подборку."));
    songs.forEach((title,id)=>{
      const row=node("div",null,"song");
      row.append(node("span",title),button("В очередь",()=>api({op:"guest",title,id})
        .then(()=>alertUser("Запрос передан ведущему")).catch(warn)));
      $("choices").append(row);
    });
  };
  $("refresh").onclick=()=>refresh().catch(warn);$("refresh").click();return;
}
function tab(id){
  document.querySelectorAll("nav button").forEach(b=>{
    $(b.dataset.tab).hidden=b.dataset.tab!==id;
    b.classList.toggle("selected",b.dataset.tab===id);
  });
}
document.querySelectorAll("nav button").forEach(b=>b.onclick=()=>tab(b.dataset.tab));
if(!local)document.querySelectorAll(".local").forEach(n=>n.hidden=true);
if(local&&["#station","#editor"].includes(location.hash))tab(location.hash.slice(1));
let rooms=[],files=[],order=[],current=null,source=null,context,processor,stream,player,url,limit;
let sequence=0,used=0,deadline=0,mode="",playing=false;
const samples=new Float32Array(7680);
const selected=()=>rooms.filter(r=>r.ready&&r.use.checked&&r.socket.readyState===1);
const send=(r,o)=>{if(r.socket.readyState===1)r.socket.send(JSON.stringify(o));};
function summary(){
  $("summary").textContent=rooms.length?"Выбрано комнат · "+selected().length+" из "+rooms.length+
    (playing?"   /   48 кГц · стерео":""):"Подключите комнаты и выберите источник звука.";
  $("buffer").disabled=playing;
  document.body.classList.toggle("playing",playing);
  $("play").textContent=playing&&player?"Пауза":player?"Продолжить":"Воспроизвести";
  $("mic").textContent=mode==="mic"?"Завершить разговор":"Интерком";
  $("pc").textContent=mode==="pc"?"Остановить звук с ПК":"Звук с ПК";
}
function catalogs(){
  const hosts=rooms.filter(r=>r.ready);
  for(const r of hosts)send(r,{op:"catalog",songs:$("share").checked?files.map(f=>f.name.slice(0,55)):[]});
  const links=$("guestLink");links.replaceChildren();
  if($("share").checked&&hosts.length){
    links.append("Отправьте гостям адрес одной комнаты. ");
    for(const r of hosts){
      const a=node("a","http://"+r.host+"/connect.html?guest");a.href=a.textContent;a.target="_blank";a.rel="noopener";
      links.append(node("br"),a);
    }
  }else links.textContent="При включении гости увидят названия выбранных файлов и смогут добавлять их в очередь.";
}
$("share").onchange=catalogs;
function render(){
  const q=$("queue");q.replaceChildren();
  if(current!==null)q.append(node("div",files[current].name,"song active"));
  order.forEach((id,i)=>{
    const row=node("div",null,"song");row.append(node("span",files[id].name),
      button("Играть",()=>{order.unshift(order.splice(i,1)[0]);next();}),
      button("×",()=>{order.splice(i,1);render();}));q.append(row);
  });
  if(!order.length&&current===null)q.append(node("p",files.length?"Очередь закончилась. Нажмите «Воспроизвести», чтобы повторить подборку.":"Добавьте до 40 аудиофайлов. Они останутся на этом устройстве."));
}
function pair(host,code,name){
  host=host.trim().replace(/^http:\/\//i,"").replace(/\/$/,"").toLowerCase();
  if(!/^[a-z0-9.-]+(:\d{1,5})?$/.test(host)||!name.trim()||!/^\d{8}$/.test(code))return alertUser("Проверьте адрес, имя и код");
  if(!host.includes(":"))host+=":8080";
  if(rooms.length>=8||rooms.some(r=>r.host===host))return alertUser("Комната уже добавлена или достигнут предел в 8 комнат");
  const socket=new WebSocket("ws://"+host+"/connect-stream");
  const r={host,socket,ready:false,offset:0,measurements:[],dropped:0};
  rooms.push(r);
  const el=node("div",null,"room"),top=node("div",null,"line"),nameLabel=node("label",null,"check");
  const status=node("p","Подключение…");
  r.use=node("input");r.use.type="checkbox";r.use.checked=true;
  r.use.onchange=()=>{if(!r.use.checked)send(r,{op:"stop"});summary();};
  nameLabel.append(r.use,name);top.append(nameLabel,button("Отключить",()=>{r.closed=true;socket.close();}));
  el.append(top,status);
  function range(title,min,max,value,unit){
    const l=node("label"),s=node("span"),input=node("input");input.type="range";input.min=min;input.max=max;input.value=value;
    input.oninput=()=>s.textContent=title+" · "+input.value+unit;input.oninput();l.append(s,input);el.append(l);return input;
  }
  r.gain=range("Громкость потока",0,100,70,"%");
  r.trim=range("Поправка задержки",-200,200,0," мс");
  r.trim.onchange=()=>send(r,{op:"stop"});
  $("rooms").append(el);summary();
  const ping=()=>send(r,{op:"ping",ping:performance.now()});
  let timer;
  socket.onopen=()=>send(r,{op:"pair",code});
  socket.onmessage=event=>{
    const data=JSON.parse(event.data),now=performance.now();
    if(data.paired){ping();timer=setInterval(ping,2500);}
    if(typeof data.clock!=="number")return;
    const rtt=now-data.ping;
    r.measurements.push({rtt,offset:data.clock-(now+data.ping)/2});
    if(r.measurements.length>10)r.measurements.shift();
    const best=r.measurements.reduce((a,b)=>a.rtt<=b.rtt?a:b);
    r.offset=best.offset;
    if(r.measurements.length<5){setTimeout(ping,45);return;}
    status.textContent="На связи · "+Math.round(best.rtt)+" мс туда и обратно · пропуски "+(data.late+r.dropped);
    if(!r.ready){
      r.ready=true;$("pair").hidden=true;$("code").value="";$("name").value="";$("hostName").value="";
      summary();catalogs();
    }
    for(const id of data.add||[])if($("share").checked&&files[id]&&order.length<80){
      order.push(id);render();alertUser("Гость добавил трек в очередь");
    }
  };
  socket.onclose=()=>{
    clearInterval(timer);rooms=rooms.filter(x=>x!==r);el.remove();
    if(!r.closed)alertUser(r.ready?"Пропала связь с комнатой «"+name+"»":"Проверьте код, адрес и разрешение браузера на доступ к локальной сети");
    if(!rooms.length){$("pair").hidden=false;stop();}
    summary();catalogs();
  };
}
$("newRoom").onclick=()=>{$("pair").hidden=false;$("name").focus();};
$("pair").onsubmit=e=>{e.preventDefault();try{pair($("hostName").value,$("code").value,$("name").value);}catch(err){warn(err);}};
function packet(){
  const now=performance.now(),lead=Number($("buffer").value);
  if(!deadline||Math.abs(deadline-now-lead)>230)deadline=now+lead;
  for(const r of selected()){
    if(r.socket.bufferedAmount>192000){++r.dropped;continue;}
    const bytes=new ArrayBuffer(15368);
    const stamp=Math.round(deadline+r.offset+Number(r.trim.value));
    const view=new DataView(bytes);
    view.setUint32(0,stamp,true);view.setUint32(4,Math.floor(stamp/4294967296),true);
    const pcm=new Int16Array(bytes,8),gain=Number(r.gain.value)*32767/100;
    for(let i=0;i<pcm.length;i++)pcm[i]=Math.max(-32768,Math.min(32767,Math.round(samples[i]*gain)));
    r.socket.send(bytes);
  }
  used=0;deadline+=80;
}
async function audio(){
  if(!selected().length)throw Error("Сначала подключите и выберите комнату");
  if(!context){
    const ctx=new AudioContext({sampleRate:48000});
    if(ctx.sampleRate!==48000){
      ctx.close().catch(()=>{});
      throw Error("Браузер не поддерживает звук 48 кГц");
    }
    context=ctx;
  }
  await context.resume();
}
function pipe(input,title){
  source=input;deadline=0;used=0;
  // ScriptProcessor also works from the station's plain HTTP page.
  processor=context.createScriptProcessor(4096,2,2);
  processor.onaudioprocess=e=>{
    if(!playing||e.target!==processor)return;
    const left=e.inputBuffer.getChannelData(0),right=e.inputBuffer.getChannelData(1);
    for(let i=0;i<left.length;i++){
      samples[used++]=left[i];samples[used++]=right[i];
      if(used===samples.length)packet();
    }
  };
  source.connect(processor);processor.connect(context.destination);
  $("now").textContent=title;playing=true;summary();
}
function stop(flush=true){
  ++sequence;clearTimeout(limit);
  playing=false;
  if(player){player.onended=player.onerror=null;player.pause();player.removeAttribute("src");player.load();player=null;}
  if(url){URL.revokeObjectURL(url);url=null;}
  if(stream){for(const t of stream.getTracks())t.stop();stream=null;}
  if(source){source.disconnect();source=null;}
  if(processor){processor.onaudioprocess=null;processor.disconnect();processor=null;}
  if(flush)for(const r of rooms)if(r.ready)send(r,{op:"stop"});
  mode="";current=null;used=deadline=0;
  $("now").textContent="Один трек на весь дом";summary();render();
}
async function next(auto=false,clip=null){
  if(!selected().length&&!auto)return alertUser("Выберите комнату");
  if(!clip&&!order.length){if(auto)stop(false);else alertUser("В очереди нет треков");return;}
  stop(!auto);
  const id=sequence;
  try{
    await audio();if(id!==sequence)return;
    current=clip?null:order.shift();mode=clip?"clip":"file";
    const file=clip||files[current];
    url=URL.createObjectURL(file);player=new Audio(url);
    player.onended=()=>{
      if(used){samples.fill(0,used);packet();}
      if(clip)stop(false);else next(true);
    };
    player.onerror=()=>{if(id===sequence){stop();alertUser("Не удалось воспроизвести файл");}};
    pipe(context.createMediaElementSource(player),clip?"Голосовое сообщение":file.name);
    render();await player.play();
  }catch(e){if(id===sequence){stop();warn(e);}}
}
$("voiceClip").onclick=()=>$("voiceFile").click();
$("voiceFile").onchange=()=>{
  const file=$("voiceFile").files[0];$("voiceFile").value="";
  if(file&&confirm("Передать сообщение в выбранные комнаты?"))next(false,file);
};
$("choose").onclick=()=>$("files").click();
$("files").onchange=()=>{
  for(const f of $("files").files){
    if(files.length>=40||order.length>=80){alertUser("Лимит подборки или очереди достигнут");break;}
    order.push(files.length);files.push(f);
  }
  $("files").value="";catalogs();render();
};
$("clear").onclick=()=>{stop();files=[];order=[];$("share").checked=false;catalogs();render();};
$("play").onclick=async()=>{
  if(!player){if(!files.length)return $("choose").click();if(!order.length)order=files.map((_,i)=>i);return next();}
  if(playing){player.pause();playing=false;for(const r of selected())send(r,{op:"stop"});used=deadline=0;}
  else{try{await audio();await player.play();playing=true;}catch(e){warn(e);}}
  summary();
};
$("next").onclick=()=>next();
$("stop").onclick=()=>stop();
async function live(type){
  if(mode===type)return stop();
  stop();const id=sequence;
  try{
    await audio();
    if(id!==sequence)return;
    const media=navigator.mediaDevices;
    if(!media||!media[type==="mic"?"getUserMedia":"getDisplayMedia"])
      throw Error("Откройте автономный файл Connect на компьютере в Chrome или Edge");
    const result=type==="mic"?await media.getUserMedia({audio:true}):
      await media.getDisplayMedia({audio:true,video:true});
    if(id!==sequence){result.getTracks().forEach(t=>t.stop());return;}
    stream=result;
    if(!stream.getAudioTracks().length)throw Error("Включите передачу звука при выборе экрана или вкладки");
    stream.getVideoTracks().forEach(t=>t.enabled=false);
    stream.getTracks().forEach(t=>t.onended=()=>{if(id===sequence)stop();});
    mode=type;pipe(context.createMediaStreamSource(stream),type==="mic"?"Интерком · микрофон включён":"Трансляция с ПК");
    if(type==="mic")limit=setTimeout(()=>stop(false),60000);
  }catch(e){if(id===sequence){stop();warn(e);}}
}
$("mic").onclick=()=>live("mic");$("pc").onclick=()=>live("pc");
window.addEventListener("pagehide",()=>{stop();for(const r of rooms){r.closed=true;r.socket.close();}});
if(!navigator.mediaDevices){
  $("liveHint").textContent="Выберите или запишите голосовое сообщение на телефоне. Для прямого эфира с микрофона и звука ПК откройте автономный файл OpenStation Connect на компьютере.";
  $("mic").disabled=$("pc").disabled=true;
}
summary();render();
if(!local)return;
let configLoaded=false;
$("address").textContent=location.host;
async function receiver(op){
  const s=await api({op});
  if(s.code)$("pin").textContent=s.code;
  if(s.paired||!s.seconds)$("pin").textContent="";
  $("receiver").textContent=s.paired?"Подключено · пропуски "+s.late:s.seconds?"Ожидание · "+s.seconds+" с":"Приём выключен";
  return s;
}
async function openRoom(here){
  try{
    const status=await receiver("status");
    if(status.paired&&!confirm("Отключить действующего ведущего?"))return;
    if(here&&rooms.some(r=>r.host===location.host))return tab("mix");
    const s=await receiver("open");
    if(here){tab("mix");pair(location.host,s.code,"Эта станция");}
  }catch(e){warn(e);}
}
$("self").onclick=()=>openRoom(true);
$("open").onclick=()=>openRoom(false);$("close").onclick=()=>receiver("close").catch(warn);
receiver("status").catch(warn);
setInterval(()=>{if(!$("station").hidden&&!document.hidden)receiver("status").catch(warn);},2500);
function time(m){return [Math.floor(m/60),m%60].map(n=>String(n).padStart(2,"0")).join(":");}
function minutes(id){const [h,m]=$(id).value.split(":").map(Number);return h*60+m;}
$("saveNight").onclick=async()=>{
  if(!configLoaded)return alertUser("Сначала обновите страницу");
  const start=minutes("from"),end=minutes("to"),volume=+$("volume").value,light=+$("light").value;
  if(!Number.isFinite(start+end)||start===end||!Number.isInteger(volume)||volume<1||volume>100||!Number.isInteger(light)||light<0||light>100)
    return alertUser("Укажите разное время начала и конца, громкость 1–100% и яркость 0–100%");
  try{
    await api({night:{enabled:$("night").checked,start,end,volume,light}},"/api/config");
    alertUser("Расписание сохранено");
  }catch(e){warn(e);}
};
const palette=["#172538","#42e2ff","#ff84a5","#fff4c5"];
let ink=1,frame=0,drawing=false;
const frames=Array.from({length:8},(_,n)=>{
  const pixels=Array(400).fill(0);
  for(let y=0;y<16;y++)for(let x=0;x<25;x++){
    const d=Math.min(Math.abs(x-6),Math.abs(x-18));
    if(d<=1&&y>=4&&y<=(n===1?4:7))pixels[y*25+x]=n===2||n===3?3:1;
    if(y===9&&d<2)pixels[y*25+x]=2;
    if(y===11+((x>9&&x<15)?1:0)&&x>=9&&x<=15)pixels[y*25+x]=1;
    if(n===7&&y===13&&x>=10&&x<=14)pixels[y*25+x]=1;
    if(n===4||n===5)if(y===2&&x>9&&x<=11+(n%2)*2)pixels[y*25+x]=3;
  }
  return pixels;
});
const active=()=>2*$("emotion").selectedIndex+frame;
function paint(canvas,index){
  const ctx=canvas.getContext("2d");ctx.clearRect(0,0,500,320);
  frames[index].forEach((v,i)=>{ctx.fillStyle=palette[v];ctx.beginPath();ctx.arc(10+i%25*20,10+Math.floor(i/25)*20,8,0,2*Math.PI);ctx.fill();});
}
function redraw(){
  $("frame").textContent="Кадр "+(frame+1)+" / 2";
  $("copy").textContent=frame?"Копировать в первый кадр":"Копировать во второй кадр";
  paint($("pixels"),active());paint($("preview"),active());
}
palette.forEach((color,i)=>{
  const b=button("",()=>{ink=i;for(const el of $("palette").children)el.classList.toggle("selected",el===b);});
  b.style.background=color;b.title=["Ластик","Бирюзовый","Розовый","Кремовый"][i];b.setAttribute("aria-label",b.title);
  $("palette").append(b);if(i===ink)b.click();
});
$("frame").onclick=()=>{frame=1-frame;redraw();};
$("emotion").onchange=redraw;
$("copy").onclick=()=>{frames[active()^1]=frames[active()].slice();alertUser("Кадр скопирован");};
$("erase").onclick=()=>{frames[active()].fill(0);redraw();};
function draw(e){
  if(!drawing)return;
  const r=$("pixels").getBoundingClientRect();
  const x=Math.floor(25*(e.clientX-r.left)/r.width),y=Math.floor(16*(e.clientY-r.top)/r.height);
  if(x>=0&&x<25&&y>=0&&y<16){frames[active()][25*y+x]=ink;paint($("pixels"),active());}
}
$("pixels").onpointerdown=e=>{drawing=true;$("pixels").setPointerCapture(e.pointerId);draw(e);};
$("pixels").onpointermove=draw;
$("pixels").onlostpointercapture=()=>drawing=false;
$("saveFace").onclick=async()=>{
  if(!configLoaded)return alertUser("Сначала обновите страницу");
  const pixelFrames=frames.map(f=>f.join("")).join("");
  if(!/[123]/.test(pixelFrames))return alertUser("Добавьте рисунок");
  try{
    await api({ledScreen:{mode:"face",faceStyle:"pixels",pixelFrames}},"/api/config");
    alertUser("Лицо сохранено и выбрано");
  }catch(e){warn(e);}
};
redraw();
let anim=0;setInterval(()=>{if(!$("editor").hidden&&!document.hidden)paint($("preview"),2*$("emotion").selectedIndex+(++anim%2));},333);
api(null,"/api/status").then(({config})=>{
  const n=config.night;
  if(!n)throw Error("Для настройки нужна версия 2.0.0");
  $("night").checked=n.enabled;$("from").value=time(n.start);$("to").value=time(n.end);
  $("volume").value=n.volume;$("light").value=n.light;
  const raw=config.ledScreen.pixelFrames;
  if(typeof raw==="string"&&/^[0123]{3200}$/.test(raw))for(let i=0;i<8;i++)frames[i]=raw.slice(i*400,i*400+400).split("").map(Number);
  configLoaded=true;redraw();
}).catch(warn);
})();
