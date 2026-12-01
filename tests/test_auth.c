/* tests/test_auth.c — проверка секретов запроса (server/auth.c).
 *
 * Почему это важно: /webhook раньше принимал любой POST, то есть подделать
 * апдейт Telegram мог кто угодно, кто знает URL; /diag* был публичным и
 * показывал внутреннее состояние сервиса. Проверяем ровно те свойства,
 * на которых держится защита:
 *   — заголовок ищется только в блоке заголовков (в теле — не считается);
 *   — имя заголовка без учёта регистра, значение — целиком;
 *   — без секрета в окружении проверка не «пропускает всех» волей случая:
 *     auth_webhook_ok/auth_diag_ok с пустым секретом всегда 0;
 *   — токен /diag принимается и в query, и в заголовке;
 *   — тело больше буфера — это HTTP_REQ_TOO_LARGE (-2), а не тихая обрезка.
 *
 * Сеть не нужна: для 413 поднимается пара сокетов socketpair.
 */
#include "server/auth.h"
#include "server/http_request.h"

#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int failures;
static int checks;

#define CHECK(cond, what) do {                                             \
        checks++;                                                          \
        if (cond) printf("OK   %s\n", what);                               \
        else { printf("FAIL %s  (%s:%d)\n", what, __FILE__, __LINE__);     \
               failures++; }                                               \
    } while (0)

static const char *SECRET = "s3cr3t-token_42";

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);

    /* ---------- 1. Заголовок: регистр имени и значения ---------- */
    const char *lower =
        "POST /webhook HTTP/1.1\r\nHost: x\r\n"
        "x-telegram-bot-api-secret-token: s3cr3t-token_42\r\n\r\n{}";
    CHECK(auth_header_is(lower, "X-Telegram-Bot-Api-Secret-Token", SECRET) == 1,
          "имя заголовка в нижнем регистре найдено");
    CHECK(auth_webhook_ok(lower, SECRET) == 1, "подпись webhook принята");

    const char *upper =
        "POST /webhook HTTP/1.1\r\n"
        "X-TELEGRAM-BOT-API-SECRET-TOKEN: s3cr3t-token_42\r\n\r\n{}";
    CHECK(auth_webhook_ok(upper, SECRET) == 1, "имя заголовка в верхнем регистре");

    const char *mixed =
        "POST /webhook HTTP/1.1\r\n"
        "X-Telegram-BOT-Api-Secret-Token: s3cr3t-token_42\r\n\r\n{}";
    CHECK(auth_webhook_ok(mixed, SECRET) == 1, "смешанный регистр имени");

    /* ---------- 2. Чужое значение и отсутствие заголовка ---------- */
    const char *wrong =
        "POST /webhook HTTP/1.1\r\n"
        "X-Telegram-Bot-Api-Secret-Token: другой-секрет\r\n\r\n{}";
    CHECK(auth_webhook_ok(wrong, SECRET) == 0, "чужое значение подписи — отказ");

    const char *nohdr = "POST /webhook HTTP/1.1\r\nHost: x\r\n\r\n{}";
    CHECK(auth_webhook_ok(nohdr, SECRET) == 0, "заголовка нет — отказ");

    /* заголовок с тем же именем, но усечённым значением — не совпадение */
    const char *prefix =
        "POST /webhook HTTP/1.1\r\n"
        "X-Telegram-Bot-Api-Secret-Token: s3cr3t-token_4\r\n\r\n{}";
    CHECK(auth_webhook_ok(prefix, SECRET) == 0,
          "значение-префикс не принимается (сравнение целиком)");

    /* ---------- 3. Похожий заголовок в теле не считается ---------- */
    const char *body_trap =
        "POST /webhook HTTP/1.1\r\nContent-Length: 92\r\n\r\n"
        "{\"text\":\"X-Telegram-Bot-Api-Secret-Token: s3cr3t-token_42\"}";
    CHECK(auth_header_is(body_trap, "X-Telegram-Bot-Api-Secret-Token", SECRET) == 0,
          "заголовок внутри тела не считается");
    CHECK(auth_webhook_ok(body_trap, SECRET) == 0,
          "подделка подписи в теле — отказ");

    /* ---------- 4. Обрезка пробелов и табуляций по краям ---------- */
    const char *spaced =
        "POST /webhook HTTP/1.1\r\n"
        "X-Telegram-Bot-Api-Secret-Token:  \t s3cr3t-token_42 \t \r\n\r\n{}";
    CHECK(auth_header_is(spaced, "X-Telegram-Bot-Api-Secret-Token", SECRET) == 1,
          "пробелы и табуляции по краям значения обрезаны");

    /* пробелы внутри значения значимы */
    const char *inner =
        "POST /webhook HTTP/1.1\r\n"
        "X-Telegram-Bot-Api-Secret-Token: s3cr3t token_42\r\n\r\n{}";
    CHECK(auth_header_is(inner, "X-Telegram-Bot-Api-Secret-Token", SECRET) == 0,
          "пробел внутри значения — не совпадение");

    /* ---------- 5. Секрет не задан ---------- */
    CHECK(auth_webhook_ok(lower, NULL) == 0, "secret == NULL — никогда не 1");
    CHECK(auth_webhook_ok(lower, "") == 0, "secret пустой — никогда не 1");
    CHECK(auth_header_is(NULL, "X-Telegram-Bot-Api-Secret-Token", SECRET) == 0,
          "raw_request == NULL — 0, без падения");

    /* ---------- 6. /diag: токен в query и в заголовке ---------- */
    const char *diag_path = "/diag/supabase?token=s3cr3t-token_42&write=0";
    CHECK(auth_diag_ok(diag_path, "GET /diag/supabase HTTP/1.1\r\nHost: x\r\n\r\n",
                       SECRET) == 1,
          "diag-токен из query");

    const char *diag_hdr =
        "GET /diag/supabase HTTP/1.1\r\nHost: x\r\n"
        "X-Diag-Token: s3cr3t-token_42\r\n\r\n";
    CHECK(auth_diag_ok("/diag/supabase", diag_hdr, SECRET) == 1,
          "diag-токен из заголовка X-Diag-Token");

    /* источники равноправны (ИЛИ, а не И): верный заголовок при чужом query */
    CHECK(auth_diag_ok("/diag?token=чужой", diag_hdr, SECRET) == 1,
          "diag: верный заголовок при чужом query — доступ есть");
    CHECK(auth_diag_ok("/diag?token=s3cr3t-token_42",
                       "GET /diag HTTP/1.1\r\nX-Diag-Token: чужой\r\n\r\n",
                       SECRET) == 1,
          "diag: верный query при чужом заголовке — доступ есть");
    CHECK(auth_diag_ok("/diag?token=чужой",
                       "GET /diag HTTP/1.1\r\nHost: x\r\n\r\n", SECRET) == 0,
          "diag: чужой токен в query — отказ");
    CHECK(auth_diag_ok("/diag?mytoken=s3cr3t-token_42",
                       "GET /diag HTTP/1.1\r\nHost: x\r\n\r\n", SECRET) == 0,
          "diag: похожий параметр mytoken не считается");
    CHECK(auth_diag_ok("/diag", "GET /diag HTTP/1.1\r\nHost: x\r\n\r\n", NULL) == 0,
          "diag: token == NULL — никогда не 1");
    CHECK(auth_diag_ok("/diag", "GET /diag HTTP/1.1\r\nHost: x\r\n\r\n", "") == 0,
          "diag: пустой token — никогда не 1");
    CHECK(auth_diag_ok(NULL, diag_hdr, SECRET) == 1,
          "diag: без path проверяется только заголовок");

    /* ---------- 7. Тело больше буфера — 413, а не тихая обрезка ---------- */
    {
        int sv[2];
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0) {
            http_request_set_timeouts(sv[1], 3);
            const char *hdr =
                "POST /webhook HTTP/1.1\r\nHost: x\r\nContent-Length: 1000000\r\n\r\n";
            write(sv[0], hdr, strlen(hdr));
            write(sv[0], "0123456789", 10);
            char small[256];
            long n = http_request_read(sv[1], small, sizeof(small));
            CHECK(n == HTTP_REQ_TOO_LARGE,
                  "Content-Length больше буфера — код -2 (HTTP 413), не обрезка");
            CHECK(http_request_content_length(small) == 1000000,
                  "заявленный размер доступен для лога 413");
            close(sv[0]);
            close(sv[1]);
        } else {
            CHECK(0, "socketpair для проверки 413");
        }
    }

    /* тело, которое влезает, читается как раньше (обратная совместимость) */
    {
        int sv[2];
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0) {
            http_request_set_timeouts(sv[1], 3);
            const char *req =
                "POST /webhook HTTP/1.1\r\nHost: x\r\nContent-Length: 27\r\n\r\n"
                "{\"update_id\":123456789012}";
            write(sv[0], req, strlen(req));
            char buf[1024];
            long n = http_request_read(sv[1], buf, sizeof(buf));
            CHECK(n == (long)strlen(req), "маленькое тело читается целиком");
            close(sv[0]);
            close(sv[1]);
        } else {
            CHECK(0, "socketpair для маленького тела");
        }
    }

    printf("\n%s (%d проверок, ошибок %d)\n",
           failures ? "TESTS FAILED" : "ALL TESTS PASSED", checks, failures);
    return failures ? 1 : 0;
}
