# Инструкция: «Кто в кабинете с Бинкевич в этот день» (Вариант А)

## Что сделано

1. Эндпоинт `GET /api/cabinet?month=...&cabinet=...&day=...`
   (`src/app/month_api.c` — сценарий, `src/web/api_schedule.c` — HTTP-обработчик):
   возвращает JSON со списком коллег (кроме сотрудника из `SEARCH_NAME`),
   которые в указанный день работают в указанном кабинете.
2. Фронтенд — в модульных скриптах Mini App: `web/js/calendar.js` рисует
   кликабельные ячейки кабинетов и открывает диалог коллег, `web/js/api.js`
   дергает `/api/cabinet` (передаёт ещё и смену — фильтр по пересечению).

Изменения уже влиты в ветку `main` и запушены на GitHub.

Данные для ответа берутся без запроса к Google на каждый тап: `/api/cabinet`
читает файловый индекс кабинетов (`mcol`, до 5 минут) или таблицу `schedule`
в Supabase, а сами листы Google обходятся фоновым циклом **раз в час**
(`GOOGLE_SYNC_TTL = 3600` в `src/app/config.h`) и только в рабочее окно
07:00–21:00.

Изменения перед попаданием в `main` проверяет CI
(`.github/workflows/ci.yml`): сборка Docker-образа (`gcc:14` с `-Werror`) и
юнит-тесты — см. раздел «CI» ниже.

---

## Шаг 1. Убедиться, что сервер на Render обновлён

Эндпоинт `/api/cabinet` живёт в этом репозитории. Чтобы он заработал на проде,
проверьте, что на Render задеплоен актуальный коммит:

1. Откройте `https://sheets-server-c.onrender.com/version` — в ответе
   `"commit"` должен совпадать с последним коммитом ветки `main` на GitHub.
2. Если не совпадает — на Render выполните редеплой сервиса `sheets-server-c`
   (Render автоматически соберёт Docker-образ и перезапустит контейнер).
3. Проверьте эндпоинт в браузере:
   ```
   https://sheets-server-c.onrender.com/api/cabinet?month=Октябрь%202026&cabinet=К2.1&day=5
   ```
   Ожидаемый ответ:
   ```json
   {"cabinet":"К2.1","month":"Октябрь 2026","day":5,"shift":"","colleagues":[{"name":"...","shift":"..."}]}
   ```

---

## Шаг 2. Фронтенд

Функциональность уже встроена в Mini App (`web/js/`) — отдельный скрипт
(oneline-патч поверх монолитного кода) не нужен и удалён.

- `web/js/calendar.js` — кликабельные ячейки кабинетов + диалог коллег;
- `web/js/api.js` → `A.api.colleagues(month, day, cabinet, shift)` — запрос
  на `/api/cabinet`.

Если хотите показать коллег где-то ещё — вызывайте тот же эндпоинт
`GET /api/cabinet?month=...&cabinet=...&day=...&shift=...` (для кириллицы —
через `encodeURIComponent`).

---

## Шаг 3. Проверка

1. Откройте Telegram Web App.
2. Выберите месяц (например, Октябрь 2026).
3. Нажмите на любую ячейку с кабинетом в строке нужного дня (например, `К2.1`).
4. Должно появиться окно со списком людей, которые в этот же день работают
   в этом же кабинете (с учётом пересечения смен).

---

## Примечания

- Сервер исключает своего сотрудника из списка коллег (`SEARCH_NAME`).
- Пустая ячейка кабинета не кликабельна.
- Пустой список `colleagues` — «никто другой не работает в этом кабинете в этот день».
- Для кириллицы в названиях месяцев и имен кабинетов используется URL-кодирование
  (`encodeURIComponent` на клиенте, `url_query_param`/`url_decode_into` из
  `src/core/url_codec.c` на сервере).

---

## Файлы в этом репозитории

| Файл | Назначение |
|------|------------|
| `src/app/month_api.c` | Сценарий `/api/cabinet` (сборка ответа: БД → файловый индекс) |
| `src/web/api_schedule.c` | HTTP-обработчик `/api/cabinet` (пишет ответ в сокет) |
| `src/app/schedule_service.c` | Коллеги из БД и из индексного файла |
| `src/domain/schedule.c` | Список коллег и его печать в JSON (чистые функции) |
| `src/server/router.c` | Маршрутизация: `/api/cabinet` -> `web/api_schedule.c` |
| `src/server/http_request.c` | Разбор запроса: таймаут сокета, `Content-Length`, тело |
| `src/server/auth.c` | Проверка секретов: подпись `/webhook`, `DIAG_TOKEN` для `/diag*` |
| `web/js/calendar.js`, `web/js/api.js` | Фронтенд Mini App (тап по кабинету -> диалог коллег) |
| `docs/DEPLOY_CABINET.md` | Эта инструкция |

> `src/server/auth.c` в сборке: при заданных `DIAG_TOKEN`/`WEBHOOK_SECRET`
> `/diag*` и `/webhook` проверяют токен и подпись; если переменные не заданы,
> поведение прежнее (`/diag*` открыт) — подробности в `docs/SECURITY.md`.

Полная карта модулей — в `ARCHITECTURE.md`.

---

## CI

`.github/workflows/ci.yml` работает на каждый push и pull request:

| Job | Что проверяет |
|-----|---------------|
| `docker-build` | `docker build .` — та же сборка `gcc:14` с `-O2 -Wall -Wextra -Werror`, что и на Render: предупреждение gcc = упавшая сборка |
| `tests` | `make test-supabase test-core test-auth test-backoff test-reminders test-bot test-http`, `bash tests/run.sh` и `make test-js` на ubuntu-latest |

Перед редеплоем на Render проверьте, что оба job-а зелёные — иначе сборка
образа упадёт уже на стороне Render, а старый контейнер останется жить.
