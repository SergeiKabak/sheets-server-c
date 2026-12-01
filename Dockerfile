# --- ЭТАП 1: Сборка (Компиляция) ---
FROM gcc:14 AS builder

WORKDIR /build

COPY . .

# Исходники разбиты по слоям в src/ (core -> domain -> infra -> app -> web/server)
# -s (strip) — отладочные символы в рантайме не нужны, бинарник меньше;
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
# Для Supabase: SUPABASE_URL, SUPABASE_SECRET_KEY.
# Безопасность (см. docs/SECURITY.md):
#   WEBHOOK_SECRET — секрет Telegram webhook (заголовок с подписью),
#   DIAG_TOKEN — токен доступа к /diag*.

EXPOSE 8080

CMD ["./server_app"]
