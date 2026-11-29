# Station Max Hybrid Root — 0921 (1.2.1)

Root + Permissive для **Яндекс Станции Макс** `yandexstation_2`, сборка
`PPR1.180610.011.5000000921`, kernel `4.9.113`. После холодного boot rootd
из `/odm` сам поднимает Permissive, B2 и DNS/DoT. Роутер и Mac для этого
не нужны.

Это не boot-патч, не `adb root`, не разблокировка vbmeta и не отключение
OTA. Другие сборки не поддерживаются; путь их проверки и портирования
описан в [OTHER-FIRMWARE.md](OTHER-FIRMWARE.md).

## Проверка ZIP

Рядом с архивом лежит `station-max-hybrid-1.2.1.zip.sha256`:

```sh
shasum -a 256 station-max-hybrid-1.2.1.zip
```

Сверьте строку с файлом `.sha256`. Это проверяет, что ZIP передан без
повреждений и не был подменён.

## Установка

Нужны установленный `adb` и уже работающий ADB shell станции. Включение
ADB установщик не выполняет. Проверка:

```sh
adb shell id
# ожидается uid=2000(shell)
```

Установка проверена на macOS и в нативном Git Bash на Windows 10.0.26100
с Android platform-tools 37.0.1. На Windows live пройдены install → reboot
→ verify → rollback → reboot → verify → повторный install. ADB-клиент
работал на Windows через локальный маршрут к существующему ADB-серверу.
Отдельно проверено прямое подключение Windows к станции: `adb connect`,
`status` и `verify` прошли без Mac и промежуточного туннеля.
`station-max.sh` не запускается напрямую из PowerShell или `cmd.exe`;
нужен Git Bash и `adb`. Если `adb` не в `PATH`:

```sh
ADB='C:/android/platform-tools/adb.exe' ./station-max.sh status
```

```sh
unzip station-max-hybrid-1.2.1.zip -d station-max-hybrid-1.2.1
cd station-max-hybrid-1.2.1
./station-max.sh install --router-ip 192.168.1.1 --dns-ip 192.168.1.53
```

`192.168.1.1` — роутер, `192.168.1.53` — адрес, DNS-запросы к которому
нужно перенаправить на роутер. Примеры заменить на свои. `--ipv6 none`
по умолчанию; `--ipv6 drop` добавляет блокировку IPv6 DoT.

Установщик:

1. проверяет build / fingerprint / kernel;
2. проверяет хеши `root-bridge`, `rootd`, `permissive`, `rootd.rc`;
3. проверяет, что нет второго root-канала (`root-bridge`, `esc-bridge`,
   `esc36449`, `cve36449`);
4. делает backup четырёх файлов в `/data/local/tmp/rootd-backup-*`;
5. пишет четыре файла в `/odm`, проверяет их и возвращает `/odm` в ro;
6. перезагружает станцию и ждёт `PROTECTED`, затем запускает `verify`.

Ожидаемый финал:

```text
INSTALL PASS
```

Если не нужен автоматический reboot:

```sh
./station-max.sh install --router-ip ... --dns-ip ... --no-reboot
adb reboot
./station-max.sh verify
```

## Команды

```sh
./station-max.sh status
./station-max.sh verify
./station-max.sh rollback
./station-max.sh diag
./station-max.sh cmd 'id; getenforce'
```

`status` различает `HEALTHY`, `BOOTING`, `BOOTSTRAPPING`,
`STUCK-ROOT-ONLY`, `DEGRADED`, `UNSUPPORTED`, `UNSUPPORTED-BUILD`,
`LEGACY-SELECTED`, `NO-ROOTD`, `SECOND-CHANNEL`, `ODM-RW`,
`NOT-INSTALLED`, `NO-STATUS`, `STALE-STATUS`, `UNKNOWN`. `HEALTHY`
выдаётся только после текущих проверок, общих с `verify`.

`verify` проверяет `boot_id`, `PROTECTED`, `getenforce`, ровно один rootd
без второго канала, `/odm ro`, хеши и metadata четырёх файлов, B2,
DNS DNAT и DoT DROP для TCP/UDP, IPv6 и очередь. Любой FAIL даёт
`VERIFY FAIL` и ненулевой код.

`diag` собирает ZIP для отправки в чат: только build/kernel, `boot_id`,
известные поля `rootstatus`, состояние mount, количество процессов, хеши
и metadata четырёх файлов. Свободный `reason`, адреса, токены и `rootout`
не попадают. Каталог 0700, файлы 0600.

## Что меняется

```text
/odm/bin/rootd
/odm/bin/permissive
/odm/etc/init/rootd.rc
/odm/etc/rootd.conf
```

Backup и состояние операции:

```text
/data/local/tmp/rootd-backup-<timestamp>/
/data/local/tmp/rootd-op.state
/data/local/tmp/rootd-op.lock
```

Путь backup и фаза хранятся в state. Повтор использует тот же backup и не
создаёт новый «исходный» из уже изменённого `/odm`. Ошибка конфига,
build gate, `ps`, mount или занятый lock не перезаписывают state.
Повреждённый state останавливает работу, а не сбрасывается.

Установка через bootstrap делает **одну** попытку. Перед ней публикуется
`/data/local/tmp/rootd-op.inflight`; автоматического второго bootstrap
нет.

## Откат

```sh
./station-max.sh rollback
```

С завершённой установкой путь backup берётся из state. Если state нет,
укажите путь явно:

```sh
./station-max.sh rollback /data/local/tmp/rootd-backup-...
```

Перед remount rw проверяются manifest и **точный** текущий набор из
четырёх хешей. Изменённый `rootd.conf` останавливает откат. Если изменение
намеренное:

```sh
./station-max.sh rollback --replace-config
```

Скрипт сначала сохранит изменённый файл в
`/data/local/tmp/rootd-conf-replaced.XXXXXX`, затем восстановит backup.
Старый backup без `COMPLETE` принимается только с `--allow-unmarked`.

Если rootd не работает:

```sh
./station-max.sh rollback --bootstrap /data/local/tmp/rootd-backup-...
```

`--bootstrap` разрешён только когда rootd не запущен. После reboot
проверяется ожидаемое состояние: предыдущий гибрид или stock.

## Recovery

- Оборвалось до backup: `/odm` ещё не изменён, повторный `install`
  безопасно создаст original backup.
- Оборвалось после backup: новый bootstrap не запускать; `status`, затем
  `rollback`.
- Остался `rootd-op.inflight`: следующий `install` удалит его только после
  `ps`, доказавшего отсутствие второго канала.
- Появился `esc36449`/`esc-bridge`/`cve36449`/`root-bridge`: остановиться,
  reboot, `status`; не запускать новый bootstrap.

Подробности — [TROUBLESHOOTING.md](TROUBLESHOOTING.md).

## Ограничения

- Только 0921. На другой сборке бинарники не запускать.
- OTA может перезаписать `/odm`; после OTA установку повторить.
- Permissive не переживает reboot сам по себе — его поднимает rootd.
- Bootloader, vbmeta, radio/modem, custom kernel/ROM не затрагиваются.
- SSH/SFTP, сетевые порты и постоянный SELinux-off не входят.
- Возможны panic/GPU-hang на Mali-пути. Только свой стенд.
- Не выдёргивайте питание во время установки. Прерванную операцию
  восстанавливайте по разделу Recovery.

**AS IS, no warranty.**

## Состав

```text
station-max.sh             install/status/verify/rollback/diag/cmd
bootstrap/root-bridge      первый root, 0921
hybrid/common.sh           общие проверки, state, lock, backup
hybrid/rootd               постоянный демон
hybrid/permissive          Permissive helper, 0921
hybrid/rootd.rc            init-сервис
hybrid/rootd.conf.example  пример конфига
hybrid/install-run.sh      bootstrap-обёртка install
hybrid/install-device.sh   установка на станции
hybrid/rollback-run.sh     bootstrap-обёртка rollback
hybrid/rollback-device.sh  откат на станции
OTHER-FIRMWARE.md          проверка и чек-лист портирования другой сборки
```
