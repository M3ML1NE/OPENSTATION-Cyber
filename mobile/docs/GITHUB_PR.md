# Как поделиться проектом через GitHub Pull Request

Проект **OpenStation Mobile** — отдельное Android-приложение. Оно не меняет
прошивку и не требует изменений в `openstationd`; интерфейс станции загружается
в WebView. Поэтому PR может быть либо в существующий репозиторий OpenStation
(как папка `mobile/`), либо в отдельный репозиторий приложения.

> **Обновление 0.2.5:** PR #16 с версией 0.1.3 уже смержен, папка `mobile/`
> есть в `Olegu621/OPENSTATION:main`. Чтобы обновить приложение, не нужно
> переоткрывать #16: создайте **новую ветку от текущего `main`** и новый PR.
> Архив: `OpenStationMobile-PR-mobile-0.2.5.zip`.

## Вариант A. PR в существующий репозиторий (например, `Olegu621/OPENSTATION`)

Сначала **свяжитесь с владельцем репозитория** и уточните, готов ли он принять
мобильное приложение отдельной папкой. PR — это предложение, а не принудительная
публикация.

1. На GitHub откройте целевой репозиторий и нажмите **Fork**.
2. Установите **GitHub Desktop** (проще всего) или **Git for Windows** — на этом
   компьютере Git/GitHub CLI пока не установлены.
3. В GitHub Desktop: **File → Clone repository → ваш fork**.
4. Создайте ветку, например `feat/mobile-0.2.5`.
5. Распакуйте готовый архив `OpenStationMobile-PR-mobile-0.2.5.zip` в корень
   клона. Внутри архива уже лежит папка `mobile/` с исходниками приложения.
   Должно получиться:
   ```
   OPENSTATION/
   ├── daemon/
   ├── launcher/
   ├── ime/
   └── mobile/
       ├── app/
       ├── gradle/
       ├── README.md
       └── ...
   ```
6. Проверьте, что не добавляются `mobile/app/build/`, `mobile/.gradle/`,
   `mobile/dist/` и `*.apk`. Это build-артефакты; APK лучше приложить к GitHub
   Release, а не коммитить в исходники.
7. Commit: `feat(mobile): update companion app to 0.2.5`.
8. Push в свой fork.
9. GitHub предложит **Compare & pull request**. База:
   `Olegu621/OPENSTATION:main`, сравнение: `ваш-логин:feat/mobile-0.2.5`.
10. Вставьте описание из `docs/PR_DESCRIPTION.md`, создайте PR.

Если репозиторий не `Olegu621/OPENSTATION`, замените owner/repo и base-ветку.

### Вариант A через Git CLI

```bash
git clone https://github.com/<ваш-логин>/OPENSTATION.git
cd OPENSTATION
git checkout -b feat/mobile-0.2.5
# распаковать OpenStationMobile-PR-mobile-0.2.5.zip в текущую папку
git add mobile
git commit -m "feat(mobile): add Android companion app"
git push -u origin feat/mobile-0.2.5
```

После push откройте ссылку, которую выведет GitHub, и создайте PR.

## Вариант B. Отдельный репозиторий приложения

Если приложение не должно жить внутри прошивки:

1. Создайте на GitHub пустой репозиторий, например `OpenStationMobile`.
2. Загрузите туда содержимое `OpenStationMobile` (без `build/`, `.gradle/`,
   `dist/`, `*.apk`). Можно использовать GitHub Desktop: **Add local repository**
   → **Publish repository**.
3. Чтобы поделиться с конкретным пользователем:
   - **Settings → Collaborators → Add people** — он получит доступ к репозиторию;
   - либо он делает fork, вы принимаете его PR;
   - либо вы делаете fork его репозитория и открываете PR туда, если это его проект.

PR всегда открывается **в репозиторий**, а не «в пользователя». Если у вас нет
прав на запись в чужой репозиторий, используйте fork → branch → PR.

## Что не нужно коммитить

- `app/build/`, `.gradle/`, `local.properties` — локальная сборка.
- `dist/` и `*.apk` — бинарники; для них лучше **Releases → Attach binaries**.
- `keystore.properties`, `*.jks`, `*.keystore` — ключи подписи.
- `.idea/`, `*.iml` — настройки IDE.

В проекте уже есть `.gitignore`, который всё это исключает.

## Проверки перед PR

```powershell
cd mobile
.\gradlew.bat assembleDebug
.\gradlew.bat testDebugUnitTest
```

Если проект лежит в пути с кириллицей и unit-тесты падают с
`ClassNotFoundException`, запустите тесты из ASCII-пути/ junction — это
особенность Gradle на Windows, не ошибка приложения.

## Что приложить к PR

- Краткое описание и зачем это нужно.
- Скриншоты экрана подключения и веб-пульта на телефоне (если есть).
- Информацию о тестировании: `assembleDebug`, 17 unit-тестов, `lintDebug`.
- APK — отдельным файлом в **Release**, не в git.
- Уточнить лицензию проекта (в текущем репозитории OpenStation нет корневого
  `LICENSE`; не выбирайте лицензию за автора без согласования).
