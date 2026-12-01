#include "app/backoff.h"

/* Геометрический рост с потолком. Степени двойки считаем циклом, а не
 * сдвигом/возведением в степень: без <math.h> (в докере нет libm) и без
 * переполнения при больших attempt. */
int backoff_minutes(int attempt) {
    if (attempt < 1) attempt = 1;

    int minutes = BACKOFF_BASE_MIN;
    for (int i = 1; i < attempt; i++) {
        if (minutes >= BACKOFF_MAX_MIN) break;
        minutes *= 2;
    }
    return minutes > BACKOFF_MAX_MIN ? BACKOFF_MAX_MIN : minutes;
}
