/* Тесты маршрутизации сообщений бота (app/bot_service.c) и HTTP-роутера
 * (server/router.c: подпись /webhook, токен /diag*).
 *
 * Telegram-клиент подменён заглушками: тест проверяет, какую клавиатуру
 * бот выбирает для текста сообщения. Ловит опечатки в ключевых словах
 * кнопок (например, «Напомн» вместо «Напомин»).
 *
 * Вторая часть проверяет гейт роутера: без верной подписи /webhook отдаёт
 * 403 и bot_process_update НЕ вызывается, /diag* закрыт токеном целиком
 * (включая /diag/tracking), а путь для diag-обработчиков чистится от query.
 *
 * Запуск: make test-bot
 */
#include "app/bot_service.h"
#include "app/config.h"
#include "app/context.h"
#include "app/tracking_service.h"
#include "server/router.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int fails = 0;

static char last_text[1024];
static char last_markup[1024];
static int  sent_count = 0;
static int  saw_help = 0;

static void ok(int cond, const char *msg) {
    if (cond) {
        printf("OK   %s\n", msg);
    } else {
        fails++;
        printf("FAIL %s\n", msg);
    }
}

/* ---------- заглушки Telegram ---------- */

/* Заглушки возвращают 200 — так же, как живой Bot API при успехе
   (сигнатуры — int, см. infra/telegram_api.h: по коду ответа
   reminders_flush решает, ставить ли sent). */
int telegram_send_text(const char *t, long long c, const char *text) {
    (void)t; (void)c;
    sent_count++;
    snprintf(last_text, sizeof(last_text), "%s", text ? text : "");
    last_markup[0] = '\0';
    if (text && strstr(text, "бот-график")) saw_help = 1;
    return 200;
}

int telegram_send_text_markup(const char *t, long long c, const char *text,
                              const char *markup) {
    (void)t; (void)c;
    sent_count++;
    snprintf(last_text, sizeof(last_text), "%s", text ? text : "");
    snprintf(last_markup, sizeof(last_markup), "%s", markup ? markup : "");
    if (text && strstr(text, "бот-график")) saw_help = 1;
    return 200;
}

void telegram_answer_callback(const char *t, const char *id, const char *text) {
    (void)t; (void)id; (void)text;
}

int telegram_set_menu_button(const char *t, const char *url) {
    (void)t; (void)url;
    return 200;
}

/* ---------- хелперы ---------- */

static void feed(BotService *bot, const char *text) {
    char upd[1024];
    snprintf(upd, sizeof(upd),
             "{\"update_id\":1,\"message\":{\"message_id\":1,\"date\":1,"
             "\"chat\":{\"id\":1,\"type\":\"private\"},\"text\":\"%s\"}}",
             text);
    sent_count = 0;
    saw_help = 0;
    last_text[0] = '\0';
    last_markup[0] = '\0';
    bot_process_update(bot, upd);
}

static int is_remind_menu(void) {
    return strstr(last_markup, "rm:daily_on") != NULL;
}

static int is_help(void) {
    return saw_help;
}

/* ---------- HTTP-роутер: подпись /webhook и токен /diag* ---------- */

/* Прогоняет запрос через router_dispatch в пару сокетов и складывает ответ
 * в out. Возвращает результат router_dispatch или -1, если сокет не создался. */
static int dispatch(AppContext *app, const char *method, const char *path,
                    const char *body, const char *raw, char *out, size_t cap) {
    out[0] = '\0';
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return -1;
    int handled = router_dispatch(app, sv[0], method, path, body, raw);
    close(sv[0]);                      /* EOF для читающего конца */
    ssize_t n = read(sv[1], out, cap - 1);
    out[n > 0 ? (size_t)n : 0] = '\0';
    close(sv[1]);
    return handled;
}

static int has(const char *s, const char *sub) {
    return strstr(s, sub) != NULL;
}

int main(void) {
    AppConfig cfg;
    config_load(&cfg);

    TrackingService ts;
    memset(&ts, 0, sizeof(ts));
    ts.cfg = &cfg;
    ts.tz_offset = 3 * 3600;

    BotService bot;
    bot_service_init(&bot, &cfg, &ts);

    /* Кнопка reply-клавиатуры приходит именно так — с заглавной «Н». */
    feed(&bot, "Напомнить");
    ok(is_remind_menu(), "«Напомнить» открывает меню напоминаний");
    ok(!is_help(), "«Напомнить» не падает в справку");
    ok(strstr(last_markup, "rm:cfg") != NULL, "в меню есть кнопка «Настройки»");
    ok(strstr(last_markup, "rm:off") != NULL, "в меню есть кнопка отмены");

    feed(&bot, "напомнить");
    ok(is_remind_menu(), "«напомнить» строчными тоже открывает меню");

    feed(&bot, "/remind");
    ok(is_remind_menu(), "/remind открывает меню");

    /* Обычный текст — справка и клавиатура учёта времени. */
    feed(&bot, "привет");
    ok(is_help(), "неизвестный текст — справка");
    ok(strstr(last_markup, "\"keyboard\"") != NULL,
       "справка идёт вместе с reply-клавиатурой");

    /* ---------- роутер: /webhook и /diag* ---------- */
    AppContext app;
    memset(&app, 0, sizeof(app));
    app.cfg = cfg;
    app.tracking = ts;
    app.bot = bot;

    const char *upd =
        "{\"update_id\":1,\"message\":{\"message_id\":1,\"date\":1,"
        "\"chat\":{\"id\":1,\"type\":\"private\"},\"text\":\"привет\"}}";
    const char *wh_ok =
        "POST /webhook HTTP/1.1\r\nHost: x\r\n"
        "X-Telegram-Bot-Api-Secret-Token: s3cr3t\r\n\r\n";
    const char *wh_bad =
        "POST /webhook HTTP/1.1\r\nHost: x\r\n"
        "X-Telegram-Bot-Api-Secret-Token: чужой\r\n\r\n";
    const char *wh_none = "POST /webhook HTTP/1.1\r\nHost: x\r\n\r\n";
    char resp[8192];

    setenv("WEBHOOK_SECRET", "s3cr3t", 1);
    setenv("DIAG_TOKEN", "dtok", 1);

    sent_count = 0;
    last_text[0] = '\0';
    ok(dispatch(&app, "POST", "/webhook", upd, wh_none, resp, sizeof(resp)) == 1
       && has(resp, "403 Forbidden"),
       "/webhook без заголовка подписи — 403");
    ok(sent_count == 0 && last_text[0] == '\0',
       "/webhook без подписи: bot_process_update не вызван");

    (void)dispatch(&app, "POST", "/webhook", upd, wh_bad, resp, sizeof(resp));
    ok(has(resp, "403 Forbidden") && sent_count == 0,
       "/webhook с чужой подписью — 403 и бот не тронут");

    sent_count = 0;
    last_text[0] = '\0';
    ok(dispatch(&app, "POST", "/webhook", upd, wh_ok, resp, sizeof(resp)) == 1
       && has(resp, "200 OK"),
       "/webhook с верной подписью — 200");
    ok(sent_count > 0 && last_text[0] != '\0',
       "/webhook с верной подписью: апдейт дошёл до бота");

    ok(dispatch(&app, "GET", "/diag/x", NULL,
                "GET /diag/x HTTP/1.1\r\nHost: x\r\n\r\n", resp, sizeof(resp)) == 1
       && has(resp, "403 Forbidden"),
       "/diag без токена — 403");
    ok(dispatch(&app, "GET", "/diag/x?token=nope", NULL,
                "GET /diag/x?token=nope HTTP/1.1\r\nHost: x\r\n\r\n",
                resp, sizeof(resp)) == 1
       && has(resp, "403 Forbidden"),
       "/diag с неверным токеном — 403");
    ok(dispatch(&app, "GET", "/diag/tracking?write=1", NULL,
                "GET /diag/tracking?write=1 HTTP/1.1\r\nHost: x\r\n\r\n",
                resp, sizeof(resp)) == 1
       && has(resp, "403 Forbidden"),
       "/diag/tracking (write=1) без токена — 403");

    /* Верный токен в query: путь чистится от query, иначе diag_handle
       получил бы «/diag/cabinet?token=…» и ответил 404. */
    ok(dispatch(&app, "GET", "/diag/cabinet?token=dtok", NULL,
                "GET /diag/cabinet?token=dtok HTTP/1.1\r\nHost: x\r\n\r\n",
                resp, sizeof(resp)) == 1
       && !has(resp, "403 Forbidden") && !has(resp, "404 Not Found"),
       "/diag/cabinet?token=dtok — доступ есть, query отрезан");

    /* Обратная совместимость: без DIAG_TOKEN /diag* публичен, как раньше. */
    unsetenv("DIAG_TOKEN");
    ok(dispatch(&app, "GET", "/diag/x", NULL,
                "GET /diag/x HTTP/1.1\r\nHost: x\r\n\r\n", resp, sizeof(resp)) == 1
       && has(resp, "404 Not Found"),
       "без DIAG_TOKEN /diag* открыт (404 от diag_handle, не 403)");
    unsetenv("WEBHOOK_SECRET");

    if (fails) printf("\nFAILURES: %d\n", fails);
    else printf("\nALL TESTS PASSED\n");
    return fails ? 1 : 0;
}
