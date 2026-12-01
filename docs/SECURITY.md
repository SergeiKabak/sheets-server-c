# Безопасность HTTP-слоя

Сервер форкает процесс на соединение (`src/server/http_server.c`), запрос
читается в `src/server/http_request.c`, проверка секретов — в
`src/server/auth.c` (чистые функции, покрыты `make test-auth`).

## Переменные окружения

| Переменная | Что закрывает | Если не задана |
|---|---|---|
| `WEBHOOK_SECRET` | `POST /webhook` — сверяется с заголовком `X-Telegram-Bot-Api-Secret-Token` | поведение прежнее, в stderr одно предупреждение `[security] WEBHOOK_SECRET не задан — подпись не проверяется` |
| `DIAG_TOKEN` | все `/diag*` (включая `/diag/tracking*`) — `?token=…` или заголовок `X-Diag-Token` | поведение прежнее, `/diag*` публичен |

Без этих переменных ничего не меняется — обратная совместимость сохранена.

## Как включить подпись webhook

1. Сгенерировать секрет: 1–256 символов `A-Z a-z 0-9 _ -`:

   ```bash
   openssl rand -hex 24
   ```

2. Прописать его в окружение Render (Environment → `WEBHOOK_SECRET`) и
   локально в `.env` (файл в git не попадает).
3. Перерегистрировать webhook — `set_webhook.sh` сам передаст `secret_token`,
   если `WEBHOOK_SECRET` задан:

   ```bash
   WEBHOOK_SECRET=<секрет> ./set_webhook.sh https://<приложение>.onrender.com
   ```

4. Проверить: `curl -i -X POST https://<приложение>.onrender.com/webhook -d '{}'`
   должен вернуть `403 Forbidden`; Telegram при этом продолжает работать
   (он присылает заголовок).

Порядок важен: сначала выставить `WEBHOOK_SECRET` на сервере и только потом
перерегистрировать webhook. Если сделать наоборот (Telegram уже присылает
подпись, а сервер её не знает) — все апдейты получат 403.

## Как включить токен диагностики

```bash
DIAG_TOKEN="$(openssl rand -hex 16)"
```

Прописать на Render и обращаться так:

```bash
curl "https://<приложение>.onrender.com/diag/supabase?token=$DIAG_TOKEN"
curl -H "X-Diag-Token: $DIAG_TOKEN" https://<приложение>.onrender.com/diag
```

В `set_webhook.sh` токен не нужен: он относится только к входящим запросам.

## Тело больше буфера — 413

Лимит запроса — `BUFFER_SIZE` (512 КБ, `src/server/http_server.h`). Если
`Content-Length` больше, чем влезает в буфер, `http_request_read` возвращает
`HTTP_REQ_TOO_LARGE` (-2), сервер отвечает `413 Payload Too Large` и пишет в
stderr заявленный размер и лимит. Раньше тело обрезалось молча.

## Access-log

После обработки запроса в stderr уходит одна строка:

```
[http] POST /webhook 12ms
```

Только метод, путь без query (в query бывают токены) и время от чтения
запроса до отправки ответа.

## Что осталось

**Проверка Telegram `initData` для `/api/*` — следующий шаг, здесь не
реализована.** Сейчас `/api/*` (график, кабинет, учёт времени) не
аутентифицирует клиента: любой, кто знает URL, может читать и менять данные,
в том числе `POST /api/tracking/*`. Мини-приложение получает от Telegram
подписанную строку `initData` (в `Telegram.WebApp.initData`), и её нужно
проверять на сервере:

1. Мини-апп передаёт `initData` в заголовке (например
   `X-Telegram-Init-Data`) при каждом запросе к `/api/*`.
2. Сервер считает `HMAC-SHA256(key = HMAC-SHA256("WebAppData", BOT_TOKEN),
   data = data_check_string)`, где `data_check_string` — все пары
   `key=value` из `initData` кроме `hash`, отсортированные по ключу и
   склеенные через `\n`.
3. Сравнить с `hash` из `initData` за постоянное время (как в
   `auth_header_is`); проверить `auth_date` (не старше, скажем, суток),
   иначе перехваченный `initData` можно использовать вечно.
4. Взять `chat_id`/`user.id` из проверенного `initData` и использовать его
   вместо доверия query-параметрам.

Что для этого понадобится: SHA-256/HMAC (либо своя реализация в `src/core`,
либо `-lssl`/`libcrypto`) и разбор query-кодированной строки `initData`
(`url_query_param` уже есть). Эндпоинты `/api/*` при этом должны отвечать
`401 Unauthorized`, если `initData` нет или она не сходится.

Дополнительно стоит закрыть: `X-Forwarded-For`-лимит на `/webhook`
(сейчас защита — только подпись) и вынос access-log в stdout с уровнем
логирования.
