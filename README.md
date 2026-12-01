# sheets-server-c

Telegram-бот и Mini App для графика смен: показывает таблицу смен из Google
Sheets, считает рабочее время и заработок, знает, кто сегодня с кем работает
в кабинете. Чистый C + Docker.

## Что умеет

- **График смен** — таблица по месяцам в Mini App (данные — из Google Sheets,
  через буфер Supabase и файловые кэши отвечает за миллисекунды).
- **Коллеги по кабинету** — тап по ячейке кабинета показывает, кто работает
  в этот день там же (`/api/cabinet`).
- **Учёт времени** — кнопки «Пришла»/«Ушла» в боте и в Mini App, заполнение
  любого дня, правка и удаление отметок, итог заработка по месяцам.
  БД (Supabase) — первоисточник, Google-лист «Time tracking» — архив.
- **Светлая и тёмная темы** — кнопка 🌙/☀️ в шапке Mini App. По умолчанию
  берётся тема Telegram (или системная), ручной выбор запоминается
  в `localStorage` и приоритетнее темы Telegram.
- **Напоминания** — кнопка «Напомнить» в боте: разово на завтра
  (08:00/09:00/20:00 или за час до смены) либо каждый день по графику —
  за 15 минут до начала смены и в момент её конца, с призывом нажать
  «Пришла»/«Ушла». Хранится в Supabase, отправляется фоновым циклом.
  Настройка — [docs/REMINDERS.md](docs/REMINDERS.md).
- **График в чате** — кнопка **«📊 График»** в клавиатуре бота (или
  `/график`, `/graph`, команда `/graph` в меню «/»): бот присылает таблицу на
  неделю в моноширинном `<pre>` с рамкой — день, `смена:кабинет`
  (например `1:К1.1`) и **с кем работаем** (фамилия + инициал; если
  напарников несколько — `Фамилия И. +N`), сегодняшний день помечен `*`,
  под таблицей — сегодняшняя смена целиком с полными именами.
  Кнопки `◀`/`▶` листают недели (сообщение редактируется, а не
  дублируется), `⏱ Пришла`/`⏱ Ушла` отмечают время, `📅 Mini App`
  открывает полный календарь. Месяц и неделя закодированы в
  `callback_data`, поэтому навигация не зависит от памяти процесса.
  Напарники берутся из индекса кабинетов (`/tmp/cabinet_index.txt`, без
  сети); если индекса нет — из БД, не больше 8 запросов на показ.
  Меню «/» у поля ввода регистрируется через `setMyCommands`
  (`graph`, `track`, `remind`, `help`) при старте и раз в сутки.
- **Диагностика** — `/diag`, `/diag/cabinet`, `/diag/supabase`,
  `/diag/tracking`, `/health`, `/version`.

## Сборка и запуск

```bash
make build      # бинарник server_app (исходники в src/)
make run        # сборка + запуск с подгрузкой .env
```

## Переменные окружения

Обязательный минимум: `BOT_TOKEN`, `SPREADSHEET_ID`, `GOOGLE_API_KEY`,
`FROM_COL`, `TO_COL`, `SEARCH_NAME`, `MINIAPP_URL`, `PORT`.

| Переменная | Зачем |
|------------|-------|
| `BOT_TOKEN` | токен Telegram-бота (webhook и отправка сообщений) |
| `SPREADSHEET_ID`, `FROM_COL`, `TO_COL`, `SEARCH_NAME` | какую таблицу читать и чью строку считать своей |
| `GOOGLE_API_KEY` | чтение листов графика |
| `MINIAPP_URL`, `PORT` | адрес Mini App для кнопки меню и порт HTTP-сервера |
| `TRACKING_SHEET_ID` | лист «Time tracking» — архив отметок |
| `GOOGLE_SERVICE_ACCOUNT_JSON` | JSON-ключ Service Account (запись в Google) |
| `HOURLY_RATE` | ставка по умолчанию, если для месяца нет ставки в `month_rates` |
| `SUPABASE_URL`, `SUPABASE_SECRET_KEY` | БД — первоисточник учёта времени и буфер графика |
| `WEBHOOK_SECRET` | секрет подписи Telegram webhook (проверяется на `/webhook`) |
| `DIAG_TOKEN` | токен доступа к `/diag*`; если не задан — `/diag*` публичен (поведение прежнее) |

Служебные (обычно задавать не нужно): `SUPABASE_SYNC=0` — выключить буфер БД,
`TZ_OFFSET_SECONDS` — смещение локального времени, `WEB_DIR` — каталог статики,
`GOOGLE_API_BASE` / `GOOGLE_DRIVE_BASE` — подмена адресов Google в тестах.

Плюс алиасы и внутренние переопределения: `SUPABASE_SERVICE_ROLE_KEY`
(фоллбэк, если не задан `SUPABASE_SECRET_KEY`), `TRACKING_SHARE_EMAIL`
(на этот адрес шарится созданный лист «Time tracking»; виден в `/diag/tracking`),
`TRACKING_SHEET_TITLE` (имя листа, по умолчанию `Time tracking`),
`HEARTBEAT_PATH` (файл метки живости), `TRK_TOKEN_CACHE` (файл кэша токена
Service Account), `TRK_RATE_DIR` (каталог кэша ставок месяца
`trk_rate_<tab>`, по умолчанию `/tmp`; нужен для изоляции тестов),
`RENDER_GIT_BRANCH` / `RENDER_GIT_COMMIT` (что показывает `/version`).

`WEBHOOK_SECRET` и `DIAG_TOKEN` — часть контура безопасности, подробности и
порядок настройки в **[docs/SECURITY.md](docs/SECURITY.md)**. Модуль проверки
секретов (`src/server/auth.c`) в сборке: при заданных `WEBHOOK_SECRET` /
`DIAG_TOKEN` подпись `/webhook` и токен `/diag*` проверяются. Если переменные
не заданы, поведение прежнее (подпись не проверяется, `/diag*` открыт) —
таблица и порядок включения в `docs/SECURITY.md`.

Эти переменные код **не читает**, задавать их не нужно:
`PASSWORD`, `SUPABASE_PUBLISHABLE_KEY`, `SUPABASE_JWKS_URL`, `HOST_NAME`
(остались от ранних версий и внешних инструкций). `EMPLOYEE_MAP` и
`EMPLOYEE_RATES` тоже больше не используются: состав сотрудников берётся из
`SEARCH_NAME` и таблицы `schedule`, ставки — из `month_rates`/`HOURLY_RATE`.

Подробно — в `docs/TIME_TRACKING_SETUP.md` и `Dockerfile`.

## Тесты

```bash
make test-core       # чистое ядро: даты, смены, JSON, лист (без сети)
make test-supabase   # буфер Supabase и разборы domain-слоя (офлайн)
make test-reminders  # планы напоминаний (чистая логика)
make test-bot        # маршрутизация сообщений бота (Telegram подменён)
make test-http       # разбор HTTP-запроса: таймаут сокета, Content-Length, тело
make test-view       # текстовая сетка графика: недели, выравнивание, UTF-8
make test-auth       # секреты запроса: подпись webhook, токен /diag, 413
make test-backoff    # надёжность фона: backoff Google, «ошибка != пусто»,
                     # повтор Telegram, маркер суточного блока
make test            # полный C-агрегат: test-supabase test-core test-auth
                     # test-backoff test-reminders test-bot test-http test-view
                     # + bash tests/run.sh
make test-js         # логика Mini App (нужен jsdom)
```

## CI

`.github/workflows/ci.yml` на каждый push и pull request делает две вещи:

- **docker-build** — `docker build .`, то есть ровно та сборка, что и на Render:
  `gcc:14` с `-O2 -Wall -Wextra -Werror`. Главная проверка: локальный clang
  на macOS прощает предупреждения, которые gcc 14 с `-Werror` превращает
  в падение сборки образа;
- **tests** — `libcurl4-openssl-dev` на ubuntu-latest, затем `make test-supabase
  test-core test-auth test-backoff test-reminders test-bot test-http`,
  `bash tests/run.sh` и `make test-js` (ставит `jsdom` через `npm i --no-save`,
  ловит регрессии логики Mini App).

Локально те же проверки: `make build` и перечисленные таргеты `make`
(`make test-js` требует node и jsdom).

## Структура кода

Исходники разбиты по слоям, зависимости — только сверху вниз:

```
src/core    чистые функции (нет I/O, нет состояния)
src/domain  модель предметной области
src/infra   адаптеры внешнего мира (HTTP, Google, Supabase, Telegram, ФС)
src/app     сценарии использования
src/web     HTTP-обработчики
src/server  приём соединений и маршрутизация
src/main.c  composition root
```

Подробная карта модулей и принципы — в **`docs/ARCHITECTURE.md`**.

## Документация

| Документ | О чём |
|----------|-------|
| `docs/ARCHITECTURE.md` | слои, модули, принципы (чистое ядро, явные зависимости) |
| `docs/TIME_TRACKING_SETUP.md` | настройка учёта времени: Service Account, переменные, API |
| `docs/SUPABASE_PLAN.md` | переход на «БД первично», этапы, ускорения, замеры |
| `docs/DEPLOY_CABINET.md` | эндпоинт «кто в кабинете» и его фронтенд |
| `supabase/schema.sql` | DDL таблиц Supabase |

## Деплой

Docker на Render: `Dockerfile` собирает `server_app` из `src/` и кладёт
статику Mini App из `web/`. Перед деплоем убедитесь, что CI зелёный:
сборка образа на Render повторит `docker-build` из workflow.
Проверка задеплоенного коммита — `GET /version`.

Бинарник в образе собирается с `-s` (символы удалены) — образ меньше, но
стек-трейсы падений на Render будут без имён функций и номеров строк.
Локальный `make build` собирает без `-s`: для разбора падения воспроизведите
его локально или соберите образ, убрав `-s` из `RUN gcc ...` в `Dockerfile`.
