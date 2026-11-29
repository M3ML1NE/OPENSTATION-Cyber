# Полная инструкция прошивки Яндекс Станции Макс (`YNDX-0008`) на OpenStation Max через AMLogic WorldCup / Fastboot

> **Один комплект: получение `root` (`0921` + `HybridRoot`) → перевод в AMLogic Burn Mode / Fastboot через BCB `misc` → прошивка образа OpenStation Max по USB.**
>
> **Почему именно через AMLogic WorldCup, а не через `dd` внутри Android:**
> На `YNDX-0008` стоит eMMC **8 ГБ** (мало места в `/data`) и включён `dm-verity` (`restart_on_corruption`) на `system`/`vendor`. Прошивка по USB в режиме U-Boot WorldCup полностью исключает обрыв записи из-за `dm-verity`, не требует раскладывать образы по `/cache` и `/data` и занимает ~2 минуты.

---

## 0. Важные предупреждения (читать до начала)

1. **НИКОГДА не прошивать и не стирать `/dev/block/bootloader` (`p1`)** — включён eFuse Secure Boot, перезапись = необратимый кирпич.
2. **Не использовать чужой `misc.img`:** в `misc_openstation.img` зашиты серийный номер (`ro.serialno`), аппаратная ревизия (`hw_rev`) и `amlogic_dt_id` конкретной колонки (для `YNDX-0008` обычно `hw_rev=3`, `g12a_s905x2_rev3f`).
3. **Синтаксис Android `dd`:** штатный `/system/bin/dd` не понимает `bs=1M` — всегда писать **`bs=1048576`**.
4. **Драйвер AMLogic WorldCup на Windows:** должен быть установлен (идёт с Amlogic USB Burning Tool / `libusb` / `WorldCup Device`). Кабель — качественный **USB Type-C** (с линиями данных).
5. **Блокировка портов 53/67 на Windows** при работе OTA-стенда: если порт занят Windows ICS/Hyper-V, выполнить в PowerShell от Администратора:
   ```powershell
   Stop-Service SharedAccess, hns -Force
   ```

---

## 1. Необходимые файлы в `D:\0052`

- **OTA-стенд для отката на `5000000921`:** `D:\0052\final\01-adb-ota-kit\START.bat` + `D:\0052\ota\5000000921.zip`
- **HybridRoot (`rootd` в `/odm`):** `D:\0052\15\station-max.sh` (запускается через Git Bash `C:\Program Files\Git\bin\bash.exe`)
- **Генераторы BCB `misc`-образов:**
  - `D:\0052\make_misc.py` — собирает персональный `misc_openstation.img` для загрузки OpenStation Max
  - `D:\0052\make_misc_usb.py` — собирает `misc_update_unlocked.img` (AMLogic WorldCup Burn Mode) и `misc_fastboot.img` (Fastboot)
- **Прошивальщик по USB (WorldCup):** `D:\0052\flash_0008_worldcup.py` (использует `D:\0052\OPENSTATION-main\service_flash\flash_service.py`)
- **Эталонные образы OpenStation Max:** `D:\0052\OPENSTATION-main\rom\{vbmeta.img,logo.img,vendor.img,system.img}`

---

## Этап 1. Откат на `5000000921` и получение `root` (`HybridRoot`)

### 1.1. Откат на `5000000921` (получение сетевого ADB)
1. Запустить OTA-стенд `D:\0052\final\01-adb-ota-kit\START.bat` от Администратора (убедиться, что старый маркер `ota-served.flag` удалён).
2. Подключить колонку по Ethernet к стенду, сбросить через `sysrecovery` (зажатие кнопки `GPIOAO_2` при подаче питания) и дождаться подхвата и установки `5000000921.zip`.
3. После перезагрузки подключиться по ADB и пройти **Build Gate**:
   ```sh
   adb connect <IP>:5555
   adb -s <IP>:5555 shell "getprop ro.product.device; getprop ro.build.display.id; getprop ro.serialno; uname -r; id"
   ```
   **Обязательные совпадения:**
   - `ro.product.device` = `yandexstation_2`
   - `ro.build.display.id` = `PPR1.180610.011.5000000921`
   - `uname -r` = `4.9.113*`
   - Записать свой `ro.serialno` (например `X00B5E0008XXXX`) и `hw_rev`:
     ```sh
     adb -s <IP>:5555 shell "getprop ro.boot.hardware.revision; getprop ro.boot.hardware.amlogic_dt_id"
     ```

### 1.2. Установка `HybridRoot` (только `rootd` в `/odm`, без Dropbear)
Запускать строго в **Git Bash**:
```sh
cd /d/0052/15
ANDROID_SERIAL=<IP>:5555 ./station-max.sh install --router-ip <ROUTER_IP> --dns-ip <DNS_IP> --yes
```
*(Для стенда `192.168.50.x` → `192.168.50.1`; для домашней сети `192.168.1.x` → `192.168.1.1`.)*

После автоматической перезагрузки проверить root:
```sh
cd /d/0052/15
ANDROID_SERIAL=<IP>:5555 ./station-max.sh verify
ANDROID_SERIAL=<IP>:5555 ./station-max.sh cmd 'id; getenforce; mount | grep " /odm "'
```
Ожидается: `VERIFY PASS`, `uid=0(root)`, `Permissive`, `/odm` смонтирован в `ro`.

### 1.3. Обязательный бэкап стоковых разделов
Снять бэкап 8 ключевых разделов в `D:\0052\backups_0008\` (если ещё не снят для этой конкретной колонки):
```sh
cd /d/0052/15
ANDROID_SERIAL=<IP>:5555 ./station-max.sh cmd 'mkdir -p /data/local/tmp/bk && for p in boot recovery vbmeta dtbo misc env odm cri_data; do dd if=/dev/block/$p of=/data/local/tmp/bk/$p.img bs=1048576; done && chown -R shell:shell /data/local/tmp/bk'
adb -s <IP>:5555 pull /data/local/tmp/bk D:\0052\backups_0008\
```

---

## Этап 2. Подготовка `misc`-образов (BCB `uboot-command`)

### 2.1. Персональный `misc_openstation.img` (для запуска OpenStation Max)
Подставить свой `serial` и `hw_rev` (`3` для `YNDX-0008 rev3f`, `4` для `rev35f`, `5` для `rev375f`):
```powershell
python D:\0052\make_misc.py --serial <SERIAL> --hw-rev 3 --out D:\0052\backups_0008\misc_openstation.img
```
Скрипт создаст `1 MiB` BCB-образ с `uboot-command`:
- снимает блокировку `lock 10000000` и `avb2 0`,
- прописывает `bootargs` с `androidboot.selinux=permissive`, `androidboot.vbmeta.skip=1`, родным `serialno`/`deviceid`, `hardware.revision` и `amlogic_dt_id`,
- загружает ядро (`imgread kernel ${boot_part} ${loadaddr}; bootm ${loadaddr};`).

### 2.2. Образы перевода в AMLogic Burn Mode и Fastboot
```powershell
python D:\0052\make_misc_usb.py
```
Создаются два `1 MiB` образа в `D:\0052\backups_0008\`:
- **`misc_update_unlocked.img`** — переводит U-Boot в **AMLogic WorldCup USB Burn Mode** на 60 секунд:
  ```
  setenv silent 0;setenv lock 10000000;setenv avb2 0;setenv rabbit_hole_debug 1;saveenv;update 60000;
  ```
- **`misc_fastboot.img`** — переводит U-Boot в режим **`fastboot`**:
  ```
  setenv silent 0;setenv lock 10000000;setenv avb2 0;setenv rabbit_hole_debug 1;saveenv;fastboot;
  ```

---

## Этап 3. Перевод колонки в режим AMLogic WorldCup (или Fastboot)

### Вариант A: перевод в AMLogic WorldCup Burn Mode (основной для прошивки)
1. Залить `misc_update_unlocked.img` на колонку:
   ```sh
   adb -s <IP>:5555 push D:\0052\backups_0008\misc_update_unlocked.img /data/local/tmp/misc_update.img
   ```
2. Записать его в `/dev/block/misc` и перезагрузить колонку (через Git Bash):
   ```sh
   cd /d/0052/15
   ANDROID_SERIAL=<IP>:5555 ./station-max.sh cmd 'dd if=/data/local/tmp/misc_update.img of=/dev/block/misc bs=1048576 && sync && reboot'
   ```
3. **Подключить USB Type-C кабель от колонки к ПК.**
   После перезагрузки U-Boot выполнит `update 60000;` — в Диспетчере устройств Windows появится **WorldCup Device** (окно ожидания — 60 секунд).

### Вариант B: перевод в Fastboot (если нужен именно `fastboot`)
Те же 2 шага, но вместо `misc_update_unlocked.img` пушим и пишем в `/dev/block/misc` файл **`misc_fastboot.img`**:
```sh
adb -s <IP>:5555 push D:\0052\backups_0008\misc_fastboot.img /data/local/tmp/misc_fastboot.img
cd /d/0052/15
ANDROID_SERIAL=<IP>:5555 ./station-max.sh cmd 'dd if=/data/local/tmp/misc_fastboot.img of=/dev/block/misc bs=1048576 && sync && reboot'
```
После перезагрузки подключить Type-C к ПК и проверить `fastboot devices`.

> **Важно:** если колонка зависла в цикле `update 60000;` или `fastboot;` (т.к. команда записана в `/dev/block/misc`), она автоматически выйдет из него сразу после того, как на Этапе 4 в `misc` запишется `misc_openstation.img` (или стоковый `backups_0008\misc.img`).

---

## Этап 4. Прошивка образа OpenStation Max через AMLogic WorldCup

1. Убедиться, что в `D:\0052\flash_0008_worldcup.py` указан правильный SHA-256 вашего `misc_openstation.img` (если прошиваете другую колонку с другим серийником — обновите хеш `misc` в словаре `EXPECTED`).
2. Пока колонка в режиме **WorldCup Device** (подключена по Type-C), запустить:
   ```powershell
   python D:\0052\flash_0008_worldcup.py
   ```
3. Скрипт автоматически выполнит всю последовательность:
   - проверит размеры и SHA-256 всех 5 образов (`vbmeta`, `logo`, `vendor`, `system`, `misc_openstation`);
   - найдёт устройство по USB (`probe_burn_mode`);
   - инициализирует eMMC: `mmc dev 1` → `store init` → `amlmmc enc`;
   - прошьёт 5 разделов:
     1. `vbmeta` (`2 МБ`)
     2. `logo` (`2.25 МБ`)
     3. `vendor` (`536 МБ`)
     4. `system` (`1.55 ГБ`)
     5. `misc` (`misc_openstation.img`, `1 МБ`)
   - очистит `cache` и `data` (`store erase partition cache` / `data`);
   - сохранит unlock-переменные (`silent=0`, `lock=10000000`, `avb2=0`, `saveenv`) и выполнит `reset`.

4. **Не отключать питание!** Первая загрузка OpenStation Max после очистки `/data` занимает ~1–2 минуты.

---

## Этап 5. Проверка после прошивки

1. Подключить колонку к Wi-Fi (через лаунчер на ТВ или ADB).
2. Проверить доступность:
   - Веб-интерфейс OpenStation: `http://<IP>:8080`
   - Прямой root ADB:
     ```sh
     adb connect <IP>:5555
     adb -s <IP>:5555 shell "id; getprop ro.serialno; getprop ro.boot.hardware.revision; ps -A | grep openstationd"
     ```
3. При необходимости накатить свежие `openstationd`, `OpenStationLauncher.apk` / `OpenStationIME.apk` и `station-wakeword`.

---

## Откат на сток (если потребуется)

Перевести колонку в WorldCup Burn Mode (`misc_update_unlocked.img`), затем прошить обратно сохранённые на Этапе 1.3 образы из `D:\0052\backups_0008\` (`vbmeta.img`, `misc.img`, `env.img` и стоковые `vendor`/`system` из `5000000921.zip`).
