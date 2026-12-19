# Внутренний API станции (справочник)

Этот файл фиксирует API, изученный на прошивке **1.6.47**. Приложение 0.1.x
использует только `/api/status` и загружает веб-панель; остальное — задел для
нативных экранов. API внутреннее и может меняться между версиями.

## База

```
http://<IP>:8080
ws://<IP>:8080/ws
```

Авторизации нет. Токен `webui.token` на станции присутствует, но в проверенной
сборке запросы UI проходят без него. Рассматривайте сеть как доверенную.

## Статус

`GET /api/status` → большой JSON (~10.6 КБ):

| Ключ | Содержимое |
|---|---|
| `device` | `Yandex Station Max (yandexstation_2 / S905X2)` |
| `firmwareVersion` | `1.6.47` |
| `hostname`, `ip` | `station-max`, `192.168.0.72` |
| `audio` | громкость, ALSA-микшер, VU/шум, маршруты |
| `assistant` | состояние, история, wake-word, Gemini |
| `music` | трек, позиция, лайк, провайдер, обложка |
| `config` | полный конфиг (assistant/audio/led/mqtt/...) |
| `timers`, `alarms`, `ringingAlarm` | таймеры и будильники |
| `bluetooth`, `wifiAdb`, `wyoming`, `mqtt` | интерфейсы |
| `ota`, `bootanim` | обновления и заставка |
| `plugins`, `miscRepair` | плагины и диагностика |
| `hardware` | температуры, fb4/fb5, кольцо |

## WebSocket

`WS /ws` присылает JSON-конверт:

```json
{ "type": "telemetry", "data": { ...тот же статус... } }
```

Наблюдённая частота при воспроизведении музыки: **~4.4 сообщения/с**,
~10.6 КБ каждое (~46 КБ/с). Это важно для будущей оптимизации, но текущий
WebView просто повторяет поведение веб-пульта.

## Аудио

| Метод | Payload | Назначение |
|---|---|---|
| `POST /api/audio/volume` | `{"percent": 0..100}` | громкость |
| `POST /api/audio/eq` | параметры эквалайзера | 10-полосный EQ |
| `POST /api/audio/test_tone` | тип тона | тест динамиков |
| `POST /api/screen/text` | `{text,durationMs,r,g,b}` | бегущая строка на экранчике |
| `POST /api/leds/recover` | `{}` | переинициализация fb5 |

## Музыка

`POST /api/music/command`:

```json
{"cmd":"music_action","action":"PLAY_PAUSE"}
{"cmd":"music_action","action":"NEXT"}
{"cmd":"music_action","action":"PREV"}
{"cmd":"music_action","action":"LIKE"}
{"cmd":"play_my_wave","mood":"any","openUi":false}
{"cmd":"play_query","query":"Nirvana","openUi":false}
{"cmd":"music_oauth","token":"y0_...","autoPlay":false}
{"cmd":"launch_music","tab":"auth","openLogin":true}
```

`GET /api/music/provider` → `{"provider":"yandex"}`.
`GET /api/music/receivers` → AirPlay/Spotify статусы.
`GET /api/music/spotify/status` → `clientConfigured`, `linked`, `playback`.

## Ассистент

| Метод | Payload |
|---|---|
| `POST /api/assistant/trigger` | `{"reason":"webui"}` |
| `POST /api/assistant/stop` | `{}` |
| `POST /api/assistant/text` | `{"text":"..."}` |
| `POST /api/assistant/agent_mode` | `{"enabled":true}` |
| `POST /api/assistant/test` | `{geminiApiKey,geminiModel,geminiProxyHost}` |

## Пульт и ТВ

| Метод | Payload |
|---|---|
| `POST /api/remote/key` | `{"action":"up|down|left|right|center|back|home|menu|search|prev|play_pause|next|vol_up|vol_down|mute"}` |
| `POST /api/remote/text` | `{"text":"..."}` |
| `POST /api/remote/mouse` | движение/клик курсора |
| `POST /api/remote/cec` | `{"cmd":"standby|wakeup|volume_up|volume_down"}` |
| `POST /api/remote/pair` | `{"force":false}` — BLE-поиск пульта |
| `POST /api/remote/forget` | сброс памяти пульта |
| `POST /api/remote/find` | зуммер пульта |
| `GET /api/apps` | список приложений |
| `POST /api/apps/launch` | `{"package":"..."}` |
| `POST /api/apps/install` | multipart APK |

## Таймеры и будильники

- `GET /api/timers` → `{"timers":[...]}`.
- `POST /api/timers` → `{"seconds":600,"label":"..."}`.
- `POST /api/timers/cancel` → `{"id":1}`.
- `GET /api/alarms` → `{"alarms":[],"ringingAlarm":null}`.
- `POST /api/alarms/stop` → `{}`.
- `POST /api/alarms/snooze` → `{"minutes":5}`.
- Будильники сохраняются через полный `POST /api/config`.

## Система и OTA

| Метод | Payload |
|---|---|
| `POST /api/ota/check` | `{}` |
| `POST /api/ota/install` | `{}` |
| `POST /api/system/reboot` | `{}` |
| `POST /api/system/restart_daemon` | `{}` |
| `POST /api/system/startup_show` | `{}` |
| `POST /api/system/wifi_adb` | `{"enabled":true}` |
| `GET /api/system/dns/latency` | пинг DNS |
| `POST /api/system/dns` | `{"mode":"hostname/off/opportunistic","hostname":"..."}` |
| `POST /api/bootanim/install_ota` | `{}` |
| `POST /api/bootanim/upload` | multipart zip |
| `POST /api/bootanim/restore` | `{}` |
| `POST /api/bootanim/preview` | `{}` |

## Плагины

| Метод | Payload |
|---|---|
| `GET /api/plugins` | список + схемы настроек |
| `POST /api/plugins/toggle` | `{"id":"dsp","enabled":true}` |
| `POST /api/plugins/action` | `{"id":"dsp","actionId":"set_preset|reset_studio|verify_hw","args":{}}` |
| `POST /api/plugins/settings` | настройки DSP |
| `POST /api/plugins/install` | `{"manifest":{...}}` |
| `POST /api/plugins/uninstall` | `{"id":"..."}` |

Неверный манифест возвращает `400`:
`Invalid plugin id (allowed: 2..48 lowercase a-z, 0-9, '-', '_')`.

## Умный дом

- `GET /api/ha/states` → `{"ok":false,"error":"not_configured"}` без HA.
- `POST /api/ha/service` → вызов сервиса HA.
- Home Assistant URL/токен и Wyoming/MQTT — в `config`.

## Прочее

- `GET /api/weather` → met.no, текущая погода и прогноз.
- `GET /api/location/detect` → город по IP.
- `GET /api/misc/status` → диагностика Wi-Fi/BT/misc.
- `POST /api/misc/dismiss` → скрыть попап диагностики.
- `POST /api/misc/flash` → прошивка misc (опасно!).
- `POST /api/setup/complete` → завершение мастера.
- `POST /api/setup/dismiss_ota_wizard` → скрыть OTA-мастер.
- `GET /api/config` не поддерживается; конфиг читается из `/api/status`.
  `POST /api/config` принимает полный JSON конфига.

## Ошибки

Сервер отдаёт JSON `{"ok":false,"error":"..."}` и HTTP 4xx/5xx. Неизвестный
эндпоинт — `404 {"error":"unknown endpoint"}`. Приложение 0.1.x не вызывает
опасные методы; они перечислены для будущих нативных экранов.
