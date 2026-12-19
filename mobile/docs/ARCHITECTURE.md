# Архитектура OpenStation Mobile

## 1. Цели

- Дать телефону доступ ко **всему** веб-пульту станции без дублирования 180 КБ JS.
- Работать на любом Android 6+ независимо от ABI и процессора станции.
- Не ломаться при обновлении прошивки: UI приходит со станции.
- Иметь нативную оболочку для того, что WebView делает плохо: выбор станции, проверка доступности, ошибки, файлы, back-навигация.

## 2. Слои

```
┌──────────────────────────────────────────────┐
│ SetupActivity                                │
│  ввод IP/порта, сохранённые станции, mDNS    │
└───────────────┬──────────────────────────────┘
                │ IntentKeys (baseUrl, name, fw)
┌───────────────▼──────────────────────────────┐
│ MainActivity                                 │
│  WebView + WebViewClient/WebChromeClient      │
│  progress, error overlay, downloads, files   │
└───────────────┬──────────────────────────────┘
                │ HTTP + WebSocket
┌───────────────▼──────────────────────────────┐
│ Станция OpenStation                          │
│  /  /api/status  /ws  /api/...               │
└──────────────────────────────────────────────┘
```

Вспомогательные классы:

| Класс | Ответственность |
|---|---|
| `StationAddress` | разбор `IP`, `IP:port`, `hostname`, `http(s)://...`, IPv6; pure JVM |
| `StationProbe` | GET `/api/status`, fallback на `/`, классификация ошибок |
| `StationStore` | SharedPreferences + JSON, до 12 станций, current/last host |
| `MdnsDiscovery` | `_http._tcp.` через `NsdManager`, multicast lock, таймаут |
| `IntentKeys` | единые ключи Intent между экранами |

## 3. Поток подключения

1. `SetupActivity` стартует всегда (в том числе при повторном запуске).
2. Поле адреса предзаполняется последней станцией, но автоподключения нет — пользователь нажимает «Подключиться».
3. `StationAddress.parse()` нормализует ввод.
4. `StationProbe.probe()` в фоновом `Executor`:
   - `GET {base}/api/status` (4 с connect, 6 с read);
   - 200 + JSON с признаками OpenStation → успех;
   - 401/403 → «требуется авторизация»;
   - иначе `GET {base}/`;
   - HTML содержит `openstation`/`station-max` → успех с неизвестной версией;
   - иначе ошибка.
5. При успехе станция сохраняется (если включено «Запомнить»), `MainActivity` получает `baseUrl`, имя и версию.
6. `MainActivity` загружает `baseUrl` в WebView. Дальше UI сам ходит в API и WebSocket.

## 4. Контракт со станцией

Приложение намеренно **не** дублирует все эндпоинты. Оно использует только:

- `GET /api/status` — проверка и метаданные (`device`, `firmwareVersion`, `hostname`, `ip`);
- `GET /` — fallback-проверка панели;
- `WS /ws` — работает внутри WebView;
- остальные `/api/...` — вызывает сама веб-панель.

Это значит, что новая прошивка с новыми вкладками/плагинами появится в приложении автоматически.

## 5. Настройки WebView

| Настройка | Значение | Причина |
|---|---|---|
| `javaScriptEnabled` | true | весь UI на JS |
| `domStorageEnabled` | true | настройки/сессии панели |
| `useWideViewPort` + `loadWithOverviewMode` | true | корректный `width=device-width` |
| `supportZoom` / `builtInZoomControls` | false | не ломать адаптивную вёрстку |
| `textZoom` | 100 | не менять размеры панели |
| `forceDark` / `isAlgorithmicDarkeningAllowed` | OFF | сохранить родную тёмную тему |
| `mixedContentMode` | compatibility | альбомные обложки/https-ресурсы |
| `allowFileAccess` | false | панели не нужен `file://` |
| `mediaPlaybackRequiresUserGesture` | true | без автозапуска видео |
| `userAgent` | + `OpenStationMobile/<version>` | будущая серверная детекция |
| `multipleWindows` | false | `window.open` остаётся в панели |

Дополнительно на `onPageFinished` внедряется небольшой CSS/JS:

- `window.__OPENSTATION_MOBILE__` — метка приложения;
- `overscroll-behavior-y: contain`;
- на узких экранах `font-size: 16px` для полей (меньше скачков при фокусе);
- нижняя навигация переводится в `flex` с горизонтальным скроллом: 7 вкладок
  имеют фиксированную ширину 68 px, основной экран не двигается, активная вкладка
  автоматически центрируется;
- верхний бар `.appbar` не переносится, а `.badges` становятся горизонтальным
  скроллером с фиксированными по ширине кнопками; ширина страницы не увеличивается;
- мини-плеер и карточка трека адаптируются на 420/360 px: уменьшаются обложка и
  кнопки, длинные названия обрабатываются прокруткой (см. ниже);
- название трека и исполнитель не обрезаются: `white-space: nowrap` +
  `overflow-x: auto`, а небольшой `requestAnimationFrame`-цикл прокручивает текст
  вперёд-назад с паузами; ручной свайп по тексту временно приостанавливает автопрокрутку;
- свайп влево/вправо по `.content` переключает разделы через клик по
  соответствующей вкладке нижнего бара. Свайп игнорируется на кнопках, полях,
  слайдерах, горизонтальных скроллерах и на самом нижнем баре; активная иконка
  подсвечивается и автоматически прокручивается в видимую область;
- совместимость-фиксы для известных багов веб-пульта:
  `#musicLoginCard[hidden]` и `#tmTimerFields[hidden]` принудительно скрываются.
  Это не меняет станцию, только локальное отображение.

## 6. Адаптация под экран

Веб-пульт уже содержит медиазапросы:

- `1100px` — две колонки → одна;
- `780px` — DSP-колонки;
- `760px` — скрывается sidebar, появляется bottom-nav, appbar становится sticky;
- `640px` — плеер и сетки в одну колонку;
- `600px` — мастер настройки.

WebView отдаёт станции реальную ширину в CSS px, поэтому на телефоне автоматически включается мобильная вёрстка. Приложение дополнительно:

- не блокирует ориентацию и обрабатывает `configChanges`, чтобы поворот не перезагружал панель;
- использует `adjustResize`, чтобы клавиатура не перекрывала поля;
- оставляет системные status/navigation bar тёмными;
- не добавляет свою шапку, чтобы не дублировать интерфейс станции.

## 7. Ошибки и восстановление

- `onReceivedError` (main frame) → overlay с понятным текстом и URL.
- `onReceivedHttpError` (main frame, ≥400) → overlay с кодом.
- `onReceivedSslError` → `cancel()`, без обхода сертификата.
- «Сменить станцию» открывает Setup в режиме результата; при успехе Main перезагружает новый URL.
- Back: сначала история WebView, затем диалог «Сменить станцию / Выход / Отмена».
- Падение render-процесса WebView обрабатывается системой; отдельный `onRenderProcessGone`
  для API 26+ запланирован в roadmap, чтобы не тянуть класс API 26 в minSdk 23.

## 8. Файлы

- `<input type="file">` (APK) → `onShowFileChooser` → системный picker → `parseResult`.
- Ссылки на скачивание (bootanimation zip и т.п.) → `DownloadListener` → `DownloadManager` в `Downloads`.
- На Android 6–9 запрашивается `WRITE_EXTERNAL_STORAGE`; на 10+ не требуется.

## 9. Данные

`SharedPreferences` `openstation_mobile`:

```json
{
  "stations": "[{\"scheme\":\"http\",\"host\":\"192.168.0.72\",\"port\":8080,\"baseUrl\":\"http://192.168.0.72:8080\",\"name\":\"Yandex Station Max...\",\"firmware\":\"1.6.47\",\"lastSeen\":1796140000000}]",
  "current": "http://192.168.0.72:8080",
  "last_host": "192.168.0.72",
  "last_port": 8080
}
```

Максимум 12 станций, сортировка по `lastSeen`.

## 10. Точки расширения

- `MainActivity.injectEnhancements()` — локальные CSS/JS-фиксы и feature-флаги.
- `StationProbe` — добавить `/api/config`/`/api/plugins` при появлении нативных экранов.
- `SetupActivity` — QR-сканер (ZXing без Google Services), импорт/экспорт станций.
- `StationStore` — миграция на DataStore/Room без изменения UI.
- `MainActivity` — нативные быстрые действия через FloatingActionButton/overlay.

## 11. Тесты

- `StationAddressTest` — 11 кейсов: IPv4, hostname, IPv6, полный URL, порты, ошибки.
- Дальше: unit-тесты `StationStore` (через Robolectric или выделение JSON-слоя), instrumented-тесты WebView на реальном устройстве.
