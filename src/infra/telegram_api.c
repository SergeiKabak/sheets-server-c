#include "infra/telegram_api.h"

#include "core/json_text.h"
#include "core/url_codec.h"
#include "infra/http_client.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Одна повторная попытка через 2 секунды. Bot API отдаёт 5xx/таймаут при
 * перегрузке или проблемах сети; второй запрос обычно проходит, а вешать
 * цепочку напоминаний на один сбой нельзя. */
#ifndef TELEGRAM_RETRY_DELAY_S
#define TELEGRAM_RETRY_DELAY_S 2
#endif

/* Временный ли это сбой: сеть/таймаут (0), 429 (rate limit) и 5xx. Только их
 * и повторяем. Остальные 4xx — постоянные: 403 «bot was blocked by the user»,
 * 400 «chat not found», 401 на отозванный токен дадут тот же ответ и на второй
 * попытке, а напоминание из-за них осталось бы в очереди навсегда. */
static int tg_retryable(int st) {
    return st == 0 || st == 429 || st >= 500;
}

/* POST формы в Bot API с одной повторной попыткой. Возвращает HTTP-код
 * последней попытки (0 — сетевая ошибка/не настроен токен). */
static int tg_post_form(const char *url, const char *post) {
    int st = http_post_form(url, post);
    if (st >= 200 && st <= 299) return st;
    if (!tg_retryable(st)) {
        fprintf(stderr, "[telegram] POST -> HTTP %d (постоянная ошибка, "
                        "повтор не поможет)\n", st);
        return st;
    }

    fprintf(stderr, "[telegram] POST -> HTTP %d, повтор через %d c\n",
            st, TELEGRAM_RETRY_DELAY_S);
    if (TELEGRAM_RETRY_DELAY_S > 0) sleep(TELEGRAM_RETRY_DELAY_S);

    st = http_post_form(url, post);
    if (st < 200 || st > 299)
        fprintf(stderr, "[telegram] POST -> HTTP %d (повтор не удался)\n", st);
    return st;
}

int telegram_send_text(const char *bot_token, long long chat_id, const char *text) {
    if (!bot_token || !*bot_token) return 0;
    char url[512];
    char *enc_text = url_encode(text ? text : "");
    char post[4096];
    snprintf(url, sizeof(url), "https://api.telegram.org/bot%s/sendMessage", bot_token);
    snprintf(post, sizeof(post), "chat_id=%lld&text=%s", chat_id,
             enc_text ? enc_text : "");
    free(enc_text);
    return tg_post_form(url, post);
}

int telegram_send_text_markup(const char *bot_token, long long chat_id,
                               const char *text, const char *markup_json) {
    if (!bot_token || !*bot_token) return 0;
    char url[512];
    char *enc_text = url_encode(text ? text : "");
    char *enc_markup = url_encode(markup_json ? markup_json : "");
    char post[8192];
    snprintf(url, sizeof(url), "https://api.telegram.org/bot%s/sendMessage", bot_token);
    snprintf(post, sizeof(post), "chat_id=%lld&text=%s&reply_markup=%s",
             chat_id, enc_text ? enc_text : "", enc_markup ? enc_markup : "");
    free(enc_text);
    free(enc_markup);
    return tg_post_form(url, post);
}

/* Общая отправка текста с parse_mode=HTML (sendMessage / editMessageText).
 * Буфер формы — динамический: urlencode кириллицы раздувает текст втрое,
 * а фиксированных 8 КБ на график месяца может не хватить. */
static int tg_send_html(const char *bot_token, long long chat_id,
                        long long message_id, const char *html,
                        const char *markup_json) {
    if (!bot_token || !*bot_token || !html) return 0;
    char url[512];
    snprintf(url, sizeof(url), "https://api.telegram.org/bot%s/%s", bot_token,
             message_id > 0 ? "editMessageText" : "sendMessage");

    char *enc_text = url_encode(html);
    if (!enc_text) return 0;
    char *enc_markup = (markup_json && *markup_json) ? url_encode(markup_json) : NULL;

    size_t cap = strlen(enc_text) + (enc_markup ? strlen(enc_markup) : 0) + 256;
    char *post = malloc(cap);
    if (!post) {
        free(enc_text);
        free(enc_markup);
        return 0;
    }
    int n = (message_id > 0)
        ? snprintf(post, cap, "chat_id=%lld&message_id=%lld&parse_mode=HTML&text=%s",
                   chat_id, message_id, enc_text)
        : snprintf(post, cap, "chat_id=%lld&parse_mode=HTML&text=%s",
                   chat_id, enc_text);
    if (n > 0 && (size_t)n < cap && enc_markup) {
        snprintf(post + n, cap - (size_t)n, "&reply_markup=%s", enc_markup);
    }
    free(enc_text);
    free(enc_markup);

    int st = tg_post_form(url, post);
    free(post);
    return st;
}

int telegram_send_html_markup(const char *bot_token, long long chat_id,
                              const char *html, const char *markup_json) {
    return tg_send_html(bot_token, chat_id, 0, html, markup_json);
}

int telegram_edit_html_markup(const char *bot_token, long long chat_id,
                              long long message_id, const char *html,
                              const char *markup_json) {
    if (message_id <= 0) return 0;
    return tg_send_html(bot_token, chat_id, message_id, html, markup_json);
}

void telegram_answer_callback(const char *bot_token, const char *cq_id,
                               const char *text) {
    if (!bot_token || !*bot_token) return;
    if (!cq_id || !*cq_id) return;
    char url[512];
    char *enc_cq = url_encode(cq_id);
    char *enc_text = text ? url_encode(text) : NULL;
    char post[2048];
    snprintf(url, sizeof(url),
             "https://api.telegram.org/bot%s/answerCallbackQuery", bot_token);
    if (enc_text) {
        snprintf(post, sizeof(post), "callback_query_id=%s&text=%s",
                 enc_cq ? enc_cq : "", enc_text);
        free(enc_text);
    } else {
        snprintf(post, sizeof(post), "callback_query_id=%s", enc_cq ? enc_cq : "");
    }
    free(enc_cq);
    http_post_form(url, post);
}

int telegram_set_commands(const char *bot_token) {
    if (!bot_token || !*bot_token) return -1;
    /* Команды Telegram — только [a-z0-9_]; описания можно по-русски.
     * Нажатие на команду просто отправляет текст «/graph» — маршрутизация
     * уже понимает /graph, /график и кнопку «График». */
    const char *json =
        "{\"commands\":["
        "{\"command\":\"graph\",\"description\":\"График смен: дни, кабинеты, с кем работаем\"},"
        "{\"command\":\"track\",\"description\":\"Отметить приход/уход\"},"
        "{\"command\":\"remind\",\"description\":\"Напоминания о смене\"},"
        "{\"command\":\"help\",\"description\":\"Что умеет бот\"}]}";
    char url[512];
    snprintf(url, sizeof(url), "https://api.telegram.org/bot%s/setMyCommands", bot_token);
    return http_post_json(url, json);
}

int telegram_set_menu_button(const char *bot_token, const char *miniapp_url) {
    if (!bot_token || !*bot_token) return -1;
    if (!miniapp_url || !*miniapp_url) return -1;

    char *eu = json_escape(miniapp_url);
    char json[8192];
    char url[512];
    snprintf(json, sizeof(json),
        "{\"menu_button\":{\"type\":\"web_app\",\"text\":\"График\","
        "\"web_app\":{\"url\":\"%s\"}}}", eu ? eu : "");
    free(eu);
    snprintf(url, sizeof(url), "https://api.telegram.org/bot%s/setChatMenuButton",
             bot_token);
    return http_post_json(url, json);
}
