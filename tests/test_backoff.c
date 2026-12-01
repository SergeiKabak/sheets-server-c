/* Тесты надёжности фонового цикла (без сети и без БД).
 *
 * Что проверяется:
 *   1) backoff_minutes() — чистая функция задержки повтора после сбоя
 *      Google (app/backoff.c). 5, 10, 20, 40, 60 и кап 60;
 *   2) «ошибка != пусто» для напоминаний: sb_reminder_due() отдаёт -1 при
 *      сетевой/HTTP-ошибке (а не 0, как раньше), и reminders_flush() в этом
 *      случае НЕ включает пятиминутную паузу, а при пустом ответе — включает;
 *   3) напоминание не теряется при временном сбое Telegram (sent не
 *      ставится, одна повторная попытка), постоянный 4xx (403/400) —
 *      снимается (sent), чтобы не заклинить батч «самых старых», а 401
 *      («токен отклонён» — ошибка конфигурации, а не чата) — НЕ снимается;
 *   4) sb_sync_log_last() — чтение отметки суточного блока (~200 Б).
 *
 * HTTP-слой подменён заглушками прямо в этом файле (src/infra/http_client.c
 * в сборку не входит), поэтому тест ничего не отправляет в сеть.
 * Что НЕ покрыто: реальные коды ответов Google/Telegram/Supabase и их
 * ретраи на уровне сети — это проверяется только на живом деплое;
 * здесь проверяется РЕШЕНИЕ по коду ответа.
 *
 * Запуск: make test-backoff
 */
#define _GNU_SOURCE
#include "app/backoff.h"
#include "app/config.h"
#include "app/reminder_service.h"
#include "app/tracking_service.h"
#include "infra/http_client.h"
#include "infra/supabase.h"
#include "infra/telegram_api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int fails = 0;

static void ok(int cond, const char *msg) {
    if (cond) {
        printf("OK   %s\n", msg);
    } else {
        fails++;
        printf("FAIL %s\n", msg);
    }
}

/* ---------- заглушки HTTP-слоя ---------- */

static int   get_status = 200;      /* код «сервера» для GET */
static const char *get_body = "";   /* тело ответа на GET */
static int   write_status = 204;    /* код для POST/PATCH/DELETE */
static int   post_form_status = 200;/* код Bot API */
static int   fail_form_times = 0;   /* сколько первых POST в Bot API «упадут» */
static int   fail_form_status = 500;/* код, который вернёт «упавший» POST */

static int   get_calls = 0;
static int   write_calls = 0;
static int   form_calls = 0;
static char  last_get_url[1024];
static char  last_write[1024];      /* "METHOD /path" */
static char  last_write_body[512];

char *http_request_h(const char *method, const char *url, const char *ct,
                     const char *body, const char *const *extra, int *status,
                     char *hdr_out, size_t hdr_cap) {
    (void)ct; (void)extra; (void)hdr_out; (void)hdr_cap;
    if (!method || !url) { if (status) *status = 0; return NULL; }

    if (!strcmp(method, "GET")) {
        get_calls++;
        snprintf(last_get_url, sizeof(last_get_url), "%s", url);
        if (status) *status = get_status;
        if (!get_body) return NULL;                     /* сетевая ошибка */
        char *out = malloc(strlen(get_body) + 1);
        if (out) strcpy(out, get_body);
        return out;
    }

    write_calls++;
    snprintf(last_write, sizeof(last_write), "%s %s", method, url);
    snprintf(last_write_body, sizeof(last_write_body), "%s", body ? body : "");
    if (status) *status = write_status;
    return NULL;
}

int http_post_form(const char *url, const char *post) {
    (void)url; (void)post;
    form_calls++;
    if (fail_form_times > 0) { fail_form_times--; return fail_form_status; }
    return post_form_status;
}

int http_post_json(const char *url, const char *json) {
    (void)url; (void)json;
    return 200;
}

char *http_get(const char *url, int *status) {
    (void)url;
    if (status) *status = 0;
    return NULL;
}

int http_request(const char *method, const char *url, const char *ct,
                 const char *body, const char *bearer, int *status) {
    (void)method; (void)url; (void)ct; (void)body; (void)bearer;
    if (status) *status = 0;
    return 0;
}

char *http_request_full(const char *method, const char *url, const char *ct,
                        const char *body, const char *bearer, int *status) {
    (void)method; (void)url; (void)ct; (void)body; (void)bearer;
    if (status) *status = 0;
    return NULL;
}

/* ---------- 1. backoff_minutes ---------- */

static void test_backoff(void) {
    ok(backoff_minutes(1) == 5,  "backoff: 1-я неудача — 5 минут");
    ok(backoff_minutes(2) == 10, "backoff: 2-я неудача — 10 минут");
    ok(backoff_minutes(3) == 20, "backoff: 3-я неудача — 20 минут");
    ok(backoff_minutes(4) == 40, "backoff: 4-я неудача — 40 минут");
    ok(backoff_minutes(5) == 60, "backoff: 5-я неудача — 60 минут");
    ok(backoff_minutes(6) == 60, "backoff: кап 60 минут на 6-й неудаче");
    ok(backoff_minutes(1000) == 60, "backoff: кап 60 на больших попытках");
    ok(backoff_minutes(0) == 5, "backoff: attempt=0 трактуется как первая");
    ok(backoff_minutes(-7) == 5, "backoff: отрицательный attempt -> 5");

    int mono = 1, series_ok = 1;
    int expect[] = {5, 10, 20, 40, 60};
    for (int i = 2; i <= 64; i++) {
        if (backoff_minutes(i) < backoff_minutes(i - 1)) mono = 0;
        if (backoff_minutes(i) > BACKOFF_MAX_MIN) series_ok = 0;
        if (i <= 5 && backoff_minutes(i) != expect[i - 1]) series_ok = 0;
    }
    ok(mono, "backoff: задержка не убывает с ростом попыток");
    ok(series_ok, "backoff: ряд 5/10/20/40/60 и никогда больше капа");
}

/* ---------- 2. sb_reminder_due: ошибка != пусто ---------- */

static const char *DUE_ONE =
    "[{\"id\":42,\"chat_id\":-100500,\"kind\":\"once\","
    "\"remind_at\":\"2026-10-03T04:00:00Z\",\"text\":\"Пора на смену\"}]";

static void test_due_contract(void) {
    SbReminder list[4];

    get_status = 500;
    get_body = "{\"message\":\"boom\"}";
    ok(sb_reminder_due((long long)time(NULL), list, 4) == -1,
       "due: HTTP 500 -> -1 (ошибка, а не «пусто»)");

    get_status = 0;
    get_body = NULL;                     /* сетевая ошибка: тела нет */
    ok(sb_reminder_due((long long)time(NULL), list, 4) == -1,
       "due: сетевая ошибка -> -1");

    get_status = 200;
    get_body = "<html>not json</html>";
    ok(sb_reminder_due((long long)time(NULL), list, 4) == -1,
       "due: нечитаемый ответ -> -1");

    get_body = "[]";
    ok(sb_reminder_due((long long)time(NULL), list, 4) == 0,
       "due: пустой массив -> 0 (действительно нечего отправлять)");

    get_body = DUE_ONE;
    int n = sb_reminder_due((long long)time(NULL), list, 4);
    ok(n == 1, "due: одна запись -> 1");
    ok(n == 1 && list[0].id == 42 && list[0].chat_id == -100500,
       "due: id и chat_id разобраны");
    ok(n == 1 && strcmp(list[0].kind, "once") == 0 &&
       strcmp(list[0].text, "Пора на смену") == 0,
       "due: kind и text разобраны");

    ok(sb_reminder_due((long long)time(NULL), NULL, 4) == -1,
       "due: out == NULL -> -1 (неверные аргументы — не «пусто»)");
    ok(sb_reminder_due((long long)time(NULL), list, 0) == -1,
       "due: max <= 0 -> -1 (неверные аргументы — не «пусто»)");
}

/* ---------- 3. sb_sync_log_last: отметка суточного блока ---------- */

static void test_daily_marker(void) {
    get_status = 200;
    get_body = "[{\"at\":\"2026-10-03T04:00:00+00:00\"}]";
    long long at = sb_sync_log_last("daily_push");
    ok(at > 0, "marker: отметка прочитана");
    ok(strstr(last_get_url, "/sync_log?select=at") != NULL &&
       strstr(last_get_url, "kind=eq.daily_push") != NULL &&
       strstr(last_get_url, "limit=1") != NULL,
       "marker: запрос — одна строка нужного вида (select=at, limit=1)");

    get_body = "[]";
    ok(sb_sync_log_last("daily_push") == 0,
       "marker: отметки нет -> 0 (блок надо выполнить)");

    get_status = 500;
    get_body = "{\"message\":\"boom\"}";
    ok(sb_sync_log_last("daily_push") == -1,
       "marker: ошибка БД -> -1 (блок выполним, но скажем в лог)");
}

/* ---------- 4. reminders_flush: пауза и повтор ---------- */

static AppConfig cfg;
static TrackingService trk;

static void test_flush(void) {
    memset(&cfg, 0, sizeof(cfg));
    cfg.bot_token = "test-token";
    memset(&trk, 0, sizeof(trk));

    /* Пустой ответ БД — пауза 5 минут: второго GET без wake() нет. */
    get_status = 200;
    get_body = "[]";
    get_calls = 0;
    reminders_wake();
    ok(reminders_flush(&cfg, &trk) == 0, "flush: пусто -> 0 отправленных");
    ok(get_calls == 1, "flush: пусто -> один запрос к БД");
    ok(reminders_flush(&cfg, &trk) == 0, "flush: пусто -> повторно 0");
    ok(get_calls == 1, "flush: после «пусто» опрос отложен (пауза 5 мин)");

    /* Ошибка БД — паузы НЕТ: следующий тик спрашивает снова. */
    get_status = 500;
    get_body = "{\"message\":\"boom\"}";
    get_calls = 0;
    reminders_wake();
    ok(reminders_flush(&cfg, &trk) == 0, "flush: ошибка БД -> 0 отправленных");
    ok(get_calls == 1, "flush: ошибка БД -> запрос был");
    ok(reminders_flush(&cfg, &trk) == 0, "flush: ошибка БД, второй тик -> 0");
    ok(get_calls == 2, "flush: после ошибки пауза не включена — опрос повторился");

    /* Успешная отправка: одна запись, Telegram отвечает 200 -> mark_sent. */
    get_status = 200;
    get_body = DUE_ONE;
    write_calls = 0;
    form_calls = 0;
    fail_form_times = 0;
    post_form_status = 200;
    reminders_wake();
    ok(reminders_flush(&cfg, &trk) == 1, "flush: отправлено 1");
    ok(form_calls == 1, "flush: одна попытка отправки при 200");
    ok(write_calls == 1 && strstr(last_write, "PATCH ") != NULL &&
       strstr(last_write, "/reminders?id=eq.42") != NULL,
       "flush: после успеха помечено sent (PATCH id=42)");

    /* Первая попытка — 500: ровно один повтор, потом mark_sent. */
    write_calls = 0;
    form_calls = 0;
    fail_form_times = 1;             /* один «упавший» POST */
    reminders_wake();
    ok(reminders_flush(&cfg, &trk) == 1, "flush: повтор после 500 удался");
    ok(form_calls == 2, "flush: ровно одна повторная попытка (2 POST)");
    ok(write_calls == 1, "flush: sent выставлен после успешного повтора");

    /* Обе попытки — 500: напоминание НЕ помечается отправленным. */
    write_calls = 0;
    form_calls = 0;
    fail_form_times = 2;
    fail_form_status = 500;
    reminders_wake();
    ok(reminders_flush(&cfg, &trk) == 0, "flush: обе попытки 500 -> 0 отправленных");
    ok(form_calls == 2, "flush: две попытки и ни одной больше");
    ok(write_calls == 0, "flush: при сбое Telegram sent НЕ ставится (повторим позже)");
    fail_form_times = 0;

    /* 429 — временная ошибка: повтор есть, sent при двух неудачах не ставится. */
    write_calls = 0;
    form_calls = 0;
    fail_form_times = 2;
    fail_form_status = 429;
    reminders_wake();
    ok(reminders_flush(&cfg, &trk) == 0, "flush: 429 дважды -> 0 отправленных");
    ok(form_calls == 2, "flush: 429 -> одна повторная попытка (2 POST)");
    ok(write_calls == 0, "flush: 429 -> sent не ставится (rate limit временный)");
    fail_form_times = 0;
    fail_form_status = 500;

    /* 403 «bot was blocked by the user» — постоянная ошибка: повтора нет,
       строка снимается (sent), иначе она навсегда займёт начало батча due. */
    write_calls = 0;
    form_calls = 0;
    fail_form_times = 1;
    fail_form_status = 403;
    reminders_wake();
    ok(reminders_flush(&cfg, &trk) == 0, "flush: 403 -> 0 отправленных");
    ok(form_calls == 1, "flush: 403 -> без повтора (постоянная ошибка)");
    ok(write_calls == 1 && strstr(last_write, "PATCH ") != NULL,
       "flush: 403 -> sent ставится (строка снята, батч не заклинивает)");
    fail_form_times = 0;
    fail_form_status = 500;

    /* 401 «Unauthorized» — это не свойство чата, а ошибка конфигурации
       (опечатка в BOT_TOKEN, отозванный токен): повтора нет, но и sent НЕ
       ставится — иначе одна опечатка при деплое теряла бы всю пачку. */
    write_calls = 0;
    form_calls = 0;
    fail_form_times = 1;
    fail_form_status = 401;
    reminders_wake();
    ok(reminders_flush(&cfg, &trk) == 0, "flush: 401 -> 0 отправленных");
    ok(form_calls == 1, "flush: 401 -> без повтора (401 не временный сбой)");
    ok(write_calls == 0,
       "flush: 401 -> sent НЕ ставится (исправят BOT_TOKEN — уйдёт)");
    fail_form_times = 0;
    fail_form_status = 500;
}

int main(void) {
    setenv("SUPABASE_URL", "https://example-project.supabase.co/", 1);
    setenv("SUPABASE_SECRET_KEY", "test-secret-key", 1);
    unsetenv("SUPABASE_SYNC");
    sb_init();
    ok(sb_enabled(), "supabase: синхронизация включена тестовыми env");

    test_backoff();
    test_due_contract();
    test_daily_marker();
    test_flush();

    if (fails) {
        printf("\nПРОВАЛЕНО: %d\n", fails);
        return 1;
    }
    printf("\nВСЕ ТЕСТЫ НАДЁЖНОСТИ ПРОШЛИ\n");
    return 0;
}
