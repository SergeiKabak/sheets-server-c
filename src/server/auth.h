/* server/auth.h — проверка секретов запроса (без сокетов и без I/O).
 *
 * Вынесено из router.c отдельным модулем, чтобы проверялось тестом
 * (`make test-auth`): раньше /webhook принимал любой POST, а /diag* был
 * публичным — то есть кто угодно мог дёргать бота и смотреть диагностику.
 *
 * Модуль чистый: на вход текст запроса и секрет, на выход 0/1.
 * Сравнение значений — за постоянное время, чтобы по времени ответа нельзя
 * было подобрать секрет посимвольно.
 */
#ifndef SHEETS_SERVER_AUTH_H
#define SHEETS_SERVER_AUTH_H

#ifdef __cplusplus
extern "C" {
#endif

/* Есть ли в блоке заголовков (только до первой пустой строки, тело не
 * смотрим) заголовок `name` со значением `value`. Имя — без учёта регистра,
 * значение сравнивается целиком, пробелы и табуляции по краям обрезаются.
 * 1 — заголовок найден и совпал, 0 — нет (в т.ч. при NULL). */
int auth_header_is(const char *raw_request, const char *name, const char *value);

/* Подпись Telegram: X-Telegram-Bot-Api-Secret-Token == secret.
 * 1 только если secret задан (не NULL и не пустой) и заголовок совпал. */
int auth_webhook_ok(const char *raw_request, const char *secret);

/* Защита /diag*: токен берётся из `?token=` в path_with_query
 * ИЛИ из заголовка X-Diag-Token (достаточно любого из них).
 * 1 только если token задан (не NULL и не пустой) и значение совпало. */
int auth_diag_ok(const char *path_with_query, const char *raw_request,
                 const char *token);

#ifdef __cplusplus
}
#endif

#endif /* SHEETS_SERVER_AUTH_H */
