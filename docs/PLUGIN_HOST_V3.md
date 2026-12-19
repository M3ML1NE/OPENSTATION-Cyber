# Plugin Host API v3: живые персонажи и оповещения

Базовая прошивка: **OpenStation Max v1.6.72** (`kFirmwareVersion = "1.6.72"`, тег `v1.6.72`,
commit `0483cebdddd3c9eaef45fe330dff76c4e3e083f3`).

## Что сделано

В ядро добавлен минимальный host-API для встроенных нативных плагинов и два плагина:

| Модуль | Где | uiMode |
|---|---|---|
| `live-personas` | `daemon/src/plugins/live_personas_plugin.*`, `live_personas_data.hpp` | `personas` |
| `alerts` | `daemon/src/plugins/alerts_plugin.*`, `alerts_logic.hpp` | `alerts` |

Код модулей компилируется в `openstationd` (как `dsp`), а настройки и данные лежат в
`/data/local/openstation/plugins/`. `config.json` не изменяется.

## Host API v3

Структуры: `daemon/src/plugins/plugin_host_types.hpp`, подключение — `PluginManager::attach_host()`
до `on_init()`, плюс `on_tick()` (1 Гц).

- `announce(text, "alert"|"announcement")` — очередь объявлений; не прерывает диалог;
  `alert` идёт без инструментов и шуток, `follow_up=0`; ошибка не блокирует вызывающего.
- `apply_assistant_profile(profile)` / `clear_assistant_profile()` — runtime-override
  (голос, характер, температура 0.3–1.4, пауза 4–18 с). `config.json` не пишется.
- `preview_voice(voice, text)` — одноразовая сессия без изменения истории/конфига.
- `greet(greeting)` — сессия в образе, микрофон остаётся открытым.
- `assistant_state()` — статус без секретов.
- `play_chime()` — сирена перед оповещением.
- `led_animation(kind, ms)` / `led_indicator(kind)` — высокоуровневые сцены; плагин никогда
  не пишет в `fb4/fb5` напрямую.
- `kv_get` / `kv_set` — namespace по `plugin_id`, значение ≤ 64 КиБ, атомарная запись `0600`.
- `http()` — общий клиент встроенных (нативных) плагинов: таймаут ≤ 15 с, тело ≤ 1 МиБ;
  адреса loopback/link-local/RFC1918 в URL доступны только с `net.local`. JSON-плагины этот
  хост не получают: их HTTP-раннеры работают как раньше.
- `register_http()` — только путь с префиксом `/api/plugins/<id>/`, тело ≤ 64 КиБ,
  таймаут обработчика 2 с, same-origin проверка.
- `subscribe(event, handler)` — `assistant.transcript`, `assistant.state`, `assistant.event`.
- `emit_event()` — событие в Web UI и UDP-мост лаунчера.

`voiceCommands` в манифесте теперь реально вызываются: финальный пользовательский транскрипт
нормализуется (lower/trim/пунктуация, весь русский алфавит, ё = е) и сравнивается точно;
поддерживаются `args`, которые передаются в action. Выполнение идёт в отдельном потоке, чтобы не
реентерить сессию ассистента. Фразы должны быть однозначными: одиночные «алиса» (слово
активации), «следующий» (следующий трек) и обычные имена в команды не входят.

## Персонажи

- 30 голосов (14 женских / 16 мужских), русские описания («хриплый», «бархатный», «свойский»,
  «диктор», «нежный», «глубокий», «энергичный») канонизируются в имя голоса.
- 6 встроенных: Алиса/Leda, Джарвис/Charon, Кибер-Демон/Algenib, Макс/Zubenelgenubi,
  Лиза/Sulafat, Комик/Puck.
- До 20 своих персонажей: CRUD через action `save_persona`/`delete_persona`; список хранится
  в KV `live-personas/kv.json`.
- `select` применяет профиль, LED-лицо и приветствие; `reset` возвращает встроенных.
- Тумблеры: живая речь, эмоциональный диалог, память беседы, «не менять слово активации»,
  пауза 4/10/18 с. Слово активации не меняется.
- Память: до 10 реплик, окно 45 минут, ≤ 1800 байт (по границам символов UTF-8); подписка
  на транскрипт. Между диалогами свежая память подставляется в профиль персонажа.
- Смена персонажа инструментом модели посреди диалога переподключает текущую сессию с новым
  голосом и приветствием (как смена голоса), а не запускает вторую сессию.
- Имена персонажей добавляются в `customVocabulary` (дедупликация, лимит 60).
- Выключение плагина: `clear_assistant_profile()` + снятие LED-индикации.

## Оповещения

- Источники: `radar-map.ru/api/state` (регионы/города/районы/сообщения), open-meteo
  `wind_speed_unit=ms`, marine open-meteo (волна), RSS МЧС (best-effort, для отбоя).
- Приоритеты: `rocket(4) > bpla(3) > sea_storm(2) > wind(1)`.
- Отбой: свежее сообщение «отбой» по городу/региону (radar-map или тот же пункт RSS МЧС),
  либо источник, поднявший тревогу, несколько опросов подряд отвечает без угрозы (radar — 3,
  погода и море — 2). Ошибка сети тревогу не снимает; тревогу из webhook снимает webhook или
  пользователь. Тогда озвучивается отбой (если включено) и снимается индикация.
- Кнопки «Тест …» только демонстрируют: сирена, короткая анимация и «Это проверка
  оповещения…», без состояния тревоги и постоянной индикации.
- Реакция: сирена → `announce(text,"alert")` → LED-сцена → постоянное кольцо до ack/отбоя.
- Повтор раз в `repeatMin`; ack подавляет повторы до смены типа/эскалации.
- Webhook: `POST /api/plugins/alerts/webhook`, JSON
  `{"type":"bpla|rocket|wind|sea_storm|ack|clear","text":"...","place":"..."}`.
  Токен (`webhookToken`) обязателен: пока он не задан, webhook отвечает 403; при выключенном
  плагине — 409. Токен передаётся в теле или query (`?token=`), т.к. `HttpRequest` ядра
  не содержит произвольных заголовков. Секрет не отдаётся в `GET /api/plugins`.
- UI: верхний баннер при тревоге и карточка настроек в `web_ui/plugins.js`.

## Права

`assistant.announce`, `assistant.profile`, `assistant.preview`, `led.animation`,
`led.indicator`, `storage.kv`, `net.outbound`, `net.local`, `http.route`, `system.shell`.

Встроенные модули объявляют права в манифесте. JSON-плагинам при установке разрешены только
`storage.kv` и `net.outbound`; привилегированные права нельзя выдать самому себе.

## Файлы

```
daemon/src/plugins/plugin_host_types.hpp
daemon/src/plugins/plugin_manager.hpp/.cpp
daemon/src/plugins/live_personas_data.hpp
daemon/src/plugins/live_personas_plugin.hpp/.cpp
daemon/src/plugins/alerts_logic.hpp
daemon/src/plugins/alerts_plugin.hpp/.cpp
daemon/src/assistant/assistant_manager.hpp/.cpp
daemon/src/assistant/assistant_personalization.hpp   # 16 мужских голосов
daemon/src/system/station_helpers.cpp                # 30 голосов в normalize_voice_name
daemon/src/hw/framebuffer_hw.hpp/.cpp
daemon/src/main.cpp
daemon/web_ui/plugins.js, style.css
daemon/tests/plugin_host_test.cpp, live_personas_test.cpp, alerts_logic_test.cpp
daemon/CMakeLists.txt
plugins/index.json, plugins/SCHEMA.md
plugins/live-personas/plugin.json, plugins/alerts/plugin.json
scripts/build_plugins_index.py
```

## Сборка и тесты

```powershell
$cm = "C:\OpenStationDev\tools\cmake-3.31.6-windows-x86_64\bin\cmake.exe"
$ndk = "C:\OpenStationDev\tools\android-ndk-r27c"
& $cm -S daemon -B C:/OSMax/build -G Ninja `
  -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" `
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-28 -DANDROID_STL=c++_static `
  -DCMAKE_BUILD_TYPE=Release -DOPENSTATION_BUILD_TESTS=ON `
  -DCMAKE_MAKE_PROGRAM=C:/OpenStationDev/tools/ninja/ninja.exe `
  -DPython3_EXECUTABLE=C:/OpenStationDev/tools/python/python.exe
& C:/OpenStationDev/tools/ninja/ninja.exe -C C:/OSMax/build openstationd `
  plugin_host_test live_personas_test alerts_logic_test plugin_manager_test dsp_plugin_test
```

Тесты на станции (без деплоя):

```bash
adb push <bin> /data/local/tmp/<bin>
adb shell 'cd /data/local/tmp && ./plugin_host_test; echo EXIT=$?'
```

Python-каталог:

```bash
python scripts/build_plugins_index.py
python -m unittest discover -s plugins/tests -p "test_*.py" -v
node --check daemon/web_ui/plugins.js
```

## OTA

- `openstationd` и код плагинов обновляются вместе с прошивкой.
- `state.json`, `kv.json` и настройки плагинов лежат в `/data/local/openstation/plugins/`
  (`schemaVersion: 2`), OTA их не трогает.
- При откате неизвестные поля игнорируются.
- Секреты (webhook-токен) хранятся в `state.json` с `0600` и маскируются в API.

## Откат (после подтверждения деплоя)

На станции:

```sh
mkdir -p /data/local/openstation/backup/$(date +%Y%m%d_%H%M%S)
cp /data/local/openstation/openstationd /data/local/openstation/config.json \
   -t /data/local/openstation/backup/<ts>/
cp -r /data/local/openstation/plugins /data/local/openstation/backup/<ts>/
# откат:
cp /data/local/openstation/backup/<ts>/openstationd /data/local/openstation/openstationd
chmod 755 /data/local/openstation/openstationd
```

Скрипт `scripts/rollback_openstationd.sh [<ts>] [--with-config]` делает это по последнему
бэкапу с `openstationd` внутри; `config.json` возвращается только с `--with-config`.

## Известные ограничения

- Webhook-токен читается из тела/query, а не из заголовка (в `HttpRequest` нет карты заголовков).
- `uiMode: personas|alerts` реализован как встроенный UI (как `dsp`), без generic `uiSchema`.
- Голосовые команды могут отработать одновременно с tool-call модели; действия идемпотентны.
- Проверка на живой сессии Gemini, реальные radar/weather и OTA — только после отдельного
  подтверждения пользователя.
