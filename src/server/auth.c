#include "server/auth.h"

#include <stddef.h>
#include <string.h>

/* Конец блока заголовков: пустая строка. Если её ещё нет (запрос прочитан
 * частично), считаем заголовками весь буфер. */
static const char *headers_limit(const char *raw) {
    const char *end = strstr(raw, "\r\n\r\n");
    return end ? end : raw + strlen(raw);
}

/* Сравнение имён заголовков: без учёта регистра, только ASCII. */
static int name_eq_ci(const char *a, size_t n, const char *b) {
    if (strlen(b) != n) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
    }
    return 1;
}

/* Сравнение секрета за постоянное время: без выхода из цикла на первом
 * несовпадении, длина тоже участвует в результате. Значения короткие
 * (≤256 байт по правилам Telegram), поэтому лишних затрат нет. */
static int secret_eq(const char *a, size_t alen, const char *b, size_t blen) {
    size_t diff = alen ^ blen;
    size_t n = alen > blen ? alen : blen;
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = i < alen ? (unsigned char)a[i] : 0;
        unsigned char cb = i < blen ? (unsigned char)b[i] : 0;
        diff |= (size_t)(ca ^ cb);
    }
    return diff == 0;
}

int auth_header_is(const char *raw_request, const char *name, const char *value) {
    if (!raw_request || !name || !value || !*name) return 0;

    const char *limit = headers_limit(raw_request);

    /* первая строка — request-line, заголовки начинаются со следующей */
    const char *p = strstr(raw_request, "\r\n");
    if (!p || p >= limit) return 0;
    p += 2;

    size_t nlen = strlen(name);
    size_t vlen = strlen(value);

    while (p < limit) {
        const char *eol = strstr(p, "\r\n");
        if (!eol || eol > limit) eol = limit;

        const char *colon = memchr(p, ':', (size_t)(eol - p));
        if (colon && (size_t)(colon - p) == nlen && name_eq_ci(p, nlen, name)) {
            const char *v = colon + 1;
            const char *v_end = eol;
            while (v < v_end && (*v == ' ' || *v == '\t')) v++;
            while (v_end > v && (v_end[-1] == ' ' || v_end[-1] == '\t')) v_end--;
            return secret_eq(v, (size_t)(v_end - v), value, vlen);
        }
        p = eol + 2;
    }
    return 0;
}

int auth_webhook_ok(const char *raw_request, const char *secret) {
    if (!secret || !*secret) return 0;
    return auth_header_is(raw_request, "X-Telegram-Bot-Api-Secret-Token", secret);
}

/* Значение параметра token= в query-строке (path с '?'). */
static int query_token_is(const char *path_with_query, const char *token) {
    const char *q = strchr(path_with_query, '?');
    if (!q) return 0;
    const char *p = q + 1;
    size_t tlen = strlen(token);

    while (*p) {
        const char *amp = strchr(p, '&');
        const char *pair_end = amp ? amp : p + strlen(p);
        const char *eq = memchr(p, '=', (size_t)(pair_end - p));
        if (eq && (size_t)(eq - p) == 5 && memcmp(p, "token", 5) == 0) {
            return secret_eq(eq + 1, (size_t)(pair_end - (eq + 1)), token, tlen);
        }
        p = pair_end;
        if (*p == '&') p++;
    }
    return 0;
}

int auth_diag_ok(const char *path_with_query, const char *raw_request,
                 const char *token) {
    if (!token || !*token) return 0;
    if (path_with_query && query_token_is(path_with_query, token)) return 1;
    return auth_header_is(raw_request, "X-Diag-Token", token);
}
