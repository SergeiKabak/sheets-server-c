#!/bin/bash
# Установка webhook для Telegram-бота.
#
# Использование:
#   ./set_webhook.sh https://ИМЯ-ПРИЛОЖЕНИЯ.onrender.com
#
# Токен берётся из переменной окружения BOT_TOKEN, либо из строки BOT_TOKEN= в .env
# Секрет подписи — из WEBHOOK_SECRET (или одноимённой строки в .env).
# Если секрет задан, он уходит в setWebhook как secret_token: Telegram начнёт
# присылать заголовок X-Telegram-Bot-Api-Secret-Token, и сервер (при том же
# WEBHOOK_SECRET в окружении Render) будет отбрасывать чужие POST /webhook.
set -e

URL="${1:?Использование: $0 https://sheets-server-c.onrender.com}"

TOKEN="${BOT_TOKEN:-$(grep -E '^BOT_TOKEN=' .env 2>/dev/null | head -1 | cut -d= -f2-)}"
if [ -z "$TOKEN" ]; then
    echo "Ошибка: BOT_TOKEN не найден. Задайте переменную окружения BOT_TOKEN или строку BOT_TOKEN= в .env"
    exit 1
fi

SECRET="${WEBHOOK_SECRET:-$(grep -E '^WEBHOOK_SECRET=' .env 2>/dev/null | head -1 | cut -d= -f2-)}"

echo "Устанавливаю webhook: ${URL}/webhook"
if [ -n "$SECRET" ]; then
    # secret_token: 1–256 символов A-Z, a-z, 0-9, '_' и '-'
    resp=$(curl -sS -X POST "https://api.telegram.org/bot${TOKEN}/setWebhook" \
              --data-urlencode "url=${URL}/webhook" \
              --data-urlencode "secret_token=${SECRET}")
    echo ">> secret_token передан: подпись /webhook включена"
else
    resp=$(curl -sS -X POST "https://api.telegram.org/bot${TOKEN}/setWebhook" \
              --data-urlencode "url=${URL}/webhook")
    echo ">> WEBHOOK_SECRET не задан: Telegram подпись не присылает, /webhook открыт"
fi
echo "$resp"
echo "$resp" | grep -q '"ok":true' && echo ">> Webhook успешно установлен."
