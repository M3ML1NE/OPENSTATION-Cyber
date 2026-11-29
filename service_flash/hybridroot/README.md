# YNDX-0008 HybridRoot + AMLogic WorldCup / Fastboot Kit

Автономный комплект (без OTA-стенда и без ADB): предполагает, что на колонке уже стоит прошивка `5000000921` и доступен сетевой ADB (`adb connect <IP>:5555`).

## Состав архива
- `hybridroot/` — установка `HybridRoot` (`rootd` в `/odm`, Permissive SELinux)
- `scripts/make_misc.py` — генератор персонального `misc/misc_openstation.img` (под `serial` и `hw_rev` вашей колонки)
- `scripts/make_misc_usb.py` — генератор `misc/misc_update_unlocked.img` и `misc/misc_fastboot.img`
- `scripts/flash_worldcup.py` — прошивальщик 5 разделов (`vbmeta`, `logo`, `vendor`, `system`, `misc`) по USB в режиме AMLogic WorldCup
- `misc/misc_update_unlocked.img` — готовый BCB-образ перевода в **AMLogic WorldCup Burn Mode** (`update 60000;`)
- `misc/misc_fastboot.img` — готовый BCB-образ перевода в **Fastboot** (`fastboot;`)
- `amlogic/` — `flash_service.py`, `update.exe`, DLL, `pyamlboot`, драйверы `WorldCup_Device` (`amlogic/Drivers/InstallDriver.exe`)
- `rom/` — папка для 4 образов OpenStation Max (`vbmeta.img`, `logo.img`, `vendor.img`, `system.img`)

## Быстрая последовательность

### 1. Проверка Build Gate (`5000000921`) и снятие параметров колонки
```sh
adb connect <IP>:5555
adb -s <IP>:5555 shell "getprop ro.product.device; getprop ro.build.display.id; getprop ro.serialno; getprop ro.boot.hardware.revision; getprop ro.boot.hardware.amlogic_dt_id; uname -r"
```
Должно быть: `yandexstation_2`, `PPR1.180610.011.5000000921`, ядро `4.9.113*`. Запишите `ro.serialno` и `hw_rev` (`3` для `YNDX-0008 rev3f`).

### 2. Установка HybridRoot (в Git Bash)
```sh
cd hybridroot
ANDROID_SERIAL=<IP>:5555 ./station-max.sh install --router-ip <ROUTER_IP> --dns-ip <ROUTER_IP> --yes
ANDROID_SERIAL=<IP>:5555 ./station-max.sh verify
```
Ожидается: `VERIFY PASS`, `uid=0(root)`, `Permissive`.

### 3. Бэкап 8 стоковых разделов (ОБЯЗАТЕЛЬНО!)
```sh
cd hybridroot
ANDROID_SERIAL=<IP>:5555 ./station-max.sh cmd 'mkdir -p /data/local/tmp/bk && for p in boot recovery vbmeta dtbo misc env odm cri_data; do dd if=/dev/block/$p of=/data/local/tmp/bk/$p.img bs=1048576; done && chown -R shell:shell /data/local/tmp/bk'
adb -s <IP>:5555 pull /data/local/tmp/bk ./backup_stock/
```
*(НИКОГДА не трогайте `/dev/block/bootloader`!)*

### 4. Сборка персонального `misc_openstation.img`
```powershell
python scripts/make_misc.py --serial <SERIAL> --hw-rev 3 --out misc/misc_openstation.img
```
Положите `vbmeta.img`, `logo.img`, `vendor.img`, `system.img` от OpenStation Max в папку `rom/`.

### 5. Перевод колонки в AMLogic WorldCup (или Fastboot)
**Для WorldCup Burn Mode (основной способ):**
```sh
adb -s <IP>:5555 push misc/misc_update_unlocked.img /data/local/tmp/misc_update.img
cd hybridroot
ANDROID_SERIAL=<IP>:5555 ./station-max.sh cmd 'dd if=/data/local/tmp/misc_update.img of=/dev/block/misc bs=1048576 && sync && reboot'
```
*(Для Fastboot используйте `misc/misc_fastboot.img` аналогично.)*

Подключите колонку к ПК кабелем **USB Type-C** (если драйвер ещё не стоит — запустите `amlogic/Drivers/InstallDriver.exe`).

### 6. Прошивка OpenStation Max по USB
Пока колонка в режиме WorldCup (окно 60 секунд после ребута):
```powershell
python scripts/flash_worldcup.py
```
Скрипт прошьёт `vbmeta` → `logo` → `vendor` → `system` → персональный `misc_openstation.img`, очистит `cache`/`data`, сохранит `lock=10000000` / `avb2=0` и перезагрузит колонку в OpenStation Max.
