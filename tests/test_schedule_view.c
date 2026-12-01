/* tests/test_schedule_view.c — таблица графика для чата (domain/schedule_view).
 *
 * Проверяем то, что в чате увидеть нельзя: арифметику недель, рамку и
 * выравнивание колонок по глифам UTF-8 (а не по байтам), пометку сегодняшнего
 * дня, «с кем работаем» и обрезание длинных имён без порчи многобайтовых
 * символов.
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

/* Ширина таблицы при текущих константах: рамка + отступы. */
#define TABLE_W (SCHED_VIEW_DAY_W + SCHED_VIEW_CAB_W + SCHED_VIEW_KTO_W + 10)

/* Глифы UTF-8: байты продолжения (10xxxxxx) не считаются. */
static int glyphs(const char *s) {
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)s; p && *p; p++)
        if ((*p & 0xC0) != 0x80) n++;
    return n;
}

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

static size_t utf8_step(const char *p) {
    const unsigned char *u = (const unsigned char *)p;
    if (*u >= 0xF0) return 4;
    if (*u >= 0xE0) return 3;
    if (*u >= 0xC0) return 2;
    return 1;
}

/* Срез строки по глифам [from, from+width). */
static void slice(const char *line, int from, int width, char *out, size_t cap) {
    const char *p = line;
    int g = 0;
    while (*p && g < from) { p += utf8_step(p); g++; }
    size_t o = 0;
    while (*p && g < from + width) {
        size_t len = utf8_step(p);
        if (o + len + 1 > cap) break;
        memcpy(out + o, p, len);
        o += len;
        p += len;
        g++;
    }
    out[o] = '\0';
}

static void trim(char *s) {
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ') s[--n] = '\0';
    size_t i = 0;
    while (s[i] == ' ') i++;
    if (i) memmove(s, s + i, strlen(s + i) + 1);
}

/* Строки таблицы — те, что начинаются с «|» или «+». */
static int table_lines_ok(const char *text) {
    const char *p = text;
    while (p && *p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len && (p[0] == '|' || p[0] == '+')) {
            char tmp[512];
            if (len >= sizeof(tmp)) len = sizeof(tmp) - 1;
            memcpy(tmp, p, len);
            tmp[len] = '\0';
            if (glyphs(tmp) != TABLE_W) return 0;
        }
        if (!nl) break;
        p = nl + 1;
    }
    return 1;
}

/* Число линий-разделителей (строк, начинающихся с «+»). */
static int border_count(const char *text) {
    int n = 0;
    const char *p = text;
    while (p && *p) {
        if (*p == '+') n++;
        const char *nl = strchr(p, '\n');
        if (!nl) break;
        p = nl + 1;
    }
    return n;
}

/* Между днями есть разделитель: после каждой строки дня идёт «+---…». */
static int separator_between_days(const char *text) {
    const char *p = text;
    int in_day = 0, sep_after_day = 0;
    while (p && *p) {
        const char *nl = strchr(p, '\n');
        if (*p == '|' && p[1] == ' ' && p[9] != ' ' && p[9] != '\0') in_day = 1;  /* день в 1-й колонке */
        else if (*p == '+' && in_day) { sep_after_day = 1; in_day = 0; }
        if (!nl) break;
        p = nl + 1;
    }
    return sep_after_day;
}

/* Строка таблицы с данными номер n (0 — шапка, 1 — первая строка данных). */
static int data_line(const char *text, int n, char *out, size_t cap) {
    const char *p = text;
    int seen = 0;
    while (p && *p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len && p[0] == '|') {
            if (seen == n) {
                if (len + 1 > cap) return -1;
                memcpy(out, p, len);
                out[len] = '\0';
                return 0;
            }
            seen++;
        }
        if (!nl) break;
        p = nl + 1;
    }
    return -1;
}

/* Значение колонки: 0 — день, 1 — кабинет, 2 — «с кем». */
static int col_of(const char *line, int col, char *out, size_t cap) {
    static const int from[3] = { 2, 11, 20 };
    static const int width[3] = { SCHED_VIEW_DAY_W, SCHED_VIEW_CAB_W, SCHED_VIEW_KTO_W };
    if (col < 0 || col > 2) return -1;
    slice(line, from[col], width[col], out, cap);
    trim(out);
    return 0;
}

static int cell_is(const char *text, int row, int col, const char *want) {
    char line[512], v[64];
    if (data_line(text, row, line, sizeof(line)) != 0) return 0;
    if (col_of(line, col, v, sizeof(v)) != 0) return 0;
    return strcmp(v, want) == 0;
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

    /* ---------- таблица: октябрь 2026, первая неделя ---------- */
    char *c1[31] = { 0 }, *c2[31] = { 0 };
    const char *m1[31] = { 0 }, *m2[31] = { 0 };
    char cab12[] = "12", cab8[] = "8", mateA[] = "Иванова А.", mateB[] = "Кузнецов П.";
    c1[0] = cab12;  m1[0] = mateA;     /* 1-е: 1 смена, каб 12, Иванова */
    c2[1] = cab8;   m2[1] = mateB;     /* 2-е: 2 смена, каб 8,  Кузнецов */
    c1[2] = cab8;                      /* 3-е: 1 смена, каб 8, один */
    c1[3] = cab12;                     /* 4-е: 1 смена, каб 12, один */

    SchedShiftRow rows[2];
    memset(rows, 0, sizeof(rows));
    rows[0].shift = "8:00-14:00";
    rows[0].cells = c1; rows[0].ncells = 31;
    rows[0].mates = m1; rows[0].nmates = 31;
    rows[1].shift = "14:00-20:00";
    rows[1].cells = c2; rows[1].ncells = 31;
    rows[1].mates = m2; rows[1].nmates = 31;

    char out[4096];
    int weeks = 0;
    int rc = sched_week_table("Октябрь 2026", 0, rows, 31, 4, 0, out, sizeof(out), &weeks);
    CHECK(rc == 0, "первая неделя собрана");
    CHECK(weeks == 5, "всего недель 5");
    CHECK(strstr(out, "неделя 1 из 5") != NULL, "в заголовке номер недели");
    CHECK(table_lines_ok(out), "все строки таблицы одной ширины (33 глифа)");
    CHECK(utf8_valid(out), "результат — валидный UTF-8");
    CHECK(strstr(out, "1:каб / 2:каб") != NULL, "легенда «1:каб / 2:каб» под таблицей");
    CHECK(border_count(out) == 6, "разделители: верх, шапка и 4 дня");
    CHECK(separator_between_days(out), "между днями есть линия «+---…+»");

    /* Вторая смена в месяце есть — значит в день со сменой печатаются ОБЕ
       строки, даже если вечерней смены нет: «2:·», а не пропавшая строка. */
    CHECK(cell_is(out, 0, 0, "День") && cell_is(out, 0, 1, "Каб") &&
          cell_is(out, 0, 2, "С кем"), "шапка: День / Каб / С кем");
    CHECK(cell_is(out, 1, 0, "чт 1") && cell_is(out, 1, 1, "1:12") &&
          cell_is(out, 1, 2, "Иванова А."), "день 1: смена 1, каб 12, напарник");
    CHECK(cell_is(out, 2, 0, "") && cell_is(out, 2, 1, "2:·") &&
          cell_is(out, 2, 2, "—"), "день 1: вторая смена не поставлена — «2:·»");
    CHECK(cell_is(out, 3, 0, "пт 2") && cell_is(out, 3, 1, "1:·"), "день 2: утренней нет — «1:·»");
    CHECK(cell_is(out, 4, 0, "") && cell_is(out, 4, 1, "2:8") &&
          cell_is(out, 4, 2, "Кузнецов П."), "день 2: вечерняя смена, каб 8");
    CHECK(cell_is(out, 5, 0, "сб 3") && cell_is(out, 5, 1, "1:8") &&
          cell_is(out, 5, 2, "—"), "день 3: смена 1 без напарника");
    CHECK(cell_is(out, 7, 0, "вс 4") && cell_is(out, 7, 1, "1:12"), "день 4");
    CHECK(cell_is(out, 9, 0, "пн 5") == 0, "после 4-го числа идут следующие дни");

    /* ---------- дни недели совпадают с календарём ----------
     * Регрессия: колонка подписывалась на день позже — «1 декабря 2026»
     * (вторник) показывалось как «ср 1». Даты сверены с календарём. */
    {
        SchedShiftRow one[2];
        memset(one, 0, sizeof(one));
        rc = sched_week_table("Декабрь 2026", 0, one, 31, 2, 0, out, sizeof(out), NULL);
        CHECK(rc == 0, "декабрь 2026 собран (1-е — вторник)");
        CHECK(cell_is(out, 1, 0, "вт 1"), "1 декабря 2026 — вторник");
        CHECK(cell_is(out, 2, 0, "ср 2"), "2 декабря 2026 — среда");
        CHECK(cell_is(out, 3, 0, "чт 3"), "3 декабря 2026 — четверг");
        CHECK(cell_is(out, 6, 0, "вс 6"), "6 декабря 2026 — воскресенье");
        CHECK(table_lines_ok(out), "ширина не поехала");
    }

    /* ---------- пометка «сегодня» и выходной ---------- */
    rc = sched_week_table("Октябрь 2026", 0, rows, 31, 4, 3, out, sizeof(out), NULL);
    CHECK(rc == 0 && cell_is(out, 5, 0, "сб 3*"), "сегодняшний день помечен звёздочкой");
    rc = sched_week_table("Октябрь 2026", 1, rows, 31, 4, 0, out, sizeof(out), NULL);
    CHECK(rc == 0 && cell_is(out, 1, 0, "пн 5") && cell_is(out, 1, 1, "·") &&
          cell_is(out, 1, 2, "—"), "день без смен: «·» и прочерк, одна строка");
    CHECK(cell_is(out, 2, 0, "вт 6"), "следующий день идёт сразу за выходным");

    /* ---------- две смены в один день ---------- */
    char *c1b[31] = { 0 }, *c2b[31] = { 0 };
    c1b[4] = cab12;    /* 5-е: 1 смена 12 */
    c2b[4] = cab8;     /* 5-е: 2 смена 8  */
    rows[0].cells = c1b;
    rows[1].cells = c2b;
    rc = sched_week_table("Октябрь 2026", 1, rows, 31, 4, 0, out, sizeof(out), NULL);
    CHECK(rc == 0, "неделя с двумя сменами собрана");
    CHECK(cell_is(out, 1, 0, "пн 5") && cell_is(out, 1, 1, "1:12"), "5-е, смена 1");
    CHECK(cell_is(out, 2, 0, "") && cell_is(out, 2, 1, "2:8"), "5-е, смена 2 — день не дублируется");
    CHECK(table_lines_ok(out), "две смены не ломают ширину");
    CHECK(border_count(out) == 9, "разделители: 7 дней + верх + шапка");

    /* ---------- обрезание длинного имени ---------- */
    char long_mate[] = "Оченьдлиннаяфамилия Имя";
    const char *m3[31] = { 0 };
    m3[0] = long_mate;
    rows[0].cells = c1; rows[0].mates = m3;
    rows[1].cells = c2; rows[1].mates = m2;
    rc = sched_week_table("Октябрь 2026", 0, rows, 31, 4, 0, out, sizeof(out), NULL);
    CHECK(rc == 0, "длинное имя не ломает таблицу");
    CHECK(strstr(out, "…") != NULL, "длинное имя обрезано с многоточием");
    CHECK(utf8_valid(out), "обрезание не сломало UTF-8");
    CHECK(table_lines_ok(out), "ширина сохранилась после обрезания");

    /* ---------- одна смена в месяце (второй строки нет) ---------- */
    rows[1].cells = NULL;
    rows[1].mates = NULL;
    rows[0].cells = c1;
    rows[0].mates = m1;
    rc = sched_week_table("Октябрь 2026", 0, rows, 31, 4, 0, out, sizeof(out), NULL);
    CHECK(rc == 0 && table_lines_ok(out), "месяц с одной сменой собирается");
    CHECK(cell_is(out, 1, 1, "1:12") && cell_is(out, 2, 0, "пт 2"),
          "при одной смене каждая строка — свой день");

    /* ---------- ошибки аргументов ---------- */
    CHECK(sched_week_table("X", 5, rows, 31, 4, 0, out, sizeof(out), NULL) == -1,
          "неделя за диапазоном — ошибка");
    CHECK(sched_week_table("X", -1, rows, 31, 4, 0, out, sizeof(out), NULL) == -1,
          "отрицательная неделя — ошибка");
    CHECK(sched_week_table("X", 0, rows, 0, 4, 0, out, sizeof(out), NULL) == -1,
          "0 дней — ошибка");
    CHECK(sched_week_table("X", 0, rows, 31, 0, 0, out, sizeof(out), NULL) == -1,
          "день недели 0 — ошибка");
    CHECK(sched_week_table("X", 0, rows, 31, 4, 0, out, 64, NULL) == -1,
          "маленький буфер — ошибка");

    /* ---------- экранирование для HTML ---------- */
    char esc[128];
    CHECK(sched_html_escape("<b>&</b>", esc, sizeof(esc)) >= 0 &&
          strcmp(esc, "&lt;b&gt;&amp;&lt;/b&gt;") == 0, "&, <, > экранируются");
    CHECK(sched_html_escape("Кабинет 12", esc, sizeof(esc)) >= 0 &&
          strcmp(esc, "Кабинет 12") == 0, "обычный текст не меняется");
    CHECK(sched_html_escape("<", esc, 4) == -1, "маленький буфер экранирования — ошибка");

    /* ---------- образец для глаз ---------- */
    rows[0].cells = c1; rows[0].mates = m1;
    rows[1].cells = c2; rows[1].mates = m2;
    sched_week_table("Октябрь 2026", 0, rows, 31, 4, 3, out, sizeof(out), NULL);
    printf("\n--- как это выглядит в чате ---\n%s\n---\n", out);

    printf("\n%s (%d проверок, ошибок %d)\n",
           failures ? "TESTS FAILED" : "ALL TESTS PASSED", checks, failures);
    return failures ? 1 : 0;
}
