#include "app/reminder_service.h"

#include "app/bot_keyboards.h"
#include "domain/reminder.h"
#include "infra/supabase.h"
#include "infra/telegram_api.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#define REMINDER_BATCH 20   /* сколько напоминаний разбираем за один тик */

/* Пауза после пустого опроса БД (секунды). Опрос «есть ли созревшие» — это
 * запрос в Supabase каждую минуту, то есть ~1400 запросов в сутки (а с
 * каждым новым TCP+TLS — ещё и десятки мегабайт трафика) ради ответа
 * «ничего нет» большую часть дня. После пустого ответа ждём 5 минут;
 * если materialize только что добавил напоминания, reminders_wake()
 * снимает паузу, и они уходят без задержки.
 * ВАЖНО: пауза — только за ПУСТОЙ ответ. Ошибка БД (sb_reminder_due < 0)
 * паузу не включает: следующий тик опробует снова. */
#define REMINDER_EMPTY_BACKOFF 300

/* Как часто писать в лог о сбое БД на опросе (секунды). Без троттлинга при
 * лежащем Supabase выходит 1440 строк в сутки (тик — раз в минуту).
 * Первый сбой после успехов виден сразу, дальше — не чаще раза в 15 минут. */
#define REMINDER_DB_ERR_LOG_S 900

/* Как часто писать в лог об отклонённом токене бота (секунды). */
#define REMINDER_TOKEN_ERR_LOG_S 900

/* Когда следующему разу спрашивать БД (0 — можно сразу). */
static time_t flush_next_check = 0;

/* Когда в прошлый раз писали в лог о сбое БД (для троттлинга). */
static time_t due_err_logged = 0;

/* Когда в прошлый раз писали в лог об отклонённом токене (троттлинг). */
static time_t token_err_logged = 0;

/* Постоянная ошибка Bot API: 4xx кроме 429 и 401 (403 «bot was blocked by the
 * user», 400 «chat not found»). Повторять и оставлять sent=false
 * бессмысленно: sb_reminder_due берёт самые старые
 * неотправленные (sent=eq.false, order=remind_at.asc, limit=20), поэтому
 * один заблокировавший бота чат забивает батч навсегда — напоминания встают
 * у ВСЕХ чатов, по каждой такой строке каждый тик уходят два POST, а
 * purge_sent (только sent=true) её никогда не удалит. Поэтому считаем такие
 * напоминания снятыми: они попадут в журнал отправленных и будут вычишены.
 *
 * 401 — исключение: это не свойство чата, а ошибка конфигурации (опечатка
 * в BOT_TOKEN, отозванный токен). Снимать по нему всю пачку значит терять
 * дневные напоминания при каждом деплое с опечаткой: токен исправят, а
 * сообщения уже помечены sent. Поэтому 401 — временная ошибка: строки
 * остаются в due и уходят после исправления токена (пока токен плох,
 * отправка и так не идёт); в лог — троттлингом, см. log_token_rejected. */
static int tg_permanent(int st) {
    return st >= 400 && st <= 499 && st != 429 && st != 401;
}

/* Одна строка на пачку про отклонённый токен, не чаще раза в
 * REMINDER_TOKEN_ERR_LOG_S: иначе каждая из 20 строк батча писала бы свою
 * строку на каждый тик (тик — раз в минуту). */
static void log_token_rejected(int st) {
    time_t now = time(NULL);
    if (!token_err_logged || now - token_err_logged >= REMINDER_TOKEN_ERR_LOG_S) {
        fprintf(stderr,
                "[remind] HTTP %d — токен бота отклонён, проверьте BOT_TOKEN;"
                " напоминания не снимаются, повтор на следующем тике\n", st);
        token_err_logged = now;
    }
}

/* Лог неудачной отправки одного напоминания: 401 — про токен, а не про чат. */
static void log_send_failed(long long id, long long chat, int st) {
    if (st == 401) { log_token_rejected(st); return; }
    fprintf(stderr, "[remind] send id=%lld chat=%lld -> HTTP %d\n", id, chat, st);
}

void reminders_wake(void) { flush_next_check = 0; }

static int clamp_minutes(int v, int max) {
    if (v < 0) return 0;
    if (v > max) return max;
    return v;
}

/* Есть ли уже нужная отметка: 1 — нет (напоминать), 0 — есть (снять молча),
   -1 — БД недоступна (повторим на следующем тике, ничего не помечаем).
   which — REMINDER_MARK_IN / REMINDER_MARK_OUT (см. domain/reminder.h). */
static int mark_missing(const TrackingService *svc, long long remind_at,
                        int which) {
    int tz = svc ? svc->tz_offset : 0;
    long long local = remind_at + tz;
    time_t t = (time_t)(local - local % 86400);
    struct tm tmv;
    gmtime_r(&t, &tmv);

    char tab[32];
    snprintf(tab, sizeof(tab), "%02d.%04d", tmv.tm_mon + 1, tmv.tm_year + 1900);

    char t_in[16] = "", t_out[16] = "";
    int rc = sb_time_day_read(tab, tmv.tm_mday, t_in, sizeof(t_in),
                              t_out, sizeof(t_out), NULL, 0, NULL, 0);
    if (rc < 0) return -1;
    if (rc == 1) return 1;               /* строки дня нет — не отмечено */
    return reminder_mark_present(t_in, t_out, which) ? 0 : 1;
}

int reminder_schedule(const AppConfig *cfg, TrackingService *svc,
                      const MonthSchedule *months, int count,
                      long long chat_id, const char *choice,
                      char *reply, size_t cap) {
    (void)cfg;
    if (reply && cap) reply[0] = '\0';

    ReminderPlan plan;
    int rc = reminder_plan((long long)time(NULL),
                           svc ? svc->tz_offset : 0,
                           months, count, choice, &plan);
    if (rc != 0) {
        if (reply && cap) snprintf(reply, cap, "%s", plan.reply);
        return rc;
    }

    int st = sb_reminder_add(chat_id, plan.remind_at, plan.text);
    if (st < 200 || st > 299) {
        if (reply && cap)
            snprintf(reply, cap,
                     "Не удалось сохранить напоминание: база недоступна. "
                     "Попробуйте позже.");
        return -1;
    }

    if (reply && cap) snprintf(reply, cap, "%s", plan.reply);
    return 0;
}

int reminder_settings_get(long long chat_id, ReminderSettings *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    out->start_lead_min = REMINDER_START_LEAD_DEFAULT;
    out->end_delay_min = REMINDER_END_DELAY_DEFAULT;

    int enabled = 0, lead = REMINDER_START_LEAD_DEFAULT;
    int delay = REMINDER_END_DELAY_DEFAULT;
    int rc = sb_sub_get(chat_id, &enabled, &lead, &delay);
    if (rc < 0) return -1;

    out->enabled = enabled;
    out->start_lead_min = clamp_minutes(lead, REMINDER_LEAD_MAX);
    out->end_delay_min = clamp_minutes(delay, REMINDER_DELAY_MAX);
    return 0;
}

int reminder_settings_save(long long chat_id, const ReminderSettings *s) {
    if (!s) return -1;
    int st = sb_sub_set(chat_id, s->enabled ? 1 : 0,
                        clamp_minutes(s->start_lead_min, REMINDER_LEAD_MAX),
                        clamp_minutes(s->end_delay_min, REMINDER_DELAY_MAX));
    if (st < 200 || st > 299) return -1;

    /* Пересобираем сегодняшние авто-напоминания с новыми настройками
       (при выключении — просто снимаем их, чтобы не пришли). */
    sb_reminder_cancel_auto(chat_id);
    return 0;
}

int reminder_cancel(long long chat_id) {
    int st = sb_reminder_cancel(chat_id);
    return (st >= 200 && st <= 299) ? 0 : -1;
}

int reminders_materialize(const AppConfig *cfg, const TrackingService *svc,
                          const MonthSchedule *months, int count) {
    (void)cfg;
    if (!months || count <= 0 || !sb_enabled()) return 0;

    SbSub subs[REMINDER_MAX_SUBS];
    int nc = sb_sub_list(subs, REMINDER_MAX_SUBS);
    if (nc <= 0) return 0;

    long long now = (long long)time(NULL);
    int tz = svc ? svc->tz_offset : 0;
    long long local_now = now + tz;
    long long day_start = local_now - local_now % 86400 - tz;  /* UTC-начало суток */
    int added = 0;

    /* Что уже отмечено сегодня. Если приход/уход есть, соответствующие
       напоминания не создаём вовсе — иначе они «висят» в таблице до
       отправки, хотя уже не нужны. */
    int has_in = 0, has_out = 0;
    {
        time_t t = (time_t)(day_start + tz);
        struct tm tmv;
        gmtime_r(&t, &tmv);
        char tab[32];
        snprintf(tab, sizeof(tab), "%02d.%04d", tmv.tm_mon + 1,
                 tmv.tm_year + 1900);
        char ti[16] = "", to[16] = "";
        if (sb_time_day_read(tab, tmv.tm_mday, ti, sizeof(ti), to, sizeof(to),
                             NULL, 0, NULL, 0) == 0) {
            has_in = (ti[0] != '\0');
            has_out = (to[0] != '\0');
        }
    }

    for (int i = 0; i < nc; i++) {
        ReminderSlot slots[REMINDER_SLOTS_MAX];
        int ns = reminder_day_slots(now, tz, months, count,
                                    subs[i].start_lead_min,
                                    subs[i].end_delay_min,
                                    REMINDER_REPEAT_MIN,
                                    slots, REMINDER_SLOTS_MAX);
        if (ns <= 0) continue;

        /* Уже запланированное на сегодня не вставляем заново: цепочки
           «каждые 30 минут» — это десятки строк, и без этой проверки каждый
           тик слал бы десятки лишних POST (уникальный индекс их отсекает,
           но запросы всё равно уходят). */
        long long have[REMINDER_SLOTS_MAX * 2];
        int nh = sb_reminder_times(subs[i].chat_id, day_start, have,
                                   (int)(sizeof(have) / sizeof(have[0])));

        for (int j = 0; j < ns; j++) {
            const char *kind = slots[j].kind;
            /* Уход отмечен — авто-напоминания не нужны; приход отмечен —
               не нужны «пора на смену» и «нет прихода». */
            if (has_out) continue;
            if (has_in && (strcmp(kind, "shift_start") == 0 ||
                           strcmp(kind, "shift_missing") == 0)) continue;

            int dup = 0;
            for (int k = 0; k < nh; k++) {
                if (have[k] == slots[j].at) { dup = 1; break; }
            }
            if (dup) continue;
            int st = sb_reminder_add_kind(subs[i].chat_id, slots[j].kind,
                                          slots[j].at, slots[j].text);
            if (st >= 200 && st <= 299) added++;
        }
    }
    return added;
}

int reminders_flush(const AppConfig *cfg, const TrackingService *svc) {
    if (!cfg || !cfg->bot_token || !*cfg->bot_token || !sb_enabled()) return 0;

    time_t now = time(NULL);
    if (now < flush_next_check) return 0;

    SbReminder list[REMINDER_BATCH];
    int n = sb_reminder_due((long long)now, list, REMINDER_BATCH);
    if (n < 0) {
        /* Ошибка БД (сеть, 5xx, нечитаемый ответ) — это НЕ «ничего не
           созрело»: паузу не включаем, на следующем тике (60 с) запрос
           повторится. Иначе один 502 у Supabase молчал бы 5 минут.
           Лог — с троттлингом: при лежащей БД не 1440 строк в сутки. */
        if (!due_err_logged || now - due_err_logged >= REMINDER_DB_ERR_LOG_S) {
            fprintf(stderr, "[remind] due: ошибка БД, повтор на следующем тике\n");
            due_err_logged = now;
        }
        flush_next_check = 0;
        return 0;
    }
    due_err_logged = 0;   /* опрос прошёл — следующий сбой скажем сразу */
    if (n == 0) {
        flush_next_check = now + REMINDER_EMPTY_BACKOFF;
        return 0;
    }
    flush_next_check = 0;   /* что-то созрело — следующий тик опять опросим */

    int sent = 0;

    for (int i = 0; i < n; i++) {
        if (!list[i].text[0]) continue;

        /* «Отметки нет» — проверяем день в БД прямо перед отправкой:
           приход (или уход) уже отмечен → сообщение не нужно. */
        int which = 0;
        if (strcmp(list[i].kind, "shift_missing") == 0)
            which = REMINDER_MARK_IN | REMINDER_MARK_OUT;
        else if (strcmp(list[i].kind, "shift_end") == 0)
            which = REMINDER_MARK_OUT;

        if (which) {
            int missing = mark_missing(svc, list[i].remind_at, which);
            if (missing == 0) {           /* уже отмечено — снимаем молча */
                sb_reminder_mark_sent(list[i].id);
                continue;
            }
            if (missing < 0) {            /* БД недоступна — повторим позже */
                fprintf(stderr, "[remind] mark check id=%lld: БД недоступна\n",
                        list[i].id);
                continue;
            }
            int st = telegram_send_text_markup(cfg->bot_token, list[i].chat_id,
                                               list[i].text, TRACK_INLINE_JSON);
            if (st < 200 || st > 299) {
                /* Временный сбой (сеть/429/5xx/401): не помечаем sent —
                   строка уйдёт на следующем тике (внутри
                   telegram_send_text_markup уже была одна повторная попытка).
                   Постоянный 4xx (403/400) — снимаем, иначе батч встанет
                   навсегда. */
                log_send_failed(list[i].id, list[i].chat_id, st);
                if (tg_permanent(st)) {
                    fprintf(stderr,
                            "[remind] снято id=%lld: постоянная ошибка HTTP %d\n",
                            list[i].id, st);
                    sb_reminder_mark_sent(list[i].id);
                }
                continue;
            }
            sb_reminder_mark_sent(list[i].id);
            sent++;
            continue;
        }

        int st = telegram_send_text(cfg->bot_token, list[i].chat_id, list[i].text);
        if (st < 200 || st > 299) {
            /* Временный сбой (сеть/429/5xx/401): не помечаем отправленным —
               строка уйдёт на следующем тике (раньше одно 502 теряло
               напоминание навсегда). Постоянный 4xx (403 «bot was blocked»,
               400 «chat not found») — снимаем: повтор не поможет, а строка
               заняла бы место в батче due до бесконечности. */
            log_send_failed(list[i].id, list[i].chat_id, st);
            if (tg_permanent(st)) {
                fprintf(stderr, "[remind] снято id=%lld: постоянная ошибка HTTP %d\n",
                        list[i].id, st);
                sb_reminder_mark_sent(list[i].id);
            }
            continue;
        }
        sb_reminder_mark_sent(list[i].id);
        sent++;
    }
    return sent;
}
