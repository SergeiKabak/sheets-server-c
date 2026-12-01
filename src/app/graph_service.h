/* app/graph_service.h — график смен прямо в чате (текстовая сетка).
 *
 * Сценарий: пользователь присылает «/график» — бот отвечает моноширинной
 * сеткой на неделю (<pre>) с кнопками «◀ / ▶ / Пришла / Ушла / Mini App».
 * Месяц и неделя закодированы в callback_data, поэтому состояние не зависит
 * от памяти процесса (webhook обрабатывается в форкнутом ребёнке).
 */
#ifndef SHEETS_APP_GRAPH_SERVICE_H
#define SHEETS_APP_GRAPH_SERVICE_H

#include "app/bot_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Показывает график. tab — "10.2026" либо NULL (текущий месяц);
 * week — 0-based неделя; week < 0 — «неделя, где сегодня»;
 * при выходе за диапазон подрезается;
 * edit_message_id > 0 — редактируем это сообщение, иначе шлём новое.
 * Возвращает 0 при успехе. */
int graph_show(BotService *bot, long long chat_id, const char *tab,
               int week, long long edit_message_id);

/* Обрабатывает callback_data вида "10.2026:2" (то, что после "gr:").
 * Всегда возвращает 1: ветка полностью обслуживается здесь. */
int graph_callback(BotService *bot, long long chat_id, const char *cq_id,
                   const char *data, long long message_id);

#ifdef __cplusplus
}
#endif

#endif /* SHEETS_APP_GRAPH_SERVICE_H */
