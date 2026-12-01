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
#include "app/month_cache.h"
#include "app/config.h"
#include "app/context.h"
#include "app/tracking_service.h"
#include "domain/schedule.h"
#include "server/router.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int fails = 0;

static char last_text[1024];
static char last_markup[1024];
static char last_html[4096];
static int  sent_count = 0;
static int  edit_count = 0;
static long long last_edit_id = 0;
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

int telegram_send_html_markup(const char *t, long long c, const char *html,
                              const char *markup) {
    (void)t; (void)c;
    sent_count++;
    snprintf(last_html, sizeof(last_html), "%s", html ? html : "");
    snprintf(last_markup, sizeof(last_markup), "%s", markup ? markup : "");
    return 200;
}

int telegram_edit_html_markup(const char *t, long long c, long long message_id,
                              const char *html, const char *markup) {
    (void)t; (void)c;
    edit_count++;
    last_edit_id = message_id;
    snprintf(last_html, sizeof(last_html), "%s", html ? html : "");
    snprintf(last_markup, sizeof(last_markup), "%s", markup ? markup : "");
    return 200;
}

void telegram_answer_callback(const char *t, const char *id, const char *text) {
    (void)t; (void)id; (void)text;
}

int telegram_set_menu_button(const char *t, const char *url) {
    (void)t; (void)url;
    return 200;
}

static int commands_set = 0;
int telegram_set_commands(const char *t) {
    (void)t;
    commands_set++;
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

/* Валидность UTF-8: «Иванова» не должна превращаться в битые байты. */
static int utf8_valid(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        int len = 1;
        if (*p >= 0xF0) len = 4;
        else if (*p >= 0xE0) len = 3;
        else if (*p >= 0xC0) len = 2;
        for (int i = 1; i < len; i++)
            if ((p[i] & 0xC0) != 0x80) return 0;
        p += len;
    }
    return 1;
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

    /* ---------- кнопка «График» и команды в меню ---------- */
    feed(&bot, "привет");
    ok(strstr(last_markup, "📊 График") != NULL,
       "в reply-клавиатуре есть кнопка «📊 График»");
    ok(strstr(last_markup, "Напомнить") != NULL &&
       strstr(last_markup, "Пришла") != NULL && strstr(last_markup, "Ушла") != NULL,
       "остальные кнопки клавиатуры на месте");

    commands_set = 0;
    bot_set_commands(&bot);
    ok(commands_set == 1, "bot_set_commands регистрирует меню «/»");

    /* ---------- график смен прямо в чате ---------- */
    /* Кэш месяцев подменяем своим файлом: иначе тест затёр бы кэш живого
       сервера на этой же машине. */
    setenv("MONTHS_PATH", "/tmp/test_bot_months.dat", 1);
    unlink("/tmp/test_bot_months.dat");
    /* Индекс кабинетов тоже изолируем: свой файл, иначе «с кем работаем»
       зависело бы от /tmp/cabinet_index.txt этой машины.
       Формат строки: месяц \t день \t кабинет \t имя \t смена. */
    setenv("CABINET_INDEX_PATH", "/tmp/test_bot_index.txt", 1);
    {
        FILE *f = fopen("/tmp/test_bot_index.txt", "w");
        ok(f != NULL, "тестовый индекс кабинетов создан");
        if (f) {
            fprintf(f, "Октябрь 2026\t1\t12\tИванова Анна Петровна\t8:00-14:00\n");
            fprintf(f, "Октябрь 2026\t3\t8\tСидоров Пётр Иванович\t8:00-14:00\n");
            fclose(f);
        }
    }

    {
        enum { DAYS = 31, COLS = DAYS + 3 };
        MonthSchedule m;
        memset(&m, 0, sizeof(m));
        snprintf(m.title, sizeof(m.title), "Октябрь 2026");
        m.shift1 = calloc(COLS, sizeof(char *));
        m.shift2 = calloc(COLS, sizeof(char *));
        m.shift1_len = COLS;
        m.shift2_len = COLS;
        m.shift1[0] = strdup("Сотрудник");
        m.shift1[1] = strdup("8:00-14:00");
        m.shift2[0] = strdup("");
        m.shift2[1] = strdup("14:00-20:00");
        m.shift1[1 + 1] = strdup("12");     /* 1-е число: кабинет 12 */
        m.shift1[3 + 1] = strdup("8");      /* 3-е число: кабинет 8 */
        m.shift2[2 + 1] = strdup("8");      /* 2-е число: вечерняя 8 */
        m.shift1[COLS - 1] = strdup("2");   /* счётчик «Всего смен» */
        m.shift2[COLS - 1] = strdup("");
        for (int i = 0; i < COLS; i++) {
            if (!m.shift1[i]) m.shift1[i] = strdup("");
            if (!m.shift2[i]) m.shift2[i] = strdup("");
        }
        ok(month_cache_save(&m, 1) == 0, "кэш месяцев для теста записан");

        cfg.miniapp_url = "https://example.com/app";

        feed(&bot, "/график");
        ok(has(last_html, "<pre>") && has(last_html, "</pre>"),
           "/график отвечает моноширинной сеткой");
        ok(has(last_html, "Октябрь 2026") && has(last_html, "неделя 1 из 5"),
           "в сетке месяц и номер недели");
        ok(has(last_html, "| День") && has(last_html, "| Каб") &&
           has(last_html, "| С кем"), "таблица с рамкой: День / Каб / С кем");
        ok(has(last_html, "1:12"), "кабинет и номер смены в ячейке");
        ok(has(last_html, "Иванова А."), "напарник сокращён до фамилии и инициала");
        ok(has(last_html, "Сидоров П."), "напарник дня 3 — из индекса, с инициалом");
        ok(utf8_valid(last_html), "в таблице нет битого UTF-8 (инициалы — целым глифом)");
        ok(has(last_markup, "gr:10.2026:0"),
           "кнопки навигации кодируют месяц и неделю");
        ok(has(last_markup, "trk_in") && has(last_markup, "trk_out"),
           "в графике есть кнопки отметок");
        ok(has(last_markup, "https://example.com/app"),
           "в графике есть кнопка Mini App");

        /* Кнопка клавиатуры приходит обычным текстом «📊 График». */
        last_html[0] = '\0';
        feed(&bot, "📊 График");
        ok(has(last_html, "<pre>") && has(last_html, "| День"),
           "кнопка «📊 График» открывает таблицу, как /график");

        /* Нажатие «▶»: правим то же сообщение, а не шлём новое. */
        edit_count = 0;
        last_edit_id = 0;
        last_html[0] = '\0';
        last_markup[0] = '\0';
        const char *cb =
            "{\"update_id\":2,\"callback_query\":{\"id\":\"cq1\","
            "\"data\":\"gr:10.2026:1\","
            "\"message\":{\"message_id\":42,\"chat\":{\"id\":1,"
            "\"type\":\"private\"}}}}";
        bot_process_update(&bot, cb);
        ok(edit_count == 1 && last_edit_id == 42,
           "навигация по неделям редактирует сообщение");
        ok(has(last_html, "неделя 2 из 5"), "показана следующая неделя");
        ok(has(last_markup, "gr:10.2026:2"), "кнопки пересчитаны на новую неделю");

        /* Неизвестный месяц в callback_data — не падаем и показываем что-то. */
        edit_count = 0;
        last_html[0] = '\0';
        const char *cb2 =
            "{\"update_id\":3,\"callback_query\":{\"id\":\"cq2\","
            "\"data\":\"gr:01.1999:0\","
            "\"message\":{\"message_id\":42,\"chat\":{\"id\":1}}}}";
        bot_process_update(&bot, cb2);
        ok(edit_count == 1 && has(last_html, "<pre>"),
           "несуществующий месяц — показываем доступный, без падения");

        month_schedule_free(&m);
    }
    unlink("/tmp/test_bot_months.dat");
    unlink("/tmp/test_bot_index.txt");
    unsetenv("MONTHS_PATH");
    unsetenv("CABINET_INDEX_PATH");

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
