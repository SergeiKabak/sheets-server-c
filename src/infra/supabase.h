/* infra/supabase.h — буфер графика и учёта времени в Supabase (PostgREST).
 *
 * Идея: фоновая синхронизация читает график из Google Sheets и складывает
 * строки в таблицы schedule / time_entries, чтобы читать данные из SQL
 * мгновенно и хранить их вне сроков жизни бесплатных планов.
 *
 * Реализация — через curl-слой (infra/http_client), без libpq.
 * Управление: SUPABASE_URL + SUPABASE_SECRET_KEY включают синхронизацию,
 * SUPABASE_SYNC=0 — выключает принудительно.
 *
 * Модуль отвечает только за transport и накопление буфера. Разбор данных
 * живёт в слое domain (чистые функции).
 */
#ifndef SHEETS_INFRA_SUPABASE_H
#define SHEETS_INFRA_SUPABASE_H

#include <stddef.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Чтение env, вычисление базового URL. Вызывать один раз при старте. */
void sb_init(void);

/* 1, если настроена и не отключена синхронизация */
int  sb_enabled(void);

/* Фиксирует метку времени текущего цикла (ISO-8601 UTC).
   Вызывать ДО сбора строк: она попадёт в updated_at каждой строки,
   а затем — в DELETE устаревших записей. */
void sb_begin_cycle(void);

/* Одна строка графика. Накапливается в памяти до sb_flush().
   employee — с учётом наследования имени пустой строки листа. */
void sb_row(const char *month, int day, const char *employee,
            const char *shift, const char *cabinet);

/* Отправка накопленного (upsert) + удаление устаревших строк по месяцам
   из [months..months+nmonths) + очистка месяцев, пропавших из Google.
   Отправляются и убираются ТОЛЬКО изменившиеся месяцы (отпечаток набора
   строк в /tmp/sb_month_hashes); раз в сутки — полная перевыгрузка,
   на холодном старте — сверка количества строк с БД. Подробности и замеры:
   docs/OPTIMIZE_BANDWIDTH.md.
   Возвращает число строк в буфере; *errors (не NULL) — кол-во
   неудачных HTTP-вызовов. */
int  sb_flush(const char *const *months, int nmonths, int *errors);

/* Строка журнала sync_log (fire-and-forget): ошибка синхронизации или
   отметка суточного блока (kind="daily_push", ok=true). Успешный обход
   виден по метке /tmp/last_cycle (infra/heartbeat.h); в обычные сутки в
   журнал попадает только одна строка daily_push. Читает журнал только
   /diag/supabase; ни бот, ни Mini App его не смотрят. Строки старше
   недели чистит sb_sync_log_purge. */
void sb_log(const char *kind, const char *month, int rows, int ok, const char *error);

/* Когда последний раз писали строку sync_log вида kind (например
 * "daily_push"). Возвращает секунды с эпохи, 0 — такой отметки нет,
 * -1 — БД/сеть недоступны.
 * Нужна фоновому циклу, чтобы суточный блок (кэш коллег + полная выгрузка
 * в Google + purge) выполнялся не на КАЖДОМ старте процесса (на Render /tmp
 * пуст, локальные метки не выживают), а не чаще, чем раз в сутки.
 * Запрос — одна строка, ~200 Б. */
long long sb_sync_log_last(const char *kind);

/* Убирает строки sync_log старше before (UTC, секунды с эпохи).
   Журнал нужен только для диагностики свежих циклов, поэтому старые
   записи (пульс каждые ~10 минут) копятся без пользы.
   HTTP-код, 0 — выключено/ошибка. */
int sb_sync_log_purge(long long before);

/* Содержимое буфера по месяцу — для диагностики и тестов (JSON-массив). */
const char *sb_pending(const char *month, int *count);

/* GET-запрос к PostgREST (path вида "/schedule?...").
   Возвращает тело (освобождает caller) или NULL; *status — HTTP-код. */
char *sb_get(const char *path, int *status);

/* UPSERT дня в time_entries (merge-duplicates по PK month+day).
   hours/sum — строки «7.17»/«3585.00» или NULL/"" (частичная запись).
   Возвращает HTTP-код (2xx — успех), 0 — выключено/сетевая ошибка. */
int sb_time_upsert(const char *month_tab, int day,
                   const char *in_t, const char *out_t,
                   const char *hours, const char *sum);

/* Удаление дня (для «Удалить время» в Mini App): DELETE +day.
   204 — успех (удаление отсутствующего дня тоже успех), 0 — выключено
   или сетевая ошибка, иначе HTTP-код. */
int sb_time_day_delete(const char *month_tab, int day);

/* Отметки сразу нескольких месяцев ОДНИМ запросом (вместо N запросов):
   GET /time_entries?month=in.(a,b,c)&select=month,day,t_in,t_out,hours,amount
       &order=month,day
   Возвращает тело ответа (JSON-массив строк; освобождает caller) или NULL;
   *status — HTTP-код (0 при сетевой ошибке). NULL или не-2xx — ОШИБКА:
   вызывающая сторона не должна считать месяцы пустыми (нужен фоллбэк). */
char *sb_time_entries_months(const char *const *tabs, int n, int *status);

/* Чтение одного дня для записи (fill/clock): GET ...&month=eq.X&day=eq.N.
   0 — день есть (строки скопированы; пустые означают незаполненный день),
   1 — дня нет, -1 — ошибка БД (вызывающая сторона уходит в фоллбэк). */
int sb_time_day_read(const char *month_tab, int day,
                     char *in, size_t incap,
                     char *out, size_t outcap,
                     char *hours, size_t hcap,
                     char *sum, size_t scap);

/* Ставка за час на месяц (таблица month_rates).
   0 — ставка есть (в *rate), 1 — для месяца ставка не задана,
   -1 — БД недоступна/ошибка.

   Сначала читается /tmp-кэш ставки `/tmp/trk_rate_<tab>` (TTL 600 с,
   константа SB_RATE_TTL): ставку меняют вручную и редко, а спрашивают её
   и обновление кэша отметок, и каждый запрос дня/месяца. Запись ставки
   кэш сбрасывает (sb_month_rate_set). Каталог кэша переопределяется
   env-переменной TRK_RATE_DIR (изоляция тестов). */
int sb_month_rate_get(const char *month_tab, double *rate);

/* Сохраняет ставку месяца (upsert по month). Возвращает HTTP-код
   (2xx — успех), 0 — выключено/сетевая ошибка/неверные аргументы. */
int sb_month_rate_set(const char *month_tab, const char *rate);

/* Ставка одного месяца из bulk-выборки (sb_month_rates_all). */
typedef struct {
    char   month[32];
    double rate;
} SbMonthRate;

/* ВСЕ явные ставки месяцев ОДНИМ запросом: GET /month_rates?select=month,rate.
   months (может быть NULL) — месяцы, которые нужны вызывающему: их кэш
   пополняется и записью «ставки нет», поэтому обновление кэша отметок не
   делает ни одного отдельного запроса ставки; если кэш по всем запрошенным
   месяцам ещё свеж — в БД не ходим вовсе. NULL (как и nmonths <= 0)
   допустим: тогда делается только сама bulk-выборка, без «ставки нет».
   out (не NULL) заполняется явными ставками (до max штук).
   Возвращает число явных ставок (0 — ставок нет), -1 — БД недоступна/ошибка. */
int sb_month_rates_all(const char *const *months, int nmonths,
                       SbMonthRate *out, int max);

/* Пересчёт суммы одного дня при смене ставки месяца:
   PATCH amount для строки (month, day). HTTP-код, 0 — ошибка. */
int sb_time_amount_set(const char *month_tab, int day, const char *amount);

/* ---------- напоминания бота ---------- */

#define SB_REMINDER_TEXT 512

typedef struct {
    long long id;
    long long chat_id;
    long long remind_at;                   /* UTC, секунды с эпохи */
    char      kind[24];                    /* "once" | "shift_start" | ... */
    char      text[SB_REMINDER_TEXT];
} SbReminder;

/* Добавляет напоминание на момент remind_at (UTC, секунды с эпохи).
   kind: "once" | "shift_start" | "shift_missing" | "shift_end"
   (для авто-напоминаний).
   Возвращает HTTP-код (2xx — успех), 0 — выключено/сетевая ошибка. */
int sb_reminder_add(long long chat_id, long long remind_at, const char *text);
int sb_reminder_add_kind(long long chat_id, const char *kind, long long remind_at,
                         const char *text);

/* Забирает созревшие (remind_at <= now, sent=false) напоминания.
   Возвращает число записей, 0 — созревших нет (пустой ответ БД или
   синхронизация выключена), -1 — ошибка (сеть, HTTP не 2xx, нечитаемый
   JSON) или неверные аргументы (out == NULL / max <= 0). «Пусто» и
   «ошибка» различаются намеренно: после ошибки опрос повторяется на
   следующем тике без пятиминутной паузы (см. app/reminder_service.c). */
int sb_reminder_due(long long now, SbReminder *out, int max);

/* Моменты уже запланированных напоминаний чата с remind_at >= from
   (отправленные тоже — чтобы не вставлять их заново).
   Возвращает число записей (0 — нет или ошибка). */
int sb_reminder_times(long long chat_id, long long from, long long *out, int max);

/* Помечает напоминание отправленным. HTTP-код, 0 — выключено/ошибка. */
int sb_reminder_mark_sent(long long id);

/* Удаляет неотправленные напоминания чата (кнопка «Отменить»).
   HTTP-код, 0 — выключено/ошибка. */
int sb_reminder_cancel(long long chat_id);

/* Удаляет неотправленные авто-напоминания (начало/конец смены). */
int sb_reminder_cancel_auto(long long chat_id);

/* Удаляет неотправленные напоминания указанных видов (для всех чатов):
   kinds — список через запятую, например "shift_start,shift_missing".
   Вызывается сразу после отметки прихода/ухода, чтобы «висящие»
   напоминания не копились. HTTP-код, 0 — выключено/ошибка. */
int sb_reminder_cancel_kinds(const char *kinds);

/* Убирает отправленные напоминания старше before (UTC, секунды с эпохи).
   Чистка журнала, чтобы таблица не росла бесконечно.
   HTTP-код, 0 — выключено/ошибка. */
int sb_reminder_purge_sent(long long before);

/* ---------- подписка «напоминать по графику» ---------- */

typedef struct {
    long long chat_id;
    int       start_lead_min;   /* за сколько минут до начала смены */
    int       end_delay_min;    /* через сколько минут после конца */
} SbSub;

/* Сохраняет настройки чата (upsert по chat_id). HTTP-код, 0 — выключено. */
int sb_sub_set(long long chat_id, int enabled, int start_lead_min,
               int end_delay_min);

/* Читает настройки чата. 0 — найдены, 1 — записи нет (значения по
   умолчанию: выключено, 15 и 0), -1 — ошибка/БД недоступна. */
int sb_sub_get(long long chat_id, int *enabled, int *start_lead_min,
               int *end_delay_min);

/* Заполняет out подписками с включённым режимом.
   Возвращает число чатов (0 — нет или ошибка). */
int sb_sub_list(SbSub *out, int max);

/* ---------- структура листа месяца (month_meta) ---------- */

/* Ширина строки листа (дни + 3 служебные колонки) и счётчик «Всего смен».
   Нужна, чтобы построить месяц без Google: на холодном старте /tmp пуст,
   а календарю всё равно нужны длина строки и значение счётчика. */
typedef struct {
    char month[32];
    int  cols;
    char total_shifts[32];
} SbMonthMeta;

/* Upsert структуры месяцев одним запросом (пишет фоновый цикл).
   HTTP-код, 0 — выключено. */
int sb_month_meta_flush(const SbMonthMeta *list, int n);

/* Структура одного месяца. 0 — найдена, 1 — записи нет, -1 — ошибка. */
int sb_month_meta_get(const char *month, SbMonthMeta *out);

/* Все месяцы структуры, по возрастанию названия. Возвращает число (0 — нет). */
int sb_month_meta_list(SbMonthMeta *out, int max);

/* Диагностика для GET /diag/supabase (ручной мониторинг между этапами):
   точные счётчики schedule (всего/валидных/служебных), построчно по месяцам,
   time_entries, возраст последнего обхода (метка /tmp/last_cycle) и
   последние ошибки из sync_log (записи с ok=false; строка daily_push /
   успешного обхода сюда не попадает). months/nmonths — месяцы из
   файлового кэша.
   Возвращает 0, -1 если общий счёт не получен или sync выключен. */
int sb_diag(const char *const *months, int nmonths, char *out, size_t cap);

/* Разбирает ISO-8601 из PostgREST ("2026-10-28T20:57:17.85+03:00") в
   unix-время с учётом пояса; 0 — строка не разобрана.
   Экспортируется ради офлайн-теста (tests/test_supabase.c): без учёта
   смещения age_sec в /diag/supabase уходил в минус. */
time_t sb_parse_iso(const char *s);

#ifdef __cplusplus
}
#endif

#endif /* SHEETS_INFRA_SUPABASE_H */
