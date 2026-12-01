# --- ЭТАП 1: Сборка (Компиляция) ---
FROM gcc:14 AS builder

WORKDIR /build

COPY . .

# Заголовки libcurl для линковки. Явно, а не «повезёт с базовым образом»:
# в gcc:14 libcurl приходит транзитивно из buildpack-deps, и если это
# изменится, CI упадёт с «cannot find -l:libcurl.so.4» вместо сборки.
RUN apt-get update && apt-get install -y --no-install-recommends \
        libcurl4-openssl-dev && \
    rm -rf /var/lib/apt/lists/*

# Исходники разбиты по слоям в src/ (core -> domain -> infra -> app -> web/server)
# -s (strip) — отладочные символы в рантайме не нужны, бинарник меньше;
#   цена: стек-трейсы падений в образе будут без имён функций.
#   Локальный `make build` собирает без -s — им и разбирать падения.
# -O2 -Wall -Wextra -Werror — как на хосте, чтобы предупреждения gcc 14
# не всплывали только на Render.
RUN gcc -O2 -Wall -Wextra -Werror -Isrc -s -o server_app $(find src -name '*.c') -l:libcurl.so.4

# --- ЭТАП 2: Финальный запуск ---
FROM debian:bookworm-slim

# Рантайм-зависимости:
#   libcurl4          — HTTPS-клиент, с которым собран server_app
#   ca-certificates   — проверка TLS-сертификатов Google/Telegram/Supabase
#   openssl           — CLI: им подписывается JWT Service Account
#                       (src/infra/google_auth.c). Пакет `curl` (CLI) не нужен:
#                       вызовы curl через popen из кода удалены.
RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates openssl libcurl4 && \
    rm -rf /var/lib/apt/lists/*

WORKDIR /app

COPY --from=builder /build/server_app .

# Статика Mini App (HTML/CSS/JS) — отдаётся бинарником из web/
COPY --from=builder /build/web ./web

# Переменные окружения (секреты) задаются на Render:
#   BOT_TOKEN, SPREADSHEET_ID, GOOGLE_API_KEY, FROM_COL, TO_COL, SEARCH_NAME,
#   MINIAPP_URL, PORT
# Для учёта рабочего времени дополнительно:
#   TRACKING_SHEET_ID — ID таблицы "Time tracking"
#   GOOGLE_SERVICE_ACCOUNT_JSON — JSON-ключ Service Account (для записи в таблицу)
#   HOURLY_RATE — ставка по умолчанию (ставка месяца — в таблице month_rates)
# Для Supabase: SUPABASE_URL, SUPABASE_SECRET_KEY (фоллбэк — SUPABASE_SERVICE_ROLE_KEY).
# Безопасность (см. docs/SECURITY.md): WEBHOOK_SECRET — секрет Telegram webhook
#   (заголовок с подписью), DIAG_TOKEN — токен доступа к /diag*.
#   Проверка (src/server/auth.c) в сборке: при заданных переменных подпись
#   и токен проверяются, без них поведение прежнее (/diag* открыт).

EXPOSE 8080

CMD ["./server_app"]
