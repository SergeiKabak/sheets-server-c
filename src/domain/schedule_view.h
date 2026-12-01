/* domain/schedule_view.h — текстовая сетка графика для Telegram (<pre>).
 *
 * Чистые функции без сети и файлов: на входе «кабинет на каждый день месяца»,
 * на выходе — готовый текст. Поэтому раскладка проверяется в make test-view,
 * а не глазами в чате.
 *
 * Почему по неделям: в <pre> на телефоне влезает ~30–34 глифа, а месяц —
 * это до 31 колонки. Неделя (7 дней) укладывается в 29 глифов.
 *
 * Ширина колонки — SCHED_VIEW_CELL глифов (UTF-8: кириллица считается как
 * один глиф, обрезание по байтам запрещено — иначе «Каб» превратится в мусор).
 */
#ifndef SHEETS_DOMAIN_SCHEDULE_VIEW_H
#define SHEETS_DOMAIN_SCHEDULE_VIEW_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SCHED_VIEW_MAX_DAYS  31
#define SCHED_VIEW_MAX_WEEKS 6
#define SCHED_VIEW_CELL      3   /* ширина колонки дня, глифов */
#define SCHED_VIEW_LABEL     8   /* ширина подписи строки («1 смена ») */

/* День недели: 1 — понедельник … 7 — воскресенье; -1 при неверной дате. */
int sched_weekday(int day, int mon, int year);

/* Сколько недель (пн–вс) накрывает месяц: 4, 5 или 6. */
int sched_month_weeks(int days, int weekday_of_first);

/* Раскладка одной недели.
 *   cells1/cells2 — кабинеты по дням месяца (индекс 0 = 1-е число),
 *                   n1/n2 — длины массивов; NULL или "" — смены нет;
 *   today         — день месяца для пометки «*» (0 — не помечать);
 *   week          — 0-based номер недели.
 * Возвращает 0 при успехе; -1 при неверных аргументах или если week вне
 * диапазона. Через weeks_out/first_day_out/last_day_out (любой может быть
 * NULL) отдаёт всего недель и границы показанной недели по дням месяца. */
int sched_week_text(const char *title, int week,
                    char *const *cells1, int n1,
                    char *const *cells2, int n2,
                    int days, int weekday_of_first, int today,
                    char *out, size_t cap,
                    int *weeks_out, int *first_day_out, int *last_day_out);

/* Экранирование для parse_mode=HTML внутри <pre>: &, <, >.
 * Возвращает длину результата либо -1, если не влезло. */
int sched_html_escape(const char *in, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* SHEETS_DOMAIN_SCHEDULE_VIEW_H */
