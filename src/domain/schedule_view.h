/* domain/schedule_view.h — таблица графика для Telegram (<pre>).
 *
 * Чистые функции без сети и файлов: на входе «кабинет и напарники на каждый
 * день месяца», на выходе — готовая таблица с рамкой. Поэтому раскладка
 * проверяется в make test-view, а не глазами в чате.
 *
 * Почему по неделям: в <pre> на телефоне влезает ~30–34 глифа, а месяц —
 * это до 31 колонки. Неделя укладывается в таблицу шириной 30 глифов.
 *
 * Ширина считается по глифам UTF-8 (кириллица = 1 глиф), обрезание — по
 * глифам, а не по байтам: иначе «Иванова» превратится в мусор.
 */
#ifndef SHEETS_DOMAIN_SCHEDULE_VIEW_H
#define SHEETS_DOMAIN_SCHEDULE_VIEW_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SCHED_VIEW_MAX_DAYS  31
#define SCHED_VIEW_MAX_WEEKS 6

/* Ширины колонок (глифов, без рамки и отступов). */
#define SCHED_VIEW_DAY_W 6   /* «пн 15*»  */
#define SCHED_VIEW_CAB_W 6   /* «1:К1.2»  */
#define SCHED_VIEW_KTO_W 11  /* «Есаулова А.» */

/* Одна смена сотрудника: кабинеты и напарники по дням месяца
 * (индекс 0 = 1-е число). shift — время смены, например «8:00-14:00». */
typedef struct {
    const char *shift;
    char *const *cells;        /* кабинет на день; "" — смены нет */
    int ncells;
    const char *const *mates;  /* «с кем» на день; NULL/"" — никого */
    int nmates;
} SchedShiftRow;

/* День недели: 1 — понедельник … 7 — воскресенье; -1 при неверной дате. */
int sched_weekday(int day, int mon, int year);

/* Сколько недель (пн–вс) накрывает месяц: 4, 5 или 6. */
int sched_month_weeks(int days, int weekday_of_first);

/* Таблица одной недели: день, смена:кабинет, напарники.
 *   rows[0] — первая (утренняя) смена, rows[1] — вторая; допускается
 *             NULL либо rows[1].cells == NULL (тогда смена одна);
 *   today   — день месяца для пометки «*» (0 — не помечать);
 *   week    — 0-based номер недели.
 * Возвращает 0 при успехе; -1 при неверных аргументах или week вне
 * диапазона. weeks_out (может быть NULL) — всего недель в месяце. */
int sched_week_table(const char *title, int week,
                     const SchedShiftRow rows[2],
                     int days, int weekday_of_first, int today,
                     char *out, size_t cap, int *weeks_out);

/* Экранирование для parse_mode=HTML внутри <pre>: &, <, >.
 * Возвращает длину результата либо -1, если не влезло. */
int sched_html_escape(const char *in, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* SHEETS_DOMAIN_SCHEDULE_VIEW_H */
