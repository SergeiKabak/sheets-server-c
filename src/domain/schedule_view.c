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

/* Колонка ровно width глифов: значение обрезается и добивается пробелами. */
static void column(StrBuf *sb, const char *value, int width, int left) {
    char tmp[64];
    cut_glyphs(value ? value : "", width, tmp, sizeof(tmp));
    int pad = width - glyphs(tmp);
    if (pad < 0) pad = 0;
    if (left) {
        sbuf_append(sb, tmp);
        for (int i = 0; i < pad; i++) sbuf_append(sb, " ");
    } else {
        for (int i = 0; i < pad; i++) sbuf_append(sb, " ");
        sbuf_append(sb, tmp);
    }
}

int sched_week_text(const char *title, int week,
                    char *const *cells1, int n1,
                    char *const *cells2, int n2,
                    int days, int weekday_of_first, int today,
                    char *out, size_t cap,
                    int *weeks_out, int *first_day_out, int *last_day_out) {
    if (!out || cap < 64) return -1;
    out[0] = '\0';
    if (days < 1 || days > SCHED_VIEW_MAX_DAYS) return -1;
    if (weekday_of_first < 1 || weekday_of_first > 7) return -1;

    int weeks = sched_month_weeks(days, weekday_of_first);
    if (weeks < 0 || week < 0 || week >= weeks) return -1;

    int first = week * 7 - (weekday_of_first - 1) + 1;   /* день в 1-й колонке */
    int last = first + 6;

    StrBuf sb;
    sbuf_init(&sb);

    sbuf_appendf(&sb, "%s · неделя %d из %d\n", (title && *title) ? title : "Месяц",
                 week + 1, weeks);

    /* строка дней недели: у колонок вне месяца имени нет — иначе первая
       неделя выглядит так, будто месяц начинается с понедельника */
    column(&sb, "", SCHED_VIEW_LABEL, 1);
    for (int i = 0; i < 7; i++) {
        int day = first + i;
        int in_month = (day >= 1 && day <= days);
        column(&sb, in_month ? WEEKDAY[i] : "", SCHED_VIEW_CELL, 0);
    }
    sbuf_append(&sb, "\n");

    /* строка чисел месяца; сегодняшний день помечен «*» */
    column(&sb, "", SCHED_VIEW_LABEL, 1);
    for (int i = 0; i < 7; i++) {
        int day = first + i;
        if (day < 1 || day > days) {
            column(&sb, "", SCHED_VIEW_CELL, 0);
        } else {
            char num[16];
            snprintf(num, sizeof(num), (day == today) ? "%d*" : "%d", day);
            column(&sb, num, SCHED_VIEW_CELL, 0);
        }
    }
    sbuf_append(&sb, "\n");

    /* две смены: пустая ячейка месяца — пробелы, день без смены — «·» */
    for (int s = 0; s < 2; s++) {
        char *const *cells = s == 0 ? cells1 : cells2;
        int n = s == 0 ? n1 : n2;
        column(&sb, s == 0 ? "1 смена" : "2 смена", SCHED_VIEW_LABEL, 1);
        for (int i = 0; i < 7; i++) {
            int day = first + i;
            if (day < 1 || day > days) {
                column(&sb, "", SCHED_VIEW_CELL, 0);
                continue;
            }
            const char *v = (cells && day - 1 < n && cells[day - 1]) ? cells[day - 1] : "";
            column(&sb, (*v) ? v : "·", SCHED_VIEW_CELL, 0);
        }
        if (s == 0) sbuf_append(&sb, "\n");
    }

    if (weeks_out) *weeks_out = weeks;
    if (first_day_out) *first_day_out = first < 1 ? 1 : first;
    if (last_day_out) *last_day_out = last > days ? days : last;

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
