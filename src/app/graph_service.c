#include "app/graph_service.h"

#include "app/month_cache.h"
#include "app/schedule_service.h"
#include "core/date_time.h"
#include "core/json_text.h"
#include "core/strbuf.h"
#include "domain/schedule.h"
#include "domain/schedule_view.h"
#include "infra/clock.h"
#include "infra/telegram_api.h"
#include "vendor/cJSON.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GRAPH_CELLS   32          /* дней в месяце + запас */
#define GRAPH_ROW_CAP 16384       /* s1/s2: имя, смена, дни, счётчик */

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

/* s1/s2 — формат строки листа: [имя, смена, day1..dayD, счётчик].
 * Поэтому кабинет дня d (1..D) лежит в cells[d]. */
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

static void free_row(char **cells, int n) {
    for (int i = 0; i < n; i++) free(cells[i]);
}

/* Кабинеты по дням: сначала БД (первоисточник правок), затем файловый кэш. */
static void load_cells(const BotService *bot, const MonthSchedule *m, int days,
                       char **cells1, int *n1, char **cells2, int *n2) {
    int c1 = m->shift1_len, c2 = m->shift2_len;
    int n = c1 > c2 ? c1 : c2;
    int sheet_days = n > 3 ? n - 3 : days;

    char total[64] = "";
    if (m->shift1 && c1 > 0 && m->shift1[c1 - 1])
        snprintf(total, sizeof(total), "%s", m->shift1[c1 - 1]);

    char *s1 = malloc(GRAPH_ROW_CAP), *s2 = malloc(GRAPH_ROW_CAP);
    if (s1 && s2 && bot->cfg && bot->cfg->search_name && *bot->cfg->search_name) {
        if (schedule_read_month_from_db(m->title, bot->cfg->search_name,
                                        sheet_days, total,
                                        s1, GRAPH_ROW_CAP, s2, GRAPH_ROW_CAP) == 0) {
            *n1 = parse_row(s1, cells1, GRAPH_CELLS);
            *n2 = parse_row(s2, cells2, GRAPH_CELLS);
        }
    }
    free(s1);
    free(s2);
    if (*n1 > 0) return;

    /* БД недоступна — показываем строки листа из /tmp-кэша. */
    int dim = n > 3 ? n - 3 : days;
    for (int s = 0; s < 2; s++) {
        char **cells = s == 0 ? cells1 : cells2;
        int cnt = 0;
        for (int d = 1; d <= dim && d <= 31; d++)
            cells[cnt++] = strdup(month_schedule_cell(m, s, d + 1));
        if (s == 0) *n1 = cnt;
        else *n2 = cnt;
    }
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
    if (week < 0) week = 0;
    if (week >= weeks) week = weeks - 1;

    int today = 0;
    char date[32];
    clock_datetime(tz, date, sizeof(date), NULL, 0);
    int dd = 0, dm = 0, dy = 0;
    if (date_parse(date, &dd, &dm, &dy) == 0 && dm == mon && dy == myear)
        today = dd;

    char *cells1[GRAPH_CELLS] = { 0 }, *cells2[GRAPH_CELLS] = { 0 };
    int n1 = 0, n2 = 0;
    load_cells(bot, &months[idx], days, cells1, &n1, cells2, &n2);

    char grid[2048], html[6144];
    int rc = sched_week_text(months[idx].title, week, cells1, n1, cells2, n2,
                             days, wd1, today, grid, sizeof(grid),
                             &weeks, NULL, NULL);
    free_row(cells1, n1);
    free_row(cells2, n2);

    if (rc != 0 || sched_html_escape(grid, html, sizeof(html)) < 0) {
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
