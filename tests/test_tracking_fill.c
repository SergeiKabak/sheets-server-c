/* Локальный тест заполнения Time tracking.
 *
 * Собирается вместе с модулями app/ и infra/ и подменяет HTTP-слой
 * (http_request_full / http_request_h), поэтому Google API не нужен.
 *
 * Проверяются сценарии app/tracking_service: чтение отметок, заполнение
 * дня, правка, удаление и выгрузка БД -> Google. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

#include "app/tracking_service.h"
#include "core/url_codec.h"
#include "infra/supabase.h"

/* ---- заглушки http-слоя для supabase.c и google_*.c ---- */
static int g_h_status = 200;        /* общий/upsert (POST time_entries) */
static char *g_h_body = NULL;       /* тело для общего запроса */
static char *g_h_day_body = NULL;   /* ответ чтения одного дня (sb_time_day_read) */
static char *g_h_list_body = NULL;  /* ответ списка дней месяца (push) */
static char *g_h_bulk_body = NULL;  /* ответ bulk-выборки отметок (month=in.(...)) */
static char *g_h_rates_body = NULL; /* ответ bulk-выборки ставок (select=month,rate) */
static int g_h_gets = 0;
static char g_last_h_url[1024];

char *http_request_h(const char *method, const char *url,
                     const char *content_type, const char *body,
                     const char *const *extra, int *status,
                     char *hdr_out, size_t hdr_cap) {
    (void)method; (void)content_type; (void)body; (void)extra;
    if (hdr_out && hdr_cap) hdr_out[0] = '\0';
    g_last_h_url[0] = '\0';
    if (url) snprintf(g_last_h_url, sizeof(g_last_h_url), "%s", url);
    g_h_gets++;
    if (status) *status = g_h_status;
    if (url && strstr(url, "day=eq."))            /* чтение одного дня */
        return g_h_day_body ? strdup(g_h_day_body) : strdup("[]");
    /* bulk-выборки: отметки нескольких месяцев и ставки всех месяцев.
       По умолчанию NULL, т. е. «запрос не удался» — прежние тесты
       продолжают работать фоллбэком по одному месяцу. */
    if (url && strstr(url, "select=month,day"))
        return g_h_bulk_body ? strdup(g_h_bulk_body) : NULL;
    if (url && strstr(url, "/month_rates?select=month,rate"))
        return g_h_rates_body ? strdup(g_h_rates_body) : NULL;
    if (url && strstr(url, "select=day,t_in"))    /* список дней (push) */
        return g_h_list_body ? strdup(g_h_list_body) : strdup("[]");
    return g_h_body ? strdup(g_h_body) : NULL;
}

static int g_status;
static char *g_last_put = NULL;
static char *g_last_put_url = NULL;
static int g_put_count = 0;
static int g_values_gets = 0;
static char g_created[8][32];
static int g_created_count = 0;

static int created_has(const char *tab) {
    for (int i = 0; i < g_created_count; i++)
        if (strcmp(g_created[i], tab) == 0) return 1;
    return 0;
}

static int created_in_url(const char *url) {
    for (int i = 0; i < g_created_count; i++)
        if (strstr(url, g_created[i])) return 1;
    return 0;
}

static const char *MONTH_JSON =
    "{\"range\":\"'10.2026'!A1:F8\",\"majorDimension\":\"ROWS\",\"values\":["
    "[\"Дата\",\"Время прихода\",\"Время ухода\",\"Время в часах\",\"Ставка в час\",\"Сумма за день\"],"
    "[\"Иванов Иван\",\"\",\"\",\"\",\"\",\"\"],"
    "[\"05.10.2026\",\"07:30\",\"14:40\",\"7.17\",\"500\",\"3585.00\"],"
    "[\"06.10.2026\",\"08:00\",\"\",\"\",\"500\",\"\"],"
    "[\"\",\"\",\"\",\"\",\"\",\"\"],"
    "[\"Петров Петр\",\"\",\"\",\"\",\"\",\"\"],"
    "[\"05.10.2026\",\"09:00\",\"18:00\",\"9.00\",\"400\",\"3600.00\"]"
    "]}";

char *http_request_full(const char *method, const char *url,
                         const char *content_type, const char *body,
                         const char *bearer, int *status) {
    (void)content_type;
    (void)bearer;
    if (status) *status = 200;
    g_status = 200;

    if (strstr(url, "/token")) {
        return strdup("{\"access_token\":\"test-token\",\"expires_in\":3600}");
    }

    if (strcmp(method, "GET") == 0) {
        if (strstr(url, "fields=spreadsheetId")) {
            return strdup("{\"spreadsheetId\":\"SHEET123\"}");
        }
        if (strstr(url, "/values/")) {
            g_values_gets++;
            if (strstr(url, "10.2026")) return strdup(MONTH_JSON);
            if (created_in_url(url)) return strdup("{\"values\":[]}");
            if (strstr(url, "11.2025"))
                return strdup("{\"error\":{\"code\":400,\"message\":\"Unable to parse range: '11.2025'!A:F\"}}");
            if (status) *status = 404;
            g_status = 404;
            return strdup("{\"error\":{\"code\":404,\"message\":\"not found\"}}");
        }
        return strdup("{}");
    }

    if (strcmp(method, "PUT") == 0) {
        if (strstr(url, "12.2025")) {
            g_put_count++;
            free(g_last_put);
            free(g_last_put_url);
            g_last_put = strdup(body ? body : "");
            g_last_put_url = strdup(url ? url : "");
            return strdup("{\"error\":{\"code\":400,\"message\":\"Unable to parse range: '12.2025'!A1:F4\"}}");
        }
        if (!created_in_url(url) && !strstr(url, "10.2026")) {
            if (status) *status = 404;
            g_status = 404;
            return strdup("{\"error\":{\"code\":404,\"message\":\"not found\"}}");
        }
        g_put_count++;
        free(g_last_put);
        free(g_last_put_url);
        g_last_put = strdup(body ? body : "");
        g_last_put_url = strdup(url ? url : "");
        return strdup("{\"updatedCells\":6}");
    }

    if (strcmp(method, "POST") == 0 && strstr(url, "batchUpdate")) {
        if (body && g_created_count < 8) {
            const char *p = strstr(body, "\"title\":\"");
            if (p) {
                p += 9;
                const char *e = strchr(p, '"');
                if (e && (size_t)(e - p) < sizeof(g_created[0])) {
                    memcpy(g_created[g_created_count], p, (size_t)(e - p));
                    g_created[g_created_count][e - p] = '\0';
                    g_created_count++;
                }
            }
        }
        return strdup("{\"replies\":[]}");
    }

    if (status) *status = 500;
    g_status = 500;
    return strdup("{\"error\":{\"message\":\"unexpected\"}}");
}

static int fails = 0;
static void check(int cond, const char *what) {
    if (cond) {
        printf("OK   %s\n", what);
    } else {
        printf("FAIL %s\n", what);
        fails++;
    }
}

/* Файл целиком в буфер (для побайтового сравнения кэша месяца). */
static int read_text(const char *path, char *out, size_t cap) {
    if (!cap) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t n = fread(out, 1, cap - 1, f);
    fclose(f);
    out[n] = '\0';
    return 1;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s /path/to/rsa_key.pem\n", argv[0]);
        return 2;
    }

    FILE *kf = fopen(argv[1], "rb");
    if (!kf) { perror("key"); return 2; }
    static char pem[8192];
    size_t pn = fread(pem, 1, sizeof(pem) - 1, kf);
    fclose(kf);
    pem[pn] = '\0';

    static char esc[16384];
    size_t e = 0;
    for (size_t i = 0; i < pn && e + 3 < sizeof(esc); i++) {
        if (pem[i] == '\n') { esc[e++] = '\\'; esc[e++] = 'n'; }
        else if (pem[i] == '"') { esc[e++] = '\\'; esc[e++] = '"'; }
        else esc[e++] = pem[i];
    }
    esc[e] = '\0';

    static char sa[24576];
    snprintf(sa, sizeof(sa),
        "{\"type\":\"service_account\",\"client_email\":\"test@example.com\","
        "\"private_key\":\"%s\",\"token_uri\":\"http://fake/token\"}", esc);

    setenv("GOOGLE_SERVICE_ACCOUNT_JSON", sa, 1);
    setenv("TRACKING_SHEET_ID", "SHEET123", 1);
    setenv("SEARCH_NAME", "Иванов Иван", 1);
    setenv("HOURLY_RATE", "500", 1);
    setenv("TZ_OFFSET_SECONDS", "10800", 1);
    setenv("GOOGLE_API_BASE", "http://fake", 1);
    setenv("TRK_TOKEN_CACHE", "/tmp/test_trk_sa_token", 1);
    remove("/tmp/test_trk_sa_token");
    setenv("GOOGLE_DRIVE_BASE", "http://fake", 1);

    /* Контекст приложения: конфигурация + сервис учёта времени. */
    AppConfig cfg;
    config_load(&cfg);
    TrackingService svc;
    tracking_service_init(&svc, &cfg);

    char out[16384];
    int code;

    remove("/tmp/trk_days_10.2026.json");
    remove("/tmp/trk_days_09.2026.json");
    /* тест проверяет отсутствие кэша ноября — убираем и его, чтобы живые
       запуски сервера (реальный синхронизатор) не ломали тест */
    remove("/tmp/trk_days_11.2026.json");

    int gets0 = g_values_gets;
    code = tracking_days_json(&svc, "Октябрь 2026", out, sizeof(out));
    printf("days: %d %s\n", code, out);
    check(code == 200, "GET days: код 200");
    check(g_values_gets == gets0 + 1, "GET days: первый вызов читает Google");
    check(strstr(out, "\"month\":\"10.2026\"") != NULL, "GET days: месяц 10.2026");
    check(strstr(out, "\"5\":{\"in\":\"07:30\",\"out\":\"14:40\"") != NULL, "GET days: день 5 отмечен");
    check(strstr(out, "\"6\":{\"in\":\"08:00\",\"out\":\"\"") != NULL, "GET days: день 6 без ухода");
    check(!strstr(out, "\"5\":{\"in\":\"09:00\""), "GET days: чужой сотрудник не попал");

    int gets1 = g_values_gets;
    code = tracking_days_json(&svc, "10.2026", out, sizeof(out));
    check(code == 200 && g_values_gets == gets1, "GET days: повторный вызов из кэша");

    struct utimbuf ut;
    ut.actime = ut.modtime = time(NULL) - 1000;
    utime("/tmp/trk_days_10.2026.json", &ut);
    int gets_stale = g_values_gets;
    code = tracking_days_json(&svc, "10.2026", out, sizeof(out));
    check(code == 200 && g_values_gets == gets_stale + 1,
          "GET days: устаревший кэш перечитывается из Google");

    char cached[16384];
    check(tracking_days_cached_json(&svc, "Октябрь 2026", cached, sizeof(cached)) == 0,
          "cache: свежий кэш доступен напрямую");
    check(tracking_days_cached_json(&svc, "Ноябрь 2026", cached, sizeof(cached)) == -1,
          "cache: для месяца без файла кэша нет");
    check(access("/tmp/trk_days_10.2026.json", R_OK) == 0, "cache: файл месяца создан");

    const char *labels[] = { "Октябрь 2026", "Сентябрь 2026" };
    int nref = tracking_cache_refresh(&svc, labels, 2);
    check(nref == 2, "cache: фоновое обновление двух месяцев");
    check(access("/tmp/trk_days_09.2026.json", R_OK) == 0,
          "cache: файл прошлого месяца создан");

    int before = g_put_count;
    code = tracking_fill_day(&svc, "Октябрь 2026", 7, "7:30", "14:40", out, sizeof(out));
    printf("fill 7: %d %s\n", code, out);
    check(code == 200, "fill: новый день записан");
    check(access("/tmp/trk_days_10.2026.json", R_OK) != 0,
          "fill: кэш месяца сброшен после записи");
    check(g_put_count == before + 1, "fill: одна запись в таблицу");
    check(strstr(out, "\"hours\":\"7.17\"") && strstr(out, "\"sum\":\"3585.00\""),
          "fill: часы и сумма рассчитаны");
    check(g_last_put && strstr(g_last_put, "\"07.10.2026\",\"07:30\",\"14:40\",\"7.17\",\"500.00\",\"3585.00\""),
          "fill: строка 07.10 записана в нужные колонки");
    check(g_last_put && strstr(g_last_put, "\"05.10.2026\",\"07:30\",\"14:40\""),
          "fill: существующие строки сохранены");

    before = g_put_count;
    code = tracking_fill_day(&svc, "10.2026", 5, "09:00", "18:00", out, sizeof(out));
    printf("fill 5 repeat: %d %s\n", code, out);
    check(code == 200 && strstr(out, "\"in\":\"09:00\"") != NULL,
          "fill: повторный fill — правка (перезапись), не 409");
    check(g_put_count > before, "fill: правка записана");

    code = tracking_fill_day(&svc, "Октябрь 2026", 6, "08:00", "15:00", out, sizeof(out));
    printf("fill 6: %d %s\n", code, out);
    check(code == 200, "fill: незавершённый день дополнен");
    check(g_last_put && strstr(g_last_put, "\"06.10.2026\",\"08:00\",\"15:00\",\"7.00\""),
          "fill: уход и часы проставлены");

    code = tracking_fill_day(&svc, "Январь 2030", 1, "07:30", "14:40", out, sizeof(out));
    printf("fill future: %d %s\n", code, out);
    check(code == 400 && strstr(out, "будущую"), "fill: будущая дата отклонена");

    code = tracking_fill_day(&svc, "Октябрь 2026", 7, "25:00", "14:40", out, sizeof(out));
    printf("fill bad time: %d %s\n", code, out);
    check(code == 400 && strstr(out, "неверное время"), "fill: неверное время отклонено");

    code = tracking_fill_day(&svc, "Ноябрь 2026", 31, "07:30", "14:40", out, sizeof(out));
    printf("fill bad day: %d %s\n", code, out);
    check(code == 400 && strstr(out, "неверный день"), "fill: несуществующий день отклонён");

    before = g_put_count;
    code = tracking_fill_day(&svc, "Сентябрь 2026", 10, "07:30", "14:40", out, sizeof(out));
    printf("fill sep: %d %s\n", code, out);
    check(code == 200, "fill: прошлый месяц записан");
    check(created_has("09.2026"), "fill: вкладка прошлого месяца создана");
    check(g_put_count == before + 1, "fill: запись в новую вкладку");
    check(g_last_put_url && strstr(g_last_put_url, "09.2026"), "fill: запись ушла в 09.2026");
    check(g_last_put && strstr(g_last_put, "\"Дата\",\"Время прихода\",\"Время ухода\""),
          "fill: заголовки новой вкладки записаны");
    check(g_last_put && strstr(g_last_put, "\"10.09.2026\",\"07:30\",\"14:40\""),
          "fill: строка 10.09 записана");

    /* Сценарий пользователя: вкладки месяца ещё нет в Time tracking.
       Дни пустые (в графике плюсы), а fill создаёт вкладку "10.2025". */
    remove("/tmp/trk_days_10.2025.json");
    int gets_missing = g_values_gets;
    code = tracking_days_json(&svc, "Октябрь 2025", out, sizeof(out));
    printf("days missing: %d %s\n", code, out);
    check(code == 200 && strstr(out, "\"days\":{}") != NULL,
          "days: нет вкладки месяца -> пустые дни");
    check(g_values_gets == gets_missing + 1,
          "days: нет вкладки месяца -> один запрос в Google");
    check(access("/tmp/trk_days_10.2025.json", R_OK) == 0,
          "cache: пустой месяц закэширован");

    before = g_put_count;
    code = tracking_fill_day(&svc, "Октябрь 2025", 10, "07:30", "14:40", out, sizeof(out));
    printf("fill missing month: %d %s\n", code, out);
    check(code == 200 && strstr(out, "\"month\":\"10.2025\"") != NULL,
          "fill: создан месяц 10.2025");
    check(created_has("10.2025"), "fill: вкладка названа 10.2025");
    check(g_put_count == before + 1, "fill: запись в созданную вкладку");
    check(g_last_put_url && strstr(g_last_put_url, "10.2025"),
          "fill: запись ушла в 10.2025");
    check(g_last_put && strstr(g_last_put, "\"10.10.2025\",\"07:30\",\"14:40\""),
          "fill: строка 10.10 записана");
    check(access("/tmp/trk_days_10.2025.json", R_OK) != 0,
          "cache: пустой кэш 10.2025 сброшен");

    /* Фоллбэк Google после ошибки притормаживается маркером /tmp/trk_gfb_<tab>:
       при лежащих БД+Google каждый /api/month по устаревшему кэшу тянул бы
       лист синхронно. */
    {
        remove("/tmp/trk_days_10.2024.json");
        remove("/tmp/trk_gfb_10.2024");
        FILE *mf = fopen("/tmp/trk_gfb_10.2024", "wb");
        check(mf != NULL, "google-throttle: маркер недавней ошибки создан");
        if (mf) fclose(mf);
        int gets_thr = g_values_gets;
        code = tracking_days_json(&svc, "Октябрь 2024", out, sizeof(out));
        printf("days throttled: %d %s\n", code, out);
        check(code == 500, "google-throttle: после недавней ошибки — 500 без Google");
        check(g_values_gets == gets_thr, "google-throttle: запроса в Google нет");
        remove("/tmp/trk_gfb_10.2024");
        remove("/tmp/trk_days_10.2024.json");
    }

    /* Диагностическое создание вкладки без записи дня. */
    code = tracking_ensure_month(&svc, "Октябрь 2024", out, sizeof(out));
    printf("ensure month: %d %s\n", code, out);
    check(code == 200 && strstr(out, "\"month\":\"10.2024\"") != NULL,
          "ensure: вкладка месяца создана");
    check(created_has("10.2024"), "ensure: имя вкладки 10.2024");
    check(g_last_put && strstr(g_last_put, "\"Дата\",\"Время прихода\",\"Время ухода\""),
          "ensure: заголовки записаны");

    /* Google может вернуть тело ошибки "Unable to parse range" с HTTP 200.
       Это не должно приниматься за существующую вкладку. */
    remove("/tmp/trk_days_11.2025.json");
    code = tracking_days_json(&svc, "Ноябрь 2025", out, sizeof(out));
    check(code == 200 && strstr(out, "\"days\":{}") != NULL,
          "google 200-error: отсутствующая вкладка считается пустой");
    code = tracking_fill_day(&svc, "Ноябрь 2025", 20, "07:30", "14:40", out, sizeof(out));
    printf("fill 200-error month: %d %s\n", code, out);
    check(code == 200 && strstr(out, "\"month\":\"11.2025\"") != NULL,
          "google 200-error: вкладка создаётся и запись проходит");
    check(created_has("11.2025"), "google 200-error: создана 11.2025");

    /* Ошибка в теле ответа при записи не должна выглядеть как успех. */
    code = tracking_fill_day(&svc, "Декабрь 2025", 20, "07:30", "14:40", out, sizeof(out));
    printf("fill write-error month: %d %s\n", code, out);
    check(code == 500 && !strstr(out, "\"ok\":true"),
          "google 200-error: ошибка записи не выдаётся за успех");

    char *p1 = url_query_param("/api/tracking/fill?month=10.2026&day=5&in=07:30&out=14:40", "in");
    char *p2 = url_query_param("/api/tracking/fill?month=10.2026&day=5&min=bad", "in");
    check(p1 && strcmp(p1, "07:30") == 0, "query: параметр in найден");
    check(!p2, "query: in не находится внутри min");
    free(p1); free(p2);

    /* ==== Переход на БД-first: запись / 409 / фоллбэк / выгрузка ==== */
    remove("/tmp/gdirty_10.2026");
    setenv("SUPABASE_URL", "https://db.test", 1);
    setenv("SUPABASE_SECRET_KEY", "test-key", 1);
    unsetenv("SUPABASE_SYNC");
    sb_init();                       /* sb_on = 1 */

    /* (а) fill при отсутствии дня в БД: успех БД-пути, Google не тронут */
    free(g_h_day_body);
    g_h_day_body = strdup("[]");
    g_h_status = 200;
    int put_before = g_put_count;
    code = tracking_fill_day(&svc, "Октябрь 2026", 7, "09:00", "17:00", out, sizeof(out));
    printf("db fill: %d %s\n", code, out);
    check(code == 200 && strstr(out, "\"ok\":true") != NULL, "db: fill записан в БД");
    check(g_put_count == put_before, "db: в Google не писали (запись в БД)");
    check(access("/tmp/gdirty_10.2026", R_OK) == 0, "db: выставлен dirty-флаг");

    /* (б) повторный fill того же дня — ПРАВКА (UPSERT перезаписывает) */
    put_before = g_put_count;
    code = tracking_fill_day(&svc, "Октябрь 2026", 7, "10:00", "18:00", out, sizeof(out));
    printf("db fill edit: %d %s\n", code, out);
    check(code == 200 && strstr(out, "\"in\":\"10:00\"") != NULL,
          "db: повторный fill — правка (перезапись), не 409");
    check(g_put_count == put_before, "db: правка не трогает Google");

    /* (в) БД недоступна -> фоллбэк на прежний Google-путь */
    g_h_status = 500;
    put_before = g_put_count;
    code = tracking_fill_day(&svc, "Октябрь 2026", 8, "09:00", "17:00", out, sizeof(out));
    printf("db fallback: %d %s\n", code, out);
    check(code == 200 && g_put_count > put_before, "db: при ошибке БД сработал Google-фоллбэк");

    /* (г) выгрузка в Google: dirty обработан, строки уехали */
    g_h_status = 200;
    free(g_h_day_body); g_h_day_body = NULL;
    free(g_h_list_body);
    g_h_list_body = strdup("[{\"day\":7,\"t_in\":\"09:00\",\"t_out\":\"17:00\","
                           "\"hours\":8.0,\"amount\":4000.0}]");
    put_before = g_put_count;
    tracking_push_pending(&svc);
    printf("push: put %d -> %d, dirty=%s\n", put_before, g_put_count,
           access("/tmp/gdirty_10.2026", R_OK) == 0 ? "есть" : "снят");
    check(access("/tmp/gdirty_10.2026", R_OK) != 0, "push: dirty-флаг снят");
    check(g_put_count > put_before, "push: строки уехали в Google");

    /* (д) удаление дня: БД первично (DELETE + dirty), Google не тронут */
    g_h_status = 204;                 /* DELETE в БД: успех */
    put_before = g_put_count;
    code = tracking_erase_day(&svc, "Октябрь 2026", 7, out, sizeof(out));
    printf("db erase: %d %s\n", code, out);
    check(code == 200 && strstr(out, "\"ok\":true") != NULL, "erase(db): отметка удалена из БД");
    check(access("/tmp/gdirty_10.2026", R_OK) == 0, "erase(db): выставлен dirty на выгрузку листа");
    check(g_put_count == put_before, "erase(db): в Google не писали (вычистит фон)");

    /* (е) БД недоступна -> фоллбэк: очистка строки листа напрямую.
       Берём день, который есть в моке листа (05.10) — GET в моке статичен
       и не отражает прошлые PUT. */
    g_h_status = 500;
    put_before = g_put_count;
    code = tracking_erase_day(&svc, "Октябрь 2026", 5, out, sizeof(out));
    printf("db erase fallback: %d %s\n", code, out);
    check(code == 200, "erase(google): очистка через Google при ошибке БД");
    check(g_put_count > put_before, "erase(google): строка перезаписана (PUT)");
    check(g_last_put && strstr(g_last_put, "\"05.10.2026\",\"\",\"\",\"\",\"500\""),
          "erase(google): приход/уход/часы/сумма д5 очищены, ставка сохранилась");

    /* ==== Bulk-чтение отметок: кэш месяца побайтово тот же ====
       Заглушка отдаёт /time_entries?month=in.(…) одним массивом двух
       месяцев; затем bulk «падает» и работает прежний путь по одному
       месяцу. Содержимое /tmp/trk_days_<tab>.json обязано совпасть. */
    {
        char rates_dir[] = "/tmp/test_trk_rates_XXXXXX";
        check(mkdtemp(rates_dir) != NULL, "bulk: изолированный каталог кэша ставок");
        setenv("TRK_RATE_DIR", rates_dir, 1);

        remove("/tmp/trk_days_09.2026.json");
        remove("/tmp/trk_days_10.2026.json");
        free(g_h_bulk_body);
        g_h_bulk_body = strdup(
            "[{\"month\":\"09.2026\",\"day\":7,\"t_in\":\"09:00\",\"t_out\":\"17:00\","
            "\"hours\":8.0,\"amount\":4000.0},"
            "{\"month\":\"10.2026\",\"day\":7,\"t_in\":\"09:00\",\"t_out\":\"17:00\","
            "\"hours\":8.0,\"amount\":4000.0}]");
        free(g_h_rates_body);
        g_h_rates_body = strdup("[]");
        g_h_status = 200;

        int nref = tracking_cache_refresh(&svc, labels, 2);
        char bulk_sep[16384] = "", bulk_oct[16384] = "";
        int have_bulk = (nref == 2) &&
                        read_text("/tmp/trk_days_09.2026.json", bulk_sep, sizeof(bulk_sep)) &&
                        read_text("/tmp/trk_days_10.2026.json", bulk_oct, sizeof(bulk_oct));
        check(have_bulk, "bulk: два месяца обновлены из одного ответа");
        check(strstr(bulk_oct, "\"7\":{\"in\":\"09:00\",\"out\":\"17:00\","
                               "\"hours\":\"8.00\",\"sum\":\"4000.00\"}") != NULL,
              "bulk: дни разобраны из общего массива");

        /* bulk ломается -> прежний путь: по одному запросу на месяц */
        free(g_h_bulk_body);
        g_h_bulk_body = NULL;
        remove("/tmp/trk_days_09.2026.json");
        remove("/tmp/trk_days_10.2026.json");
        nref = tracking_cache_refresh(&svc, labels, 2);
        char one_sep[16384] = "", one_oct[16384] = "";
        int have_one = (nref == 2) &&
                       read_text("/tmp/trk_days_09.2026.json", one_sep, sizeof(one_sep)) &&
                       read_text("/tmp/trk_days_10.2026.json", one_oct, sizeof(one_oct));
        check(have_one, "bulk: ошибка bulk -> обновление по одному месяцу");
        check(have_bulk && have_one &&
              strcmp(bulk_sep, one_sep) == 0 && strcmp(bulk_oct, one_oct) == 0,
              "bulk: /tmp/trk_days_<tab>.json побайтово тот же, что без bulk");

        /* Урезанный bulk (месяца нет в ответе) не должен затирать кэш
           пустым: месяц читается отдельным запросом к БД. */
        free(g_h_bulk_body);
        g_h_bulk_body = strdup(
            "[{\"month\":\"09.2026\",\"day\":7,\"t_in\":\"09:00\",\"t_out\":\"17:00\","
            "\"hours\":8.0,\"amount\":4000.0}]");
        remove("/tmp/trk_days_09.2026.json");
        remove("/tmp/trk_days_10.2026.json");
        nref = tracking_cache_refresh(&svc, labels, 2);
        char cut_sep[16384] = "", cut_oct[16384] = "";
        int have_cut = (nref == 2) &&
                       read_text("/tmp/trk_days_09.2026.json", cut_sep, sizeof(cut_sep)) &&
                       read_text("/tmp/trk_days_10.2026.json", cut_oct, sizeof(cut_oct));
        check(have_cut && strstr(cut_oct, "\"7\":{\"in\":\"09:00\"") != NULL &&
              strstr(cut_oct, "\"days\":{}") == NULL,
              "bulk: месяца нет в урезанном ответе -> часы не потеряны");
        check(have_one && have_cut && strcmp(one_oct, cut_oct) == 0,
              "bulk: урезанный ответ -> тот же файл, что без bulk");

        remove("/tmp/trk_days_09.2026.json");
        remove("/tmp/trk_days_10.2026.json");
        unsetenv("TRK_RATE_DIR");
        /* пустой каталог кэша ставок не оставляем */
        char rp[128];
        snprintf(rp, sizeof(rp), "%s/trk_rate_09.2026", rates_dir);
        remove(rp);
        snprintf(rp, sizeof(rp), "%s/trk_rate_10.2026", rates_dir);
        remove(rp);
        rmdir(rates_dir);
    }

    printf(fails ? "\nFAILED: %d\n" : "\nALL TESTS PASSED\n", fails);
    return fails ? 1 : 0;
}
