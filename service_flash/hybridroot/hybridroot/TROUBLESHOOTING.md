# Ошибки и recovery (1.2.1)

Команды — из корня распакованного архива `station-max-hybrid-1.2.1`.

## Быстрая диагностика

```sh
./station-max.sh status
./station-max.sh verify
./station-max.sh diag
```

`diag` прикладывает ZIP с безопасным набором полей. Не отправляйте в чат
`rootout`, `rootstatus` целиком, `logcat` и вывод `ls -lZ`: там могут быть
адреса и пути.

## Частые ошибки

### `unsupported build`

Build/fingerprint/kernel не совпали. Ничего не записано. Архив только для
0921.

### `a second root/bootstrap channel is present`

Найдено одно из имён `root-bridge`, `esc-bridge`, `esc36449`, `cve36449`.
Не запускайте install/rollback и новый bootstrap. Сначала reboot, затем
`status`. Если канал остался после reboot — разбираться, не торопиться.

### `operation state is corrupt`

`/data/local/tmp/rootd-op.state` повреждён или не является обычным файлом.
Установщик не перезаписывает его. Сохраните файл для разбора; не удаляйте
вслепую, иначе потеряется путь к original backup.

### `BASE already exists`

Staging создаётся в новом `/data/local/tmp/station-max-hybrid.XXXXXX`.
Пользовательский `BASE` должен быть новым. Чужой каталог не удаляется.

### `invalid install.conf`

Конфиг читается как данные. Нужны ровно три строки:

```text
ROUTER_IP=192.0.2.1
DNS_IP=192.0.2.53
IPV6=none
```

Многострочные значения, пробелы, `;`, `$`, кавычки и неизвестные ключи
отклоняются. Ошибка конфига не меняет state.

### `pre-backup phase` / `install already started`

- `phase=install_started` или `backup_started`: `/odm` ещё не изменён;
  повторный `install` создаст настоящий original backup.
- `phase=backup_complete`, `writing`, `files_written`, `verified`,
  `failed` с backup: новый bootstrap не запускать; `status`, затем
  `rollback`.

```sh
adb shell cat /data/local/tmp/rootd-op.state
```

### `ADB was lost` / `operation timed out`

Результат неизвестен. Сначала reconnect и `status`; автоматического retry
bootstrap нет. Если state показывает запись — `rollback`. `OP_TIMEOUT`
не даёт `VERIFY PASS`/`HEALTHY`.

### `/odm may still be rw`

Вернуть ro и проверить:

```sh
adb shell "mount -o ro,remount /odm"
adb shell "mount | grep ' /odm '"
```

Успешное завершение при rw не объявляется.

### `queue timeout` / `refused` / `cleanup=incomplete`

```sh
adb shell cat /data/local/tmp/rootstatus
adb shell 'tail -20 /data/local/tmp/rootout'
```

Не удаляйте `rootout` во время работы. Обрезанный блок, чужой `boot_id` и
неполный cleanup не считаются успехом.

## rootd есть, но очередь не отвечает

Не запускайте второй bootstrap. Проверьте:

```sh
adb shell cat /data/local/tmp/rootstatus
adb shell cat /proc/sys/kernel/random/boot_id
adb shell 'ps -A -o NAME | grep -E "rootd|root-bridge|esc-bridge|esc36449|cve36449"'
```

Если статус старый — reboot и `status`. Если после reboot rootd не отвечает,
recovery только после остановки rootd: `rollback --bootstrap`.

## Нет `PROTECTED` после reboot

```sh
adb shell cat /data/local/tmp/rootstatus
adb shell 'ps -A -o PID,NAME | grep -E "rootd|root-bridge|esc-bridge|esc36449|cve36449"'
```

- `ROOT_ONLY`, `bootstrap-pending` — подождать 20–40 секунд.
- `UNSUPPORTED` — откат.
- rootd нет — откат через bootstrap.
- второй канал — остановиться и разобраться.

## Откат

```sh
./station-max.sh rollback
```

Если state нет:

```sh
./station-max.sh rollback /data/local/tmp/rootd-backup-...
```

Изменённый `rootd.conf` не принимается автоматически:

```sh
./station-max.sh rollback --replace-config
```

Изменённый файл сохраняется в `/data/local/tmp/rootd-conf-replaced.*`.
Старый backup без `COMPLETE` — только с `--allow-unmarked`.

## Что не делать

- Не перепрошивать boot/vbmeta/radio.
- Не запускать `root-bridge` вручную при живом rootd.
- Не удалять `/odm/bin/rootd` при работающем rootd: можно получить EBUSY
  на remount ro и потребуется reboot.
- Не отправлять в чат полный `rootstatus`/`rootout`.
