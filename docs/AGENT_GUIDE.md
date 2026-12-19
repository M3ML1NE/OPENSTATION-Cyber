# OpenStation Max (`yandexstation_2`) — Полный гайд и контекст для агента

> Актуальное состояние репозитория: **v1.6.76** (`versionCode = 84`), ветка `main` (`origin/main`)
> Репозиторий: `C:\Users\admin\.gemini\antigravity\scratch\OPENSTATION`

---

## 1. Общая архитектура проекта

OpenStation Max превращает **Яндекс Станцию Макс** (`yandexstation_2`, SoC **Amlogic S905X2 / G12A**, Android 9 `PPR1.180610.011`) в полностью автономную колонку и ТВ-приставку без сервисов Яндекса.

### Основные компоненты
1. **`daemon/` (`openstationd` + `bootlogod`, ARM64 C++ / NDK):**
   - `daemon/src/main.cpp` — оркестратор, config/telemetry, HTTP/WS API (`:8080`), OTA, аудиороутинг, микшер, `misc`/ревизия, таймеры, плагины, тулы ассистента (`ha_get_states`, `ha_call_service`, и т.д.).
   - `daemon/bootlogod/bootlogod.cpp` — ранний демон матричного экрана/кольца, запускаемый из `/init.rc` до старта Android UI (`kHandoffFlag = /dev/.openstation_boot_handoff`).
   - `daemon/src/hw/` — ALSA/AAudio аудиодвижок, NLMS AEC, микшер, матричный экран `fb4` (`25x16`) и кольцо `fb5` (`24x1`), перехват кнопок/пульта (`input_monitor`, `uinput_keys`), политика `hardvol_policy` и диагностика/ремонт `misc_repair`.
   - `daemon/src/assistant/` — `assistant_manager`, Wake Word (`sherpa-onnx` + `silero_vad`), офлайн ASR, `proxy_selector` (`smart-auto` + DNS fallback), `tls_ws_client` (Gemini Live), `timer_manager`.
   - `daemon/src/net/` — `http_client`, `ha_client.hpp` (Home Assistant REST), `spotify_music`, `media_receivers`, `mqtt_client`, `mdns_responder`, `adb_manager`, `web_tools`.
   - `daemon/src/plugins/` — `plugin_manager` + `dsp_plugin` (v2).
   - `daemon/web_ui/` — `index.html`, `app.js`, `plugins.js`, `spotify.js`, `style.css` (встраиваются в `web_assets.hpp` скриптом `daemon/tools/embed_web.py`).

2. **`launcher/` (`OpenStationLauncher.apk`, Kotlin Android TV):**
   - Главный экран со сферой (`MainActivity.kt`, `AliceOrbView.kt`, `HomeEqWidgetController.kt`), экраны музыки (`YandexMusicActivity.kt`, `YandexMusicApi.kt`, `YandexMusicPlayer.kt`, `StationAudioService.kt`), встроенный **Маркет** (`MarketActivity.kt`, `market/*`, принудительно закреплён), скринсейвер (`ScreensaverScenes.kt`, `SpatialScreensaverOverlay.kt`, 4K WebP), `DspEffectEngine.kt`, мастер настройки (`SetupWizardActivity.kt`), BLE-пульт (`BleRemoteManager.kt`), OTA UI (`OtaProgressActivity.kt`, `UpdateCompleteActivity.kt`), диалог `MiscRepairDialogHelper.kt`.

3. **`ime/` (`OpenStationIME.apk`):**
   - Клавиатура OpenStation. **Важно:** `scripts/build_firmware.ps1` по умолчанию оставляет `firmware/OpenStationIME.apk` без пересборки (для совместимости OTA со старых версий v1.3.x), если не передан `-RebuildIme`.

4. **`service_flash/` + `src_flasher/` (`OpenStationFlasher.exe`):**
   - GUI-инсталлятор на C#/.NET (`src_flasher/OpenStationFlasher.cs`) оборачивает Python PyInstaller движок (`service_flash/flash_service.py`), `pyamlboot` / `update.exe`, драйверы WorldCup USB (`1B8E:C003`) и базовые разделы `YAOSX 1.99` (`service_flash/OpenStationMax-base-1.99-partitions.zip`: `boot.img`, `dtbo.img`, `odm.img`, `product.img`).
   - Прошивает через 7-пиновый сервисный USB-порт: `boot`, `dtbo`, `odm`, `product`, `vbmeta`, `vendor`, `system`, затем `after_ubt.bat` (`store init`, `amlmmc enc`, `setenv silent 0`, `setenv lock 10000000`, `setenv avb2 0`, `saveenv`).
   - С версии 2.0.4 `flash_service.py` **никогда не пишет `misc`** и **не стирает `data`** (`--wipe-data` есть только в `scripts/flash_service_port.ps1`, но не в GUI/Python потоке `run_flash`). Отдельная утилита ремонта профиля — `POST_FIX_MISC.bat` / `scripts/post_fix_misc.ps1`; встроенные данные для распознавания профиля остаются в `openstationd`.

5. **`plugins/`:**
   - Каталог плагинов v2 (`plugins/index.json`, `plugins/dsp/plugin.json`).

---

## 2. Железо и ревизии Яндекс Станции Макс (`yandexstation_2`)

Критически важно понимать аппаратные ревизии! На этикетках и в народе многие ранние/средние платы называют `YNDX-0008`, но внутри есть **4 разные аппаратные конфигурации**.

### 2.1. Какие бывают `amlogic_dt_id` и ревизии платы

В `/vendor/etc/init/hw/init.amlogic.board.rc` и системных файлах поддерживаются следующие `ro.boot.hardware.amlogic_dt_id`:

| Группа платы | `amlogic_dt_id` | `hw_revision` | Wi-Fi / BT | Аудиокодеки / Усилители | Mixer XML (`audio.primary.amlogic.so`) |
|---|---|---|---|---|---|
| **Ранние YNDX-0008 (TI)** | `g12a_s905x2_dvt`, `_pvt`, `_rev3`, `_rev3f` | `1`, `2`, `3` | Intel 7265 (`8086:095a` PCIe, `8087:0a2a` USB BT, GPIO `482`/`493`, HAL `btlinux-1.0`) | **TI TAS5825M** (`2-004c`, `2-004d`), **PCM1774** (наушники `Headphone HPA Volume` 0..63 + инверсный `Headphone HPA Mute Switch`), **TLV320ADC3101** | `_tv.xml` / `_tv_2.xml` (`TDMOUT_A`, `hardvol_ti.xml`) |
| **YNDX-0008 / 00052 (Silergy + Intel)** | `g12a_s905x2_rev35f` | `4` | Intel 7265 (`8086:095a` / `8087:0a2a`, `btlinux-1.0`) | **Silergy SY6045S** (`2-002a`, `2-002b`), **ES8156** (`0-0008`), **ES7210** (`2-0040`) | `_tv_3.xml` / fallback (`TDMOUT_A`, `hardvol_sy.xml`, отдельного `_tv_4.xml` нет) |
| **YNDX-00053 (Realtek)** | `g12a_s905x2_rev375f` / `_rev376f` | `5` | **Realtek RTL8822ES** (SDIO `024c:a822`, `88x2es.ko`, UART H5 `/dev/ttyS1`, `vendor.bluetooth-1-0`) | **Silergy SY6045S** (`2-002a`, `2-002b`), **ES8156** (`0-0008`), **ES7210** (`2-0040`) | `_tv_5.xml` (`TDMOUT_B`, `hardvol_sy.xml`) |
| **YNDX-00053 (Unisoc)** | `g12a_s905x2_rev375f` / `_rev376f` | `5` | **Unisoc UWE5621** (SDIO `0000:0000`, `uwe5621_bsp_sdio.ko`, `sprdwl_ng.ko`, `sprdbt_tty.ko`, `/dev/ttyBT0`, `vendor.bluetooth-1-0`) | **Silergy SY6045S** (`2-002a`, `2-002b`), **ES8156** (`0-0008`), **ES7210** (`2-0040`) | `_tv_5.xml` (`TDMOUT_B`, `hardvol_sy.xml`) |

### 2.2. Идентификация реального железа через EEPROM (`quasar_pcba_ids`)
Независимо от того, что прописано в `misc`/DTB, модуль ядра `quasar_pcba_ids.ko` читает EEPROM всех плат на шине I2C-0 (`0-0051`..`0-0057`):
```sh
cat /sys/devices/platform/pcba_ids/pcba_ids_drv/pcba_ids
```
- Ключевой объект — `"name": "bp"` (базовая плата / усилители) и `"som"`:
  - На тестовой плате `00052`: `som.model = 52`, `bp.model = 52` (`revision 2.5.2`), при этом дочерние платы (`led_ring`, `mics`, `dc_ethernet`) имеют `model = 8`.
  - На ранних TI-платах `bp.model = 8`.
- **Выбор симлинков прошивки усилителей (`/vendor/bin/amplifiers_fw.sh`)** проверяет наличие:
  `/sys/bus/i2c/drivers/tas5825m/2-004c/settings_file` -> если есть, это TI; иначе `/sys/bus/i2c/drivers/sy6045s/2-002b/settings_file`.

---

### 2.3. Как U-Boot собирает параметры ядра и зачем нужен `misc` (универсальный misc, v1.6.64)
- `preboot` -> `run storeargs` (из env: `initargs`, `jtag=${jtag}`, `androidboot.hardware.revision=${hw_rev}`, `androidboot.hardware.amlogic_dt_id=${aml_dt}`, яркость кольца/экрана) -> `run cmdline_keys` (серийник/MAC/deviceid из keyman) -> `bcb uboot-command` -> `switch_bootmode` -> `storeboot`. DTB ядра выбирается по `${aml_dt}`.
- `bcb uboot-command` выполняет команду из `misc` (тег `uboot-command` по смещению 0, текст по смещению 64) **один раз** и очищает её. Блок A/B (`AB0`) лежит со смещения 2048 и не трогается.
- Старые образы (`service_flash/legacy/`) делали `setenv bootargs "..."` с шаблонным серийником `X10PBB0005RM1K`, без MAC, `androidboot.selinux=permissive`, `vbmeta.skip=1` и сразу `bootm` — в обход `switch_bootmode` (recovery/сброс не работали) и без смены DTB ядра (`aml_dt`).
- Универсальная команда (`daemon/src/hw/misc_universal.hpp`): `setenv silent 0;setenv lock 10000000;setenv avb2 1;setenv jtag disable;[setenv aml_dt X;setenv hw_rev N;]saveenv;`. Проверено на живой станции: команда выполняется, `saveenv` сохраняет env, misc очищается, cmdline остаётся штатным.
- `avb2 1` + разблокировка + наш `vbmeta` (флаги 2) — проверенная комбинация: U-Boot передаёт параметры AVB, загрузка «orange». При `avb2 0` раздел `vendor` (в DT fstab `fsmgr_flags=wait,avb`) монтируется только с `androidboot.vbmeta.skip=1`, который добавляли старые образы.
- В Android от `amlogic_dt_id` зависит BT HAL: `btlinux-1.0` (Intel: dvt/pvt/rev3/rev3f/rev35f) или `vendor.bluetooth-1-0` (Realtek/Unisoc: rev375f/rev376f); аудио-HAL смотрит `hardware.revision`.

## 3. Как стартует аудиосистема, Wi-Fi и I2C в ядре

### 3.1. Критическая цепочка инициализации звука (почему появляется `0:Loopback`)
1. `/init.rc` (`on init`) ставит `/sys/class/scp_ctrl/pause_scp = 1`, грузит 5 LED/PCBA-модулей (`quasar_led_screen`, `gowin_led_device`, `leds-is31fl32xx`, `quasar_led_ring`, `quasar_pcba_ids`) и запускает `/sbin/bootlogod`.
2. `/vendor/bin/rc_local.sh` (стартует как `service rc_local`, `class main`) выставляет `setprop vendor.load_i2c_modules 1` и ждёт `vendor.i2c_modules_ready == 1` (таймаут 5 сек), затем запускает `/vendor/bin/amplifiers_fw.sh`, далее фон `openstationd` и сторож ADB.
3. По триггеру `on property:vendor.load_i2c_modules=1` (`init.amlogic.board.rc:169-193`) загружаются **все** модули аудиокодеков (`tas5825m`, `sy6045s`, `pcm1774`, `es8156`, `tlv320adc3101`, `es7210`), затем вызывается:
   - `/vendor/bin/check_sound_ready.sh 0` (ждёт до **5 сек** появления `/sys/class/sound/pcmC0D0p`),
   - **`insmod /vendor/lib/modules/snd-aloop.ko`** (`Loopback`),
   - `check_sound_ready.sh 1`.
4. **Почему `AML-AUGESOUND` пропадает полностью (`cards=0:Loopback`)?**
   - Машин-драйвер `asoc-aml-card auge_sound` регистрирует карту **только когда проинициализировались ВСЕ I2C-кодеки, перечисленные в `aml-audio-card,dai-link` текущего DTB**.
   - DeviceTree создаёт узлы в `/sys/bus/i2c/devices/*` (и их `modalias`) **даже если физической микросхемы нет на плате**!
   - Если физические кодеки не ответили по I2C (I2C NACK), симлинк `/sys/bus/i2c/devices/<dev>/driver` не создаётся, `AML-AUGESOUND` висит в `-EPROBE_DEFER`, `check_sound_ready.sh 0` выходит по таймауту через 5с, и `snd-aloop.ko` занимает `card 0` (`0:Loopback`).

### 3.2. Hardvol Passthrough (почему нельзя оставлять стоковый `hardvol_sy.xml`)
- Стоковый `android.hardware.audio@2.0-service` читает `/vendor/etc/hardvol_sy.xml` (или `hardvol_ti.xml`) и перезаписывает регистры громкости кодеков поверх демона.
- `openstationd` (`hardvol_policy.cpp:ensure_hardvol_passthrough_active`) заменяет `/vendor/etc/hardvol_sy.xml` на пустой шаблон с маркером `OPENSTATION_PASSTHROUGH` (с бэкапом оригинала в `/data/local/openstation/backup/hardvol_sy.xml` и перезапуском `vendor.audio-hal-2-0` + `audioserver`).
- После этого кривую громкости вуфера/твитеров/наушников полностью контролирует `openstationd` (`compute_amp_curve`, trims, `reconcile` в `main.cpp`).

### 3.3. Wi-Fi / BT и особенность Realtek `RTL8822ES`
- На `00053` при запуске под чужим `rev35f` DTB скрипт `init.amlogic.board.rc` не подаёт питание на SDIO (`/vendor/bin/wifi_power 1` срабатывает только под `rev375f`/`rev376f`).
- `misc_repair.hpp` (`detect_wireless_chip`) умеет дёрнуть `wifi_power 1` и найти Realtek (`024c:a822`) или Unisoc (`0000:0000`) в обход `amlogic_dt_id`.
- **Важный баг Realtek `RTL8822ES` (исправлен в v1.6.48):**
  - В `hardvol_policy.cpp` и `multiwifi.sh` (`scripts/build_service_images.ps1:1054-1073`): вызов `/vendor/bin/wifi_power 1` при **уже работающем** `wlan0`/`88x2es` сбрасывает или ломает модуль! И наоборот: если `wlan0` не поднялся, нужно `rmmod 88x2es` -> `wifi_power 0` -> `sleep 1` -> `wifi_power 1` перед `insmod 88x2es.ko`.
  - Ветка Realtek пока **не проверена на живой плате `00053`** (тестовая плата — Intel `00052`).

---

## 4. Решённые корневые проблемы и актуальный статус (на момент v1.6.49)

### 4.1. РЕШЕНО В v1.6.49: `AMLAUGESOUND card absent (cards=0:Loopback)` на станциях с прошитым `misc` (`jtag=disable` / `gpio-503`)
- **Как проявлялось (`192.168.1.51` и др.):** После прошивки `service_flash/misc.img` / `misc_00053.img` / `post_fix_misc.sh` на станциях `0008`/`00052` (с чипами `SY6045S + ES8156 + ES7210`, `pcba_ids bp 2.5.2`) в WebUI `v1.6.48` появилось:
  `I2C: 0-0008:es8156,2-002a:sy6045s(no-drv),2-002b:sy6045s,2-0040:es7210; cards=0:Loopback`.
- **Доказанная корневая причина (live verification на `192.168.1.51`):**
  1. В стоковом `env` U-Boot задаёт `jtag=disable`, отключая узел `/jtag` (`status = "disabled"`).
  2. Старые `misc.img` / `misc_00053.img` полностью перезаписывали `bootargs` командой `setenv bootargs "..."` **без параметра `jtag=disable`**.
  3. С активным `/jtag/status = "okay"` драйвер ядра `jtag` (`apao`) забирал `jtagao-gpios` (`gpio-502..505`), включая **`gpio-503` — пин `reset-gpios` усилителя `sy6045s 2-002a`**, из-за чего `dmesg` выдавал `sy6045s 2-002a: error requesting reset_gpio: -16` (`EBUSY`), и `AML-AUGESOUND` не регистрировалась.
- **Исправление в v1.6.49:**
  1. **В образах и скриптах (`misc.img`, `misc_00053.img`, `misc_repair_data.inc`, `post_fix_misc.sh`, `flash_service.py`):** в `bootargs` добавлен `jtag=disable`.
  2. **Постоянный ремонт по OTA (`misc_repair.hpp::ensure_misc_jtag_disabled`):** при старте `openstationd` проверяет `misc` и безопасно добавляет `jtag=disable` (без авто-перезагрузки, сохраняя `serialno`/`deviceid`, DTB и хвост `[1549..]`).
  3. **Мгновенный runtime-ремонт до `mixer.init(-1)` (`hardvol_policy.cpp::repair_jtag_audio_conflict_if_needed`):** останавливает `audioserver`/`vendor.audio-hal-2-0`, временно выгружает `snd_aloop`, отвязывает `/sys/bus/platform/drivers/jtag/unbind`, привязывает `2-002a`/`2-002b`, возвращает `AML-AUGESOUND` на `card 0`, загружает `snd-aloop` на `card 1`, прогоняет `/vendor/bin/amplifiers_fw.sh` и перезапускает аудиосервисы.
  4. **Ранний фикс в `/vendor/bin/rc_local.sh` (`build_service_images.ps1`, `deploy.ps1`):** отвязывает `jtag` перед `setprop vendor.load_i2c_modules 1`.

### 4.2. Остающийся техдолг / наблюдения
- **Ранние платы TI `YNDX-0008` (`rev=1..3`, `TAS5825M` + `PCM1774` + `TLV320ADC3101`):** образ `misc` для них по-прежнему отсутствует в репо (есть только `rev35f` и `rev376f`); `ensure_hardvol_passthrough_active()` пока патчит только `hardvol_sy.xml` (для TI в системе лежит `hardvol_ti.xml`).
- **Ветка Realtek `RTL8822ES` (`00053`):** фикс `wifi_power 0 -> 1` при отсутствии `wlan0` реализован, но ещё не проверен на живой плате `00053`.
- `OpenStationFlasher.exe` в `service_flash/flash_service.py` (`run_flash`) **не стирает раздел `data`** (пользователи после UBT-перепрошивки иногда удивляются, что Wi-Fi/данные сохранились). Полный вайп с запросом `-WipeData` есть только в `scripts/flash_service_port.ps1`.
- В `openstationd`, при ручном `adb install -r OpenStationLauncher.apk`, OTA-модуль хранит `localSha8` лаунчера отдельно от `/data/app/.../base.apk` (для тестирования OTA надёжнее проверять `/api/status -> firmwareVersion` и `pm path` / `dumpsys package com.openstation.launcher`).
- В `config.json` старой станции уже сохранён пользовательский `assistant.systemPrompt` — миграция не перезаписывает его (список тулов вроде `ha_get_states`/`ha_call_service` всё равно передаётся в объявлениях инструментов Gemini, но текст промпта для новых фич стоит учитывать).
- Ограничитель громкости `-0.2 dB (ratio 4.0)` в `DspEffectEngine.kt` оставлен намеренно как защита динамиков от клиппинга (синхронно с `dsp_plugin.cpp` и `DspEffectMapperTest.kt`).

---

## 5. Ключевые исправления в последнем релизе `v1.6.48` (`4d1b76f`)

1. **WebUI (`daemon/web_ui/app.js`):** исправлен сброс настроек подсветки/LED-экрана (снимок `activeDirty` до `dirtySections.clear()` в `pushConfig()` + флаг `configPushInFlight` в `applyTelemetry`).
2. **Пульт / EQ виджет (`HomeEqWidgetController.kt`, `MainActivity.kt`):** исправлена ловушка фокуса D-Pad на виджете Эквалайзера (`adjustingChannel < 0` позволяет выход влево/вправо на экран Музыки и сферу).
3. **Home Assistant (`daemon/src/net/ha_client.hpp`, `daemon/src/assistant/assistant_manager.cpp`, `daemon/src/main.cpp`):** добавлены тулы `ha_get_states` и `ha_call_service`, поиск на кириллице без учёта регистра UTF-8, поддержка доменов `automation`, `input_boolean`, `button`, `lock`, `humidifier`, `water_heater`.
4. **Прокси `smart-auto` (`daemon/src/assistant/proxy_selector.cpp`):** удалён мёртвый `ai-pool.comss.one`, добавлен `dns.comss.one` (`45.8.146.110`) с fallback на `TCP:53`, `"smart-auto"` больше не передаётся в `getaddrinfo()`; `/api/assistant/test` учитывает `geminiModel`.
5. **Яндекс.Музыка (`launcher/.../YandexMusicApi.kt`, `assistant_manager.cpp`):** добавлены `fetchAlbumTracks`, `fetchPlaylistTracks`, `fetchArtistTracks`, очистка шумовых слов, ранжирование по токенам и fallback `/search?type=all`; для ассистента закреплено требование кириллицы в `query` для `music_control`.
6. **Аудио & I2C & Realtek (`alsa_card_discovery.hpp`, `main.cpp`, `audio_engine.cpp`, `hardvol_policy.cpp`, `build_service_images.ps1`, `OpenStationFlasher.cs`):**
   - `(no-drv)` в `scan_sysfs_i2c_audio_codecs()` через `lstat(.../driver)`.
   - Исправлена опечатка копипаста в `set_amp_vols` для TI `Tweeters DSP`, масштабирование наушников `0..255 -> 0..63`, `reconcile_unlocked` для `ti_tas5825`.
   - Исправлено UB сдвига знакового `int16_t` в `audio_engine.cpp`.
   - Сброс `RTL8822ES` (`wifi_power 0 -> 1`) строго при отсутствии `wlan0`.

---

## 6. Как собирать, тестировать и релизить (Windows-окружение)

### 6.1. Окружение и тестовый стенд
- **Живая тестовая станция:** `192.168.0.124` (`00052`, `g12a_s905x2_rev35f`, `hwRevision=4`, Intel `7265`, `SY6045S + ES8156 + ES7210`).
- **ADB:** `adb connect 192.168.0.124:5555`
- **Важно про `curl` в Windows:** в shell выставлен `http_proxy`! Для запросов на локальную станцию всегда передавать `--noproxy "*"`:
  ```powershell
  curl.exe --noproxy "*" -sS http://192.168.0.124:8080/api/status
  ```
- **Инструменты в Windows:**
  - `JAVA_HOME`: `C:\Users\admin\AppData\Local\Programs\jdk-17-openstation`
  - `ANDROID_HOME`: `C:\Users\admin\AppData\Local\Android\Sdk`
  - `NDK`: `26.3.11579264`
  - `CMake`/`Ninja`: `C:\Users\admin\AppData\Local\Android\Sdk\cmake\3.22.1\bin` (не в системном `PATH` по умолчанию, добавлять перед вызовом `cmake --build`)
  - `Gradle`: `launcher\` не содержит `gradlew.bat`! Использовать системный кэш (`$env:USERPROFILE\.gradle\wrapper\dists\gradle-8.9-bin\...\gradle-8.9\bin\gradle.bat`) или смотреть резолвер в `scripts/build_firmware.ps1`.
  - `Python`: `C:\Program Files\Python39\python.exe`

### 6.2. Строгий порядок сборки релиза
> **Важно:** тест `service_flash/tests/test_direct_transport.py::test_pinned_rom_fallback_matches_published_manifest` жёстко сверяет `PINNED_ROM_*` и `ROM_FILES` в `service_flash/flash_service.py` побайтово с `rom/rom_manifest.json`!

1. Обновить версию и changelog во всех 7 местах:
   - `daemon/src/main.cpp` (`kFirmwareVersion`)
   - `daemon/web_ui/index.html` (`wizFwBadge`)
   - `launcher/app/build.gradle.kts` (`versionCode`, `versionName`)
   - `scripts/build_firmware.ps1` (`$Version`, `$Changelog`)
   - `scripts/deploy.ps1` (2 места: `$genMf.version`, итоговый `Write-Host`)
   - `src_flasher/OpenStationFlasher.cs` (`AssemblyVersion`, `AssemblyFileVersion`, fallback в `ResolveFirmwareVersion()`)
   - `daemon/web_ui/app.js` (fallback-версия в тостах/мастере)
   - `launcher/.../SetupWizardActivity.kt` (`CURRENT_WIZARD_VER` — поднимать, когда мастер должен открыться заново после OTA)
2. Собрать `firmware/` (`openstationd`, `bootlogod`, `OpenStationLauncher.apk`, `firmware/manifest.json`):
   ```powershell
   powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\build_firmware.ps1
   ```
3. Собрать сервисный ROM (`rom/*.img`, `rom/rom_manifest.json`, `dist/OpenStationMax-ROM-vX.Y.Z.zip`) — **требует подключённой по root ADB станции**:
   ```powershell
   adb connect 192.168.0.124:5555
   powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\build_service_images.ps1 -Version "X.Y.Z" -DeviceSerial "192.168.0.124:5555"
   ```
   *(Если нет папки `base_rom/`, скрипт автоматически копирует базовые образы из `rom/` в `%TEMP%\openstation_base_rom` и перепаковывает поверх.)*
4. Перенести точные размеры и SHA-256 из `rom/rom_manifest.json` в `service_flash/flash_service.py` (`PINNED_ROM_VERSION`, `PINNED_ROM_TAG`, `PINNED_ROM_NAME`, `PINNED_ROM_SIZE`, `PINNED_ROM_SHA256`, `ROM_FILES`), затем пересобрать `OpenStationFlasher.exe`:
   ```powershell
   powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\build_flasher.ps1
   ```
5. Прогнать все тесты и деплой на живую станцию:
   - Python + JS:
     ```powershell
     python -m unittest discover -s service_flash\tests -p "test_*.py" -v
     python -m unittest discover -s plugins\tests -p "test_*.py" -v
     python installer\test_after_ubt_batch.py
     python installer\test_flash_workflow.py
     Get-ChildItem daemon\web_ui\*.js | ForEach-Object { node --check $_.FullName }
     ```
   - Android (`launcher/`):
     ```powershell
     & $gradle :app:testDebugUnitTest :app:lintDebug --rerun-tasks --no-daemon --console=plain
     ```
     *(На `v1.6.48`: `total=41 failures=0 skipped=0`.)*
   - C++ NDK (`daemon/build_tests`, 31 тест, запуск на `192.168.0.124` в `/data/local/tmp/tests`):
     ```powershell
     $env:PATH = "C:\Users\admin\AppData\Local\Android\Sdk\cmake\3.22.1\bin;" + $env:PATH
     cmake --build .\daemon\build_tests --parallel
     ```
     *(На `v1.6.48`: `TOTAL=31 FAIL=0`. Примечание: в PowerShell при проверке exit code через `adb shell` обязательно экранировать `` `$? ``, иначе PowerShell подставит свой `$?` (`True`).)*
   - CI в GitHub Actions (`.github/workflows/ci.yml`) также гоняет хостовую сборку C++ с ASan+UBSan (`ctest --test-dir daemon/build-host --output-on-failure`).
6. Закоммитить, запушить в `main` и создать релиз через `gh release create vX.Y.Z ...` с OTA-ассетами:
   `firmware\bootanimation.zip`, `firmware\bootlogod`, `firmware\logo.img`, `firmware\manifest.json`, `firmware\openstationd`, `OpenStationFlasher.exe`, `firmware\OpenStationIME.apk`, `firmware\OpenStationLauncher.apk`, `firmware\openstation-ha-installer`, `OpenStation-Connect-X.Y.Z.html`. ROM-zip (`dist\OpenStationMax-ROM-*.zip`) прикладывается только если он собран для сервисного USB-флешера.
