#include "domain/schedule_view.h"

#include "core/strbuf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const WEEKDAY[7] = { "пн", "вт", "ср", "чт", "пт", "сб", "вс" };

int sched_weekday(int day, int mon, int year) {
    if (day < 1 || day > 31 || mon < 1 || mon > 12) return -1;
    /* Sakamoto: 0 — воскресенье … 6 — суббота. */
    static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    int y = year;
    if (mon < 3) y -= 1;
    int sun0 = (y + y / 4 - y / 100 + y / 400 + t[mon - 1] + day) % 7;
    if (sun0 < 0) sun0 += 7;
    return ((sun0 + 6) % 7) + 1;   /* 1 = понедельник */
}

int sched_month_weeks(int days, int weekday_of_first) {
    if (days < 1 || days > SCHED_VIEW_MAX_DAYS) return -1;
    if (weekday_of_first < 1 || weekday_of_first > 7) return -1;
    int slots = (weekday_of_first - 1) + days;
    return (slots + 6) / 7;
}

/* Число глифов UTF-8 (байты продолжения не считаются). */
static int glyphs(const char *s) {
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)s; p && *p; p++)
        if ((*p & 0xC0) != 0x80) n++;
    return n;
}

/* Копия не длиннее max_glyphs глифов; многобайтовые последовательности
 * не рвутся. Возвращает длину копии в байтах. */
static size_t cut_glyphs(const char *s, int max_glyphs, char *out, size_t cap) {
    size_t o = 0;
    int g = 0;
    if (!s || cap == 0) { if (cap) out[0] = '\0'; return 0; }
    for (const unsigned char *p = (const unsigned char *)s; *p && g < max_glyphs; ) {
        size_t len = 1;
        if (*p >= 0xF0) len = 4;
        else if (*p >= 0xE0) len = 3;
        else if (*p >= 0xC0) len = 2;
        size_t have = 0;
        while (have < len && p[have]) have++;
        if (o + have + 1 > cap) break;
        memcpy(out + o, p, have);
        o += have;
        p += have;
        g++;
    }
    out[o] = '\0';
    return o;
}

/* Значение в колонку ровно width глифов: длинное обрезается с «…». */
static void cell(StrBuf *sb, const char *value, int width) {
    char tmp[128];
    cut_glyphs(value ? value : "", width, tmp, sizeof(tmp));
    if (glyphs(value ? value : "") > width) {
        /* оставляем место под многоточие */
        cut_glyphs(value, width - 1, tmp, sizeof(tmp));
        size_t n = strlen(tmp);
        if (n + 3 < sizeof(tmp)) memcpy(tmp + n, "…", 3);   /* «…» = 3 байта */
        tmp[n + 3] = '\0';
    }
    int pad = width - glyphs(tmp);
    if (pad < 0) pad = 0;
    sbuf_append(sb, tmp);
    for (int i = 0; i < pad; i++) sbuf_append(sb, " ");
}

static void border(StrBuf *sb) {
    sbuf_append(sb, "+");
    for (int i = 0; i < SCHED_VIEW_DAY_W + 2; i++) sbuf_append(sb, "-");
    sbuf_append(sb, "+");
    for (int i = 0; i < SCHED_VIEW_CAB_W + 2; i++) sbuf_append(sb, "-");
    sbuf_append(sb, "+");
    for (int i = 0; i < SCHED_VIEW_KTO_W + 2; i++) sbuf_append(sb, "-");
    sbuf_append(&*sb, "+\n");
}

static void row_open(StrBuf *sb) { sbuf_append(sb, "| "); }
static void row_sep(StrBuf *sb) { sbuf_append(sb, " | "); }
static void row_close(StrBuf *sb) { sbuf_append(sb, " |\n"); }

/* «1:К1.1»; если смены в этот день нет — «2:·» (when_no=1) либо просто «·». */
static void cab_cell(StrBuf *sb, int shift_no, const char *cabinet, int when_no) {
    char buf[64];
    if (cabinet && *cabinet) snprintf(buf, sizeof(buf), "%d:%s", shift_no, cabinet);
    else if (when_no) snprintf(buf, sizeof(buf), "%d:·", shift_no);
    else snprintf(buf, sizeof(buf), "·");
    cell(sb, buf, SCHED_VIEW_CAB_W);
}

int sched_week_table(const char *title, int week,
                     const SchedShiftRow rows[2],
                     int days, int weekday_of_first, int today,
                     char *out, size_t cap, int *weeks_out) {
    if (!out || cap < 128) return -1;
    out[0] = '\0';
    if (days < 1 || days > SCHED_VIEW_MAX_DAYS) return -1;
    if (weekday_of_first < 1 || weekday_of_first > 7) return -1;

    int weeks = sched_month_weeks(days, weekday_of_first);
    if (weeks < 0 || week < 0 || week >= weeks) return -1;

    int first = week * 7 - (weekday_of_first - 1) + 1;   /* день в 1-й колонке */
    int last = first + 6;
    if (first < 1) first = 1;
    if (last > days) last = days;

    StrBuf sb;
    sbuf_init(&sb);

    sbuf_appendf(&sb, "%s · неделя %d из %d\n", (title && *title) ? title : "Месяц",
                 week + 1, weeks);
    border(&sb);

    /* шапка */
    row_open(&sb);
    cell(&sb, "День", SCHED_VIEW_DAY_W);
    row_sep(&sb);
    cell(&sb, "Каб", SCHED_VIEW_CAB_W);
    row_sep(&sb);
    cell(&sb, "С кем", SCHED_VIEW_KTO_W);
    row_close(&sb);
    border(&sb);

    /* Если в месяце есть вторая смена, в день со сменой печатаем ОБЕ строки:
       иначе непонятно, то ли вечерней смены нет, то ли строка потерялась.
       Полностью пустой день остаётся одной строкой. */
    int two_shifts = (rows[1].cells != NULL);

    for (int day = first; day <= last; day++) {
        /* 0 = понедельник: weekday_of_first — это 1..7, поэтому сначала
           вычитаем единицу, иначе «1 октября (чт)» подписывался как «пт» */
        int day_wd = (weekday_of_first - 1 + day - 1) % 7;
        char day_name[24];
        snprintf(day_name, sizeof(day_name), "%s %d%s", WEEKDAY[day_wd], day,
                 (day == today) ? "*" : "");

        int has[2] = { 0, 0 };
        for (int s = 0; s < 2; s++) {
            const SchedShiftRow *r = &rows[s];
            const char *cab = (r->cells && day - 1 < r->ncells) ? r->cells[day - 1] : "";
            const char *mate = (r->mates && day - 1 < r->nmates) ? r->mates[day - 1] : "";
            has[s] = (cab && *cab) || (mate && *mate);
        }

        if (!has[0] && !has[1]) {          /* выходной */
            row_open(&sb);
            cell(&sb, day_name, SCHED_VIEW_DAY_W);
            row_sep(&sb);
            cab_cell(&sb, 1, "", 0);
            row_sep(&sb);
            cell(&sb, "—", SCHED_VIEW_KTO_W);
            row_close(&sb);
            border(&sb);          /* разделитель между днями */
            continue;
        }

        int lines = two_shifts ? 2 : 1;
        int first_row = 1;
        for (int s = 0; s < lines; s++) {
            const SchedShiftRow *r = &rows[s];
            const char *cab = (r->cells && day - 1 < r->ncells) ? r->cells[day - 1] : "";
            const char *mate = (r->mates && day - 1 < r->nmates) ? r->mates[day - 1] : "";
            row_open(&sb);
            cell(&sb, first_row ? day_name : "", SCHED_VIEW_DAY_W);
            row_sep(&sb);
            cab_cell(&sb, s + 1, cab, two_shifts);
            row_sep(&sb);
            cell(&sb, (mate && *mate) ? mate : "—", SCHED_VIEW_KTO_W);
            row_close(&sb);
            first_row = 0;
        }
        border(&sb);              /* разделитель между днями */
    }
    sbuf_append(&sb, "1:каб / 2:каб — смена, · — смены нет, * — сегодня");

    if (weeks_out) *weeks_out = weeks;

    char *text = sbuf_take(&sb);
    if (!text) return -1;
    if (strlen(text) + 1 > cap) {
        free(text);
        return -1;
    }
    memcpy(out, text, strlen(text) + 1);
    free(text);
    return 0;
}

int sched_html_escape(const char *in, char *out, size_t cap) {
    if (!out || cap == 0) return -1;
    out[0] = '\0';
    if (!in) return 0;
    size_t o = 0;
    for (const char *p = in; *p; p++) {
        const char *rep = NULL;
        switch (*p) {
        case '&': rep = "&amp;"; break;
        case '<': rep = "&lt;"; break;
        case '>': rep = "&gt;"; break;
        default: break;
        }
        if (rep) {
            size_t len = strlen(rep);
            if (o + len + 1 > cap) return -1;
            memcpy(out + o, rep, len);
            o += len;
        } else {
            if (o + 2 > cap) return -1;
            out[o++] = *p;
        }
    }
    out[o] = '\0';
    return (int)o;
}
