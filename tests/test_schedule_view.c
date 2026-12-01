/* tests/test_schedule_view.c — текстовая сетка графика (domain/schedule_view).
 *
 * Проверяем то, что в чате увидеть нельзя: арифметику недель, выравнивание
 * колонок по глифам UTF-8 (а не по байтам), пометку сегодняшнего дня и
 * обрезание длинных названий кабинетов без порчи многобайтовых символов.
 */
#include "domain/schedule_view.h"

#include <stdio.h>
#include <string.h>

static int failures;
static int checks;

#define CHECK(cond, what) do {                                             \
        checks++;                                                          \
        if (cond) printf("OK   %s\n", what);                               \
        else { printf("FAIL %s  (%s:%d)\n", what, __FILE__, __LINE__);     \
               failures++; }                                               \
    } while (0)

/* Глифы UTF-8: байты продолжения (10xxxxxx) не считаются. */
static int glyphs(const char *s) {
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)s; p && *p; p++)
        if ((*p & 0xC0) != 0x80) n++;
    return n;
}

/* Валидность UTF-8: ни одной оборванной последовательности. */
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

/* Длина String без последнего \n (строки сетки, кроме заголовка). */
static int line_glyphs(const char *line, size_t len) {
    char tmp[256];
    if (len >= sizeof(tmp)) len = sizeof(tmp) - 1;
    memcpy(tmp, line, len);
    tmp[len] = '\0';
    return glyphs(tmp);
}

static int all_grid_lines_equal(const char *text, int want_width) {
    const char *p = text;
    int line_no = 0, ok = 1;
    while (p && *p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (line_no > 0 && len > 0 && line_glyphs(p, len) != want_width) ok = 0;
        if (!nl) break;
        p = nl + 1;
        line_no++;
    }
    return ok;
}

static int has_line(const char *text, const char *want) {
    const char *p = text;
    while (p && *p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (strlen(want) == len && memcmp(p, want, len) == 0) return 1;
        if (!nl) break;
        p = nl + 1;
    }
    return 0;
}


static size_t utf8_step(const char *p) {
    const unsigned char *u = (const unsigned char *)p;
    if (*u >= 0xF0) return 4;
    if (*u >= 0xE0) return 3;
    if (*u >= 0xC0) return 2;
    return 1;
}

/* Строка number из текста (0 — заголовок). */
static int line_at(const char *text, int number, char *out, size_t cap) {
    const char *p = text;
    for (int i = 0; i < number; i++) {
        const char *nl = p ? strchr(p, '\n') : NULL;
        if (!nl) return -1;
        p = nl + 1;
    }
    if (!p) return -1;
    const char *nl = strchr(p, '\n');
    size_t len = nl ? (size_t)(nl - p) : strlen(p);
    if (len + 1 > cap) return -1;
    memcpy(out, p, len);
    out[len] = '\0';
    return 0;
}

/* Срез колонки col (0..6) из строки сетки: 8 глифов подписи + по 3 на день. */
static int col_slice(const char *line, int col, char *out, size_t cap) {
    const char *p = line;
    int g = 0, want_from = 8 + col * 3, want_to = want_from + 3;
    while (*p && g < want_from) { p += utf8_step(p); g++; }
    size_t o = 0;
    while (*p && g < want_to) {
        size_t len = utf8_step(p);
        if (o + len + 1 > cap) return -1;
        memcpy(out + o, p, len);
        o += len;
        p += len;
        g++;
    }
    out[o] = '\0';
    return 0;
}

/* Убирает пробелы по краям. */
static void trim(char *s) {
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ') s[--n] = '\0';
    size_t i = 0;
    while (s[i] == ' ') i++;
    if (i) memmove(s, s + i, strlen(s + i) + 1);
}

/* Проверка: в строке line номер col стоит value. */
static int col_is(const char *text, int line_no, int col, const char *value) {
    char line[256], cell[64];
    if (line_at(text, line_no, line, sizeof(line)) != 0) return 0;
    if (col_slice(line, col, cell, sizeof(cell)) != 0) return 0;
    trim(cell);
    return strcmp(cell, value) == 0;
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);

    /* ---------- день недели ---------- */
    CHECK(sched_weekday(1, 10, 2026) == 4, "1 октября 2026 — четверг");
    CHECK(sched_weekday(1, 11, 2026) == 7, "1 ноября 2026 — воскресенье");
    CHECK(sched_weekday(1, 3, 2026) == 7, "1 марта 2026 — воскресенье");
    CHECK(sched_weekday(29, 2, 2024) == 4, "29 февраля 2024 — четверг");
    CHECK(sched_weekday(1, 1, 2000) == 6, "1 января 2000 — суббота");
    CHECK(sched_weekday(1, 13, 2026) == -1, "месяц 13 — ошибка");
    CHECK(sched_weekday(0, 10, 2026) == -1, "день 0 — ошибка");

    /* ---------- число недель ---------- */
    CHECK(sched_month_weeks(31, 4) == 5, "31 день с четверга — 5 недель");
    CHECK(sched_month_weeks(28, 1) == 4, "28 дней с понедельника — 4 недели");
    CHECK(sched_month_weeks(30, 7) == 6, "30 дней с воскресенья — 6 недель");
    CHECK(sched_month_weeks(31, 7) == 6, "31 день с воскресенья — 6 недель");
    CHECK(sched_month_weeks(31, 6) == 6, "31 день с субботы — 6 недель");
    CHECK(sched_month_weeks(0, 1) == -1, "0 дней — ошибка");

    /* ---------- раскладка: октябрь 2026, первая неделя ---------- */
    char *c1[32] = { 0 }, *c2[32] = { 0 };
    char v1[] = "12", v2[] = "8", v3[] = "12", v4[] = "12";
    c1[0] = v1;            /* 1-е — кабинет 12 */
    c2[1] = v2;            /* 2-е — вечерняя смена, кабинет 8 */
    c1[2] = v3;            /* 3-е — 12 */
    c2[3] = v4;            /* 4-е — 12 */

    char out[2048];
    int weeks = 0, first = 0, last = 0;
    int rc = sched_week_text("Октябрь 2026", 0, c1, 31, c2, 31, 31, 4, 0,
                             out, sizeof(out), &weeks, &first, &last);
    CHECK(rc == 0, "первая неделя октября собрана");
    CHECK(weeks == 5, "всего недель 5");
    CHECK(first == 1 && last == 4, "границы первой недели: 1..4");
    CHECK(strstr(out, "неделя 1 из 5") != NULL, "в заголовке номер недели");
    /* колонки: 0..2 — до 1-го числа, 3..6 — дни 1..4 */
    CHECK(col_is(out, 1, 0, "") && col_is(out, 1, 2, ""), "колонки вне месяца пустые");
    CHECK(col_is(out, 1, 3, "чт") && col_is(out, 1, 6, "вс"), "дни недели над своими днями");
    CHECK(col_is(out, 2, 3, "1") && col_is(out, 2, 4, "2") &&
          col_is(out, 2, 5, "3") && col_is(out, 2, 6, "4"), "числа месяца в колонках 4..7");
    CHECK(col_is(out, 3, 3, "12") && col_is(out, 3, 4, "·") &&
          col_is(out, 3, 5, "12") && col_is(out, 3, 6, "·"), "первая смена по дням");
    CHECK(col_is(out, 4, 3, "·") && col_is(out, 4, 4, "8") &&
          col_is(out, 4, 5, "·") && col_is(out, 4, 6, "12"), "вторая смена по дням");
    CHECK(all_grid_lines_equal(out, 29), "все строки сетки ровно 29 глифов");
    CHECK(utf8_valid(out), "результат — валидный UTF-8");

    /* ---------- пометка «сегодня» ---------- */
    rc = sched_week_text("Октябрь 2026", 0, c1, 31, c2, 31, 31, 4, 3,
                         out, sizeof(out), NULL, NULL, NULL);
    CHECK(rc == 0 && col_is(out, 2, 5, "3*"), "сегодняшний день помечен звёздочкой");
    CHECK(!col_is(out, 2, 3, "1*") && !col_is(out, 2, 4, "2*"), "другие дни не помечены");

    /* ---------- длинный кабинет: обрезаем по глифам, не по байтам ---------- */
    char long_cab[] = "Кабинет-12";
    char *c1b[32] = { 0 };
    c1b[0] = long_cab;
    rc = sched_week_text("Октябрь 2026", 0, c1b, 31, NULL, 0, 31, 4, 0,
                         out, sizeof(out), NULL, NULL, NULL);
    CHECK(rc == 0, "месяц без второй смены собран");
    CHECK(strstr(out, "Каб") != NULL && strstr(out, "Кабинет") == NULL,
          "длинное название обрезано до 3 глифов");
    CHECK(utf8_valid(out), "обрезание не сломало UTF-8");
    CHECK(all_grid_lines_equal(out, 29), "выравнивание сохранилось после обрезания");

    /* ---------- вторая смена отсутствует целиком ---------- */
    rc = sched_week_text("Октябрь 2026", 1, c1, 31, NULL, 0, 31, 4, 0,
                         out, sizeof(out), NULL, NULL, NULL);
    CHECK(rc == 0 && strstr(out, "2 смена") != NULL, "строка второй смены есть всегда");

    /* ---------- последняя неделя месяца ---------- */
    rc = sched_week_text("Октябрь 2026", 4, c1, 31, c2, 31, 31, 4, 0,
                         out, sizeof(out), &weeks, &first, &last);
    CHECK(rc == 0, "последняя неделя собрана");
    CHECK(first == 26 && last == 31, "границы последней недели: 26..31");
    CHECK(all_grid_lines_equal(out, 29), "последняя неделя выровнена");

    /* ---------- ошибки аргументов ---------- */
    CHECK(sched_week_text("X", 5, c1, 31, c2, 31, 31, 4, 0, out, sizeof(out),
                          NULL, NULL, NULL) == -1, "неделя за диапазоном — ошибка");
    CHECK(sched_week_text("X", -1, c1, 31, c2, 31, 31, 4, 0, out, sizeof(out),
                          NULL, NULL, NULL) == -1, "отрицательная неделя — ошибка");
    CHECK(sched_week_text("X", 0, c1, 31, c2, 31, 0, 4, 0, out, sizeof(out),
                          NULL, NULL, NULL) == -1, "0 дней — ошибка");
    CHECK(sched_week_text("X", 0, c1, 31, c2, 31, 31, 0, 0, out, sizeof(out),
                          NULL, NULL, NULL) == -1, "день недели 0 — ошибка");
    CHECK(sched_week_text("X", 0, c1, 31, c2, 31, 31, 4, 0, out, 32,
                          NULL, NULL, NULL) == -1, "маленький буфер — ошибка");

    /* ---------- экранирование для HTML ---------- */
    char esc[128];
    CHECK(sched_html_escape("<b>&</b>", esc, sizeof(esc)) >= 0 &&
          strcmp(esc, "&lt;b&gt;&amp;&lt;/b&gt;") == 0, "&, <, > экранируются");
    CHECK(sched_html_escape("Кабинет 12", esc, sizeof(esc)) >= 0 &&
          strcmp(esc, "Кабинет 12") == 0, "обычный текст не меняется");
    CHECK(sched_html_escape("<", esc, 4) == -1, "маленький буфер экранирования — ошибка");

    /* ---------- образец для глаз ---------- */
    sched_week_text("Октябрь 2026", 0, c1, 31, c2, 31, 31, 4, 3,
                    out, sizeof(out), NULL, NULL, NULL);
    printf("\n--- как это выглядит в чате ---\n%s---\n", out);

    printf("\n%s (%d проверок, ошибок %d)\n",
           failures ? "TESTS FAILED" : "ALL TESTS PASSED", checks, failures);
    return failures ? 1 : 0;
}
