# Медиа-карточка станции в шторке Android — план v0.2.0

Референс: системная медиа-карточка с обложкой, названием, исполнителем,
prev/play/next, лайком и прогресс-баром.

**Статус:** реализовано в `0.2.0`; в `0.2.2` (`versionCode 7`) компактная
тройка карточки — **prev / play-pause / next**, как в референсе. Лайк и
«Алиса» доступны в развёрнутом виде (Android показывает в компактной
карточке максимум три действия). Сборка debug/release проходит, 17
unit-тестов и lint зелёные. Проверено на живой станции (`1.6.59`):
`/api/status` и `/ws` отдают ожидаемые поля.

## 1. Что уже даёт станция (проверено по коду `daemon/`)

| Возможность | Endpoint / поле | Примечание |
|---|---|---|
| Состояние плеера | `GET /api/status` → `music` | `playing`, `paused`, `buffering`, `ducked`, `title`, `artist`, `album`, `coverUrl`, `durationMs`, `positionMs`, `liked`, `trackId`, `seq`, `updatedMs` |
| Живые обновления | `GET /ws` (WebSocket) | `{"type":"telemetry","data":{...}}` при изменении, не реже ~1 раза в секунду |
| Play/pause | `POST /api/music/command` `{"cmd":"music_action","action":"PLAY_PAUSE"}` | то же для `NEXT`, `PREV`, `LIKE`, `PLAY_LIKED` |
| «Моя волна» | `{"cmd":"play_my_wave","mood":"any","openUi":false}` | mood: `energetic`, `fun`, `calm`, `sad` |
| Поиск и запуск | `{"cmd":"play_query","query":"...","openUi":false}` | |
| Открыть Яндекс Музыку на ТВ | `{"cmd":"launch_music"}` | |
| Алиса: слушать | `POST /api/assistant/trigger` `{"reason":"mobile"}` | слушает микрофон станции, не телефона |
| Алиса: стоп | `POST /api/assistant/stop` `{}` | |
| Алиса: текст | `POST /api/assistant/text` `{"text":"..."}` | только при `enabled && mode=="gemini"` и заданном ключе |
| Статус Алисы | `GET /api/status` → `assistant.state`; WS `assistant_event` | `idle`, `connecting`, `listening`, `thinking`, `speaking`, `error` |
| Громкость | `POST /api/audio/volume` `{"percent":N}`; статус `audio.volumePercent` | на тестовой станции не поднимать выше 20 |

Ограничения API: нет авторизации и CORS — управлять станцией может любое
устройство в той же сети. Приложение это не исправит; можно только
предупредить пользователя в настройках.

## 2. Архитектура

Один foreground-service — один источник правды для всех поверхностей:

```
PlaybackService (FGS, type=mediaPlayback)
  ├─ OkHttp WebSocket /ws  ──► StationMusic / StationAssistant
  ├─ HTTP-команды /api/music/command, /api/assistant/*
  ├─ android.media.session.MediaSession ──► карточка в шторке, lockscreen, BT, Auto
  ├─ AppWidget (этап 2)    ──► Glance/RemoteViews
  └─ QS Tile (этап 3)      ──► плитка «Алиса» / play-pause
```

Классы (Kotlin):

- `PlaybackService : Service` — жизненный цикл, WS, команды, нотификация.
- `android.media.session.MediaSession` + `PlaybackState`/`MediaMetadata` —
  штатный системный плеер без локального аудио.
- `StationMusic` / `StationAssistant` — data-классы, парсинг JSON.
- `StationMediaClient` — OkHttp WebSocket + HTTP-команды.
- `Notification.MediaStyle` — карточка с 5 действиями (like/prev/play/next/Алиса).

Решение: используем **платформенный** `MediaSession`, а не AndroidX Media3,
потому что проект живёт с `android.useAndroidX=false` и не тянет AndroidX.
Это даёт тот же системный вид карточки, lockscreen, BT и Android Auto.

Поток данных:

1. Service подключается к `ws://<host>:<port>/ws`.
2. `telemetry.data.music` → обновление `MediaMetadata` / `PlaybackState`.
3. Кнопка в шторке → HTTP-команда → станция меняет состояние → WS присылает
   новое состояние (оптимистичный UI не обязателен, задержка ~200–500 мс).
4. `assistant_event` → иконка «Алиса» меняется на «стоп», в подзаголовке
   статус «Слушаю/Думаю/Говорю».

## 3. Карточка: что и откуда берётся

| Элемент референса | Источник | Реализация |
|---|---|---|
| Обложка | `music.coverUrl` | OkHttp → Bitmap 320 px → `METADATA_KEY_ALBUM_ART` + large icon |
| Название | `music.title` | `METADATA_KEY_TITLE`, обрезается системой с «…» |
| Исполнитель | `music.artist` | `METADATA_KEY_ARTIST` |
| Прогресс и время | `positionMs` / `durationMs` | `PlaybackState` + интерполяция от времени получения, скорость 1.0 |
| Like | `music.liked` | `music_action` `LIKE`, иконка заполненная/пустая |
| Prev / Play / Next | `music_action` | `PlaybackState.ACTION_*` |
| Алиса | `assistant.state` | custom action: `trigger` ↔ `stop` |
| Тап по карточке | — | открыть `MainActivity` (WebView станции) |
| «Трансляция» (cast) | — | **не будет**: это системный output switcher, у приложения нет локального аудио. Заменяем на кнопку «Алиса» или убираем |

## 4. Отличия от референса (важно)

- Название в системной карточке **не бежит строкой** — только многоточие.
  Marquee остаётся в самом приложении и на экране станции.
- Фон/подсветка карточки на Android 13+ подбирается системой по обложке;
  на Android 9–12 карточка будет классической, без большого скругления.
- В шторке нет слайдера громкости — только кнопки. Громкость будет в
  приложении/виджете (и с ограничением 20% на время тестов).
- Одновременно в системе может быть две медиа-сессии (телефон + станция).
  Аудиофокус мы не запрашиваем, музыка на телефоне не останавливается, но
  кнопки гарнитуры будут управлять последней активной сессией.
- Карточка показывается, только когда станция играет или на паузе. В idle
  сессия деактивируется, чтобы не занимать место в шторке.
- Если станция недоступна — карточка показывает последнее состояние и
  «нет связи», команды не отправляются.

## 5. Разрешения и манифест

```xml
<uses-permission android:name="android.permission.POST_NOTIFICATIONS" />
<uses-permission android:name="android.permission.FOREGROUND_SERVICE" />
<uses-permission android:name="android.permission.FOREGROUND_SERVICE_MEDIA_PLAYBACK" />

<service
    android:name=".PlaybackService"
    android:exported="false"
    android:foregroundServiceType="mediaPlayback" />
```

Зависимости: только `com.squareup.okhttp3:okhttp` (WS + загрузка обложек).
AndroidX/Media3 не добавлялись, `android.useAndroidX` остаётся `false`.

## 6. Этапы

**v0.2.0 — шторка (реализовано, ждёт проверки на телефоне)**
1. [x] `StationMusic`/`StationAssistant` + парсинг `/api/status` и WS.
2. [x] `StationMediaClient` + переподключение WS (backoff), ping, таймауты.
3. [x] `PlaybackService` + платформенный `MediaSession` + медиа-карточка.
4. [x] Кнопки like / prev / play / next; прогресс; обложка.
5. [x] Кнопка «Алиса» (trigger/stop) + статус в подзаголовке.
6. [x] Разрешения, канал уведомлений, остановка сервиса в idle.
7. [x] Сборка, 17 unit-тестов, lint 0 errors.
8. [ ] Проверка внешнего вида и кнопок на живом телефоне.

**v0.3.0 — виджет**
- Glance 4x1 и 4x2: обложка, название, prev/play/next, like, «Алиса».
- Обновление пушами из сервиса; без сервиса — последнее состояние + «обновить».
- Ограничение: в виджете нет marquee, название в 1–2 строки с многоточием.

**v0.4.0 — плитки и ассистент**
- QS Tile «Алиса» (tap = trigger/stop), QS Tile «Музыка» (play/pause).
- Ярлык/App Action «Спросить OpenStation» → `assistant/text`.
- Опционально: телефонный STT (`RecognizerIntent`) → текст на станцию.

## 7. Тест-план

- [ ] Карточка появляется при старте трека и исчезает в idle.
- [ ] Обложка, название, исполнитель, время, прогресс совпадают с Web UI.
- [ ] Prev/play/next/like работают из шторки, lockscreen, гарнитуры.
- [ ] Пауза с пульта станции отражается в шторке.
- [ ] «Алиса»: запуск, статусы listening/thinking/speaking, остановка.
- [ ] Нет ключа/ассистент выключен — понятная ошибка, не краш.
- [ ] Потеря Wi-Fi → «нет связи», после возврата WS переподключается.
- [ ] Android 9/12/13/14: вид карточки, разрешение на уведомления.
- [ ] Батарея: сервис не жрёт заряд в фоне (WS 200 мс → фильтр полей).
- [ ] Громкость не поднимается выше 20 при тестах.

## 8. Риски

- FGS на Android 12+ нельзя стартовать из фона; запуск — из Activity,
  виджета или плитки, с обработкой исключения.
- На Xiaomi/Samsung агрессивная экономия батареи может убивать сервис —
  нужен запрос на исключение из оптимизации.
- `coverUrl` может быть тяжёлой; грузить в фоне, кэшировать, ограничивать
  размер (иначе RemoteViews/уведомлениетормозит).
- Позиция трека приходит с задержкой; без интерполяции прогресс будет
  «дёргаться».
- Две медиа-сессии на телефоне конкурируют за кнопки гарнитуры — это
  системное поведение, не баг приложения.
