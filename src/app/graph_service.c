#include "app/graph_service.h"

#include "app/month_cache.h"
#include "app/schedule_service.h"
#include "core/date_time.h"
#include "core/json_text.h"
#include "core/strbuf.h"
#include "domain/schedule.h"
#include "domain/schedule_view.h"
#include "infra/clock.h"
#include "infra/supabase.h"
#include "infra/telegram_api.h"
#include "vendor/cJSON.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GRAPH_DAYS    31          /* дней в месяце */
#define GRAPH_ROW_CAP 16384       /* s1/s2: имя, смена, дни, счётчик */
#define GRAPH_MATES   256         /* «с кем» на день: несколько ФИО */
#define GRAPH_DB_FALLBACK 8       /* запросов в БД за один показ (холодный /tmp) */

/* Индекс месяца в кэше по "MM.YYYY". */
static int month_index_by_tab(const MonthSchedule *m, int n, const char *tab,
                              int year) {
    for (int i = 0; i < n; i++) {
        char num[16];
        if (month_numeric_from_label(m[i].title, year, num, sizeof(num)) == 0 &&
            strcmp(num, tab) == 0)
            return i;
    }
    return -1;
}

/* s1/s2 — формат строки листа: [имя, смена, day1..dayD, счётчик]. */
static int parse_row(const char *json, char **out, int max) {
    if (!json || max <= 0) return 0;
    cJSON *arr = cJSON_Parse(json);
    if (!arr || !cJSON_IsArray(arr)) {
        cJSON_Delete(arr);
        return 0;
    }
    int n = 0;
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, arr) {
        if (n >= max) break;
        const char *v = cJSON_IsString(it) ? it->valuestring : "";
        out[n++] = strdup(v ? v : "");
    }
    cJSON_Delete(arr);
    return n;
}

static void free_row(char **v, int n) {
    for (int i = 0; i < n; i++) free(v[i]);
}

/* Кабинеты и время смен: сначала БД (правки из дашборда видны сразу),
 * затем строки листа из /tmp-кэша. cells[d-1] — кабинет дня d. */
static void load_schedule(const BotService *bot, const MonthSchedule *m,
                          char **cells1, char **cells2, int *ncells,
                          char *shift1, size_t cap1, char *shift2, size_t cap2) {
    int c1 = m->shift1_len, c2 = m->shift2_len;
    int n = c1 > c2 ? c1 : c2;
    int sheet_days = n > 3 ? n - 3 : 0;

    char total[64] = "";
    if (m->shift1 && c1 > 0 && m->shift1[c1 - 1])
        snprintf(total, sizeof(total), "%s", m->shift1[c1 - 1]);

    char *s1 = malloc(GRAPH_ROW_CAP), *s2 = malloc(GRAPH_ROW_CAP);
    char *row1[40] = { 0 }, *row2[40] = { 0 };
    int n1 = 0, n2 = 0;
    if (s1 && s2 && bot->cfg && bot->cfg->search_name && *bot->cfg->search_name) {
        if (schedule_read_month_from_db(m->title, bot->cfg->search_name,
                                        sheet_days, total,
                                        s1, GRAPH_ROW_CAP, s2, GRAPH_ROW_CAP) == 0) {
            n1 = parse_row(s1, row1, 40);
            n2 = parse_row(s2, row2, 40);
        }
    }
    free(s1);
    free(s2);

    if (n1 >= 3) {                     /* имя, смена, дни... */
        snprintf(shift1, cap1, "%s", row1[1] ? row1[1] : "");
        snprintf(shift2, cap2, "%s", n2 >= 2 && row2[1] ? row2[1] : "");
        int days = n1 - 3 < GRAPH_DAYS ? n1 - 3 : GRAPH_DAYS;
        for (int d = 1; d <= days; d++) cells1[d - 1] = strdup(row1[d + 1] ? row1[d + 1] : "");
        int days2 = n2 - 3 < GRAPH_DAYS && n2 > 3 ? n2 - 3 : 0;
        for (int d = 1; d <= days2; d++) cells2[d - 1] = strdup(row2[d + 1] ? row2[d + 1] : "");
        *ncells = days > days2 ? days : days2;
        free_row(row1, n1);
        free_row(row2, n2);
        return;
    }
    free_row(row1, n1);
    free_row(row2, n2);

    /* БД недоступна — строки листа из файлового кэша. */
    snprintf(shift1, cap1, "%s", month_schedule_cell(m, 0, 1));
    snprintf(shift2, cap2, "%s", month_schedule_cell(m, 1, 1));
    int dim = n > 3 ? n - 3 : GRAPH_DAYS;
    if (dim > GRAPH_DAYS) dim = GRAPH_DAYS;
    for (int d = 1; d <= dim; d++) {
        cells1[d - 1] = strdup(month_schedule_cell(m, 0, d + 1));
        cells2[d - 1] = strdup(month_schedule_cell(m, 1, d + 1));
    }
    *ncells = dim;
}


/* Длина UTF-8 последовательности по ведущему байту. */
static size_t utf8_len(unsigned char c) {
    if (c >= 0xF0) return 4;
    if (c >= 0xE0) return 3;
    if (c >= 0xC0) return 2;
    return 1;
}

/* «Есаулова Анна Петровна» -> «Есаулова А.»: в колонке 11 глифов, полные
 * имена туда не влезают, а фамилия + инициал читаются. Больше инициалов не
 * берём — «Есаулова А.П.» уже не влезает.
 * Инициал — ЦЕЛЫЙ глиф: копировать один байт нельзя, «Пётр» превратился бы
 * в битый UTF-8 (D0 9F -> D0 2E). */
static void short_name(const char *full, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!full) return;
    size_t o = 0;
    const char *p = full;
    while (*p == ' ') p++;
    while (*p && *p != ' ' && o + 1 < cap) out[o++] = *p++;
    int inits = 0;
    while (*p && inits < 1) {
        while (*p == ' ') p++;
        if (!*p) break;
        size_t len = utf8_len((unsigned char)*p);
        if (o + 1 + len + 1 + 1 > cap) break;   /* пробел + глиф + точка + '\0' */
        out[o++] = ' ';
        memcpy(out + o, p, len);
        o += len;
        out[o++] = '.';
        inits++;
        while (*p && *p != ' ') p++;
    }
    out[o] = '\0';
}

/* Имена напарников из JSON [{"name":..,"shift":..}] (себя выкидываем).
 * В колонке 11 глифов: один — «Фамилия И.», несколько — «Фамилия И. +N»,
 * полный список показывается строкой «Сегодня» под таблицей. */
static void mates_join(const char *json, const char *self, char *out, size_t cap) {
    out[0] = '\0';
    if (!json || !*json) return;
    cJSON *arr = cJSON_Parse(json);
    if (!arr || !cJSON_IsArray(arr)) {
        cJSON_Delete(arr);
        return;
    }
    char first[64] = "";
    int total = 0;
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, arr) {
        cJSON *jn = cJSON_GetObjectItemCaseSensitive(it, "name");
        const char *name = (cJSON_IsString(jn) && jn->valuestring) ? jn->valuestring : "";
        if (!*name) continue;
        if (self && *self && strcmp(name, self) == 0) continue;
        total++;
        if (!first[0]) short_name(name, first, sizeof(first));
    }
    if (total == 1) {
        snprintf(out, cap, "%s", first);
    } else if (total > 1) {
        snprintf(out, cap, "%s +%d", first, total - 1);
    }
    cJSON_Delete(arr);
}

/* Кто ещё в этом кабинете в этот день: индекс кабинетов (файл, без сети),
 * а если файла нет — БД, но не больше GRAPH_DB_FALLBACK запросов на показ. */
static void mates_for(const char *month, int day, const char *cabinet,
                      const char *shift, const char *self,
                      int sb_on, int *db_budget, char *out, size_t cap) {
    out[0] = '\0';
    if (!cabinet || !*cabinet) return;

    char json[2048];
    int rc = schedule_colleagues_from_index(month, day, cabinet, shift, json, sizeof(json));
    if (rc >= 0) {
        if (rc != 2) {                     /* файл индекса есть — сеть не нужна */
            mates_join(json, self, out, cap);
            return;
        }
    } else {
        json[0] = '\0';
    }

    if (!sb_on || !db_budget || *db_budget <= 0) return;
    (*db_budget)--;
    if (schedule_read_colleagues_from_db(month, day, cabinet, shift, self,
                                         json, sizeof(json)) >= 0)
        mates_join(json, self, out, cap);
}

/* Клавиатура: недели, отметки и Mini App. tab — "MM.YYYY". */
static int build_markup(const AppConfig *cfg, const char *tab, int week,
                        int weeks, char *out, size_t cap) {
    int p = snprintf(out, cap,
        "{\"inline_keyboard\":[["
        "{\"text\":\"%s\",\"callback_data\":\"gr:%s:%d\"},"
        "{\"text\":\"нед. %d/%d\",\"callback_data\":\"gr:%s:%d\"},"
        "{\"text\":\"%s\",\"callback_data\":\"gr:%s:%d\"}],"
        "[{\"text\":\"⏱ Пришла\",\"callback_data\":\"trk_in\"},"
        "{\"text\":\"⏱ Ушла\",\"callback_data\":\"trk_out\"}]",
        week > 0 ? "◀" : "·", tab, week > 0 ? week - 1 : 0,
        week + 1, weeks, tab, week,
        week + 1 < weeks ? "▶" : "·", tab, week + 1 < weeks ? week + 1 : week);
    if (p < 0 || (size_t)p >= cap) return -1;

    const char *app_url = cfg ? cfg->miniapp_url : NULL;
    if (app_url && *app_url) {
        char *esc = json_escape(app_url);
        int w = snprintf(out + p, cap - (size_t)p,
                         ",[{\"text\":\"📅 Mini App\",\"url\":\"%s\"}]",
                         esc ? esc : "");
        free(esc);
        if (w < 0 || (size_t)w >= cap - (size_t)p) return -1;
        p += w;
    }
    int w = snprintf(out + p, cap - (size_t)p, "]}");
    if (w < 0 || (size_t)w >= cap - (size_t)p) return -1;
    return 0;
}

int graph_show(BotService *bot, long long chat_id, const char *tab,
               int week, long long edit_message_id) {
    if (!bot || !bot->cfg) return -1;
    const char *token = bot->cfg->bot_token;

    MonthSchedule months[SCHEDULE_MAX_MONTHS];
    memset(months, 0, sizeof(months));
    int count = month_cache_load(months, SCHEDULE_MAX_MONTHS);
    if (count <= 0) {
        count = schedule_months_from_db(months, SCHEDULE_MAX_MONTHS);
        if (count > 0) fprintf(stderr, "[graph] months <- db: %d\n", count);
    }
    if (count <= 0) {
        telegram_send_text(token, chat_id, "Нет данных по графикам.");
        return -1;
    }

    int tz = bot->tracking ? bot->tracking->tz_offset : 0;
    int year = clock_current_year(tz);
    char cur[16];
    clock_month_tab(tz, cur, sizeof(cur));

    char use[16];
    snprintf(use, sizeof(use), "%s", (tab && *tab) ? tab : cur);

    int idx = month_index_by_tab(months, count, use, year);
    if (idx < 0) {                        /* месяц не найден — текущий/последний */
        idx = month_index_by_tab(months, count, cur, year);
        if (idx < 0) idx = count - 1;
        if (month_numeric_from_label(months[idx].title, year, use, sizeof(use)) != 0)
            snprintf(use, sizeof(use), "%s", cur);
    }

    int mon = 0, myear = 0;
    int days = 0, wd1 = -1;
    if (month_parse(use, &mon, &myear) == 0) {
        days = days_in_month(mon, myear);
        wd1 = sched_weekday(1, mon, myear);
    }
    if (days <= 0 || wd1 < 0) {
        month_schedules_free(months, count);
        telegram_send_text(token, chat_id, "Не удалось разобрать месяц графика.");
        return -1;
    }

    int weeks = sched_month_weeks(days, wd1);
    if (weeks < 1) weeks = 1;

    int today = 0;
    char date[32];
    clock_datetime(tz, date, sizeof(date), NULL, 0);
    int dd = 0, dm = 0, dy = 0;
    if (date_parse(date, &dd, &dm, &dy) == 0 && dm == mon && dy == myear)
        today = dd;

    /* week < 0 — «покажи ту неделю, где сегодня» (так открывается /график) */
    if (week < 0) {
        int slot = (today > 0) ? (today + wd1 - 2) : 0;
        week = slot / 7;
    }
    if (week >= weeks) week = weeks - 1;

    const char *self = bot->cfg->search_name;
    char *cells1[GRAPH_DAYS] = { 0 }, *cells2[GRAPH_DAYS] = { 0 };
    char shift1[64] = "", shift2[64] = "";
    int ncells = 0;
    load_schedule(bot, &months[idx], cells1, cells2, &ncells, shift1, sizeof(shift1),
                  shift2, sizeof(shift2));

    /* «С кем» на каждый день недели: индекс (файл) или БД как фоллбэк. */
    int first = week * 7 - (wd1 - 1) + 1;
    int last = first + 6;
    if (first < 1) first = 1;
    if (last > days) last = days;

    char mates1_store[GRAPH_DAYS][GRAPH_MATES] = {{ 0 }};
    char mates2_store[GRAPH_DAYS][GRAPH_MATES] = {{ 0 }};
    const char *mates1[GRAPH_DAYS] = { 0 }, *mates2[GRAPH_DAYS] = { 0 };
    int db_budget = GRAPH_DB_FALLBACK;
    for (int d = first; d <= last; d++) {
        if (d > ncells) break;
        mates_for(months[idx].title, d, cells1[d - 1], shift1, self, sb_enabled(),
                  &db_budget, mates1_store[d - 1], GRAPH_MATES);
        mates_for(months[idx].title, d, cells2[d - 1], shift2, self, sb_enabled(),
                  &db_budget, mates2_store[d - 1], GRAPH_MATES);
        mates1[d - 1] = mates1_store[d - 1];
        mates2[d - 1] = mates2_store[d - 1];
    }

    SchedShiftRow rows[2];
    memset(rows, 0, sizeof(rows));
    rows[0].shift = shift1;
    rows[0].cells = cells1;
    rows[0].ncells = ncells;
    rows[0].mates = mates1;
    rows[0].nmates = ncells;
    if (shift2[0]) {
        rows[1].shift = shift2;
        rows[1].cells = cells2;
        rows[1].ncells = ncells;
        rows[1].mates = mates2;
        rows[1].nmates = ncells;
    }

    char grid[4096], html[12288];
    int rc = sched_week_table(months[idx].title, week, rows, days, wd1, today,
                              grid, sizeof(grid), &weeks);
    if (rc == 0) {
        /* Под таблицей — сегодняшний день целиком: в колонке «С кем» имена
           обрезаны, а здесь видно всех. */
        StrBuf full;
        sbuf_init(&full);
        sbuf_append(&full, grid);
        if (today >= first && today <= last) {
            const char *c1 = (today - 1 < ncells) ? cells1[today - 1] : "";
            const char *c2 = (today - 1 < ncells) ? cells2[today - 1] : "";
            const char *m1 = (today - 1 < ncells) ? mates1[today - 1] : "";
            const char *m2 = (today - 1 < ncells) ? mates2[today - 1] : "";
            int has1 = c1 && *c1, has2 = c2 && *c2;
            if (!has1 && !has2) {
                sbuf_appendf(&full, "\nСегодня %d-го смены нет.", today);
            } else {
                sbuf_appendf(&full, "\nСегодня %d-го:", today);
                if (has1) {
                    sbuf_appendf(&full, " 1 смена%s%s, каб %s",
                                 shift1[0] ? " " : "", shift1, c1);
                    if (m1 && *m1) sbuf_appendf(&full, " — %s", m1);
                    if (has2) sbuf_append(&full, ";");
                }
                if (has2) {
                    sbuf_appendf(&full, "%s2 смена%s%s, каб %s",
                                 has1 ? " " : " ", shift2[0] ? " " : "", shift2, c2);
                    if (m2 && *m2) sbuf_appendf(&full, " — %s", m2);
                }
            }
        }
        char *text_all = sbuf_take(&full);
        if (!text_all) rc = -1;
        else {
            if (sched_html_escape(text_all, html, sizeof(html)) < 0) rc = -1;
            free(text_all);
        }
    }
    free_row(cells1, GRAPH_DAYS);
    free_row(cells2, GRAPH_DAYS);

    if (rc != 0) {
        month_schedules_free(months, count);
        telegram_send_text(token, chat_id, "Не удалось собрать график.");
        return -1;
    }

    char markup[1024];
    int mk = build_markup(bot->cfg, use, week, weeks, markup, sizeof(markup));
    month_schedules_free(months, count);
    if (mk != 0) {
        telegram_send_text(token, chat_id, "Слишком длинная ссылка Mini App для кнопки.");
        return -1;
    }

    StrBuf msg;
    sbuf_init(&msg);
    sbuf_append(&msg, "<pre>");
    sbuf_append(&msg, html);
    sbuf_append(&msg, "</pre>");
    char *text = sbuf_take(&msg);
    if (!text) return -1;

    int st = 0;
    if (edit_message_id > 0)
        st = telegram_edit_html_markup(token, chat_id, edit_message_id, text, markup);
    /* Не отредактировалось (сообщение старше 48 ч / удалено) — шлём новое. */
    if (edit_message_id <= 0 || st < 200 || st > 299)
        telegram_send_html_markup(token, chat_id, text, markup);

    free(text);
    return 0;
}

int graph_callback(BotService *bot, long long chat_id, const char *cq_id,
                   const char *data, long long message_id) {
    if (!bot || !bot->cfg) return 1;
    if (cq_id) telegram_answer_callback(bot->cfg->bot_token, cq_id, NULL);
    if (!data) return 1;

    char tab[24] = "";
    int week = 0;
    const char *colon = strrchr(data, ':');
    if (colon) {
        size_t n = (size_t)(colon - data);
        if (n >= sizeof(tab)) n = sizeof(tab) - 1;
        memcpy(tab, data, n);
        tab[n] = '\0';
        week = atoi(colon + 1);
    } else {
        snprintf(tab, sizeof(tab), "%s", data);
    }
    graph_show(bot, chat_id, tab, week, message_id);
    return 1;
}
