#include "server/http_server.h"

#include "server/http_request.h"
#include "server/router.h"
#include "web/http_reply.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static long ms_between(const struct timespec *a, const struct timespec *b) {
    return (b->tv_sec - a->tv_sec) * 1000 + (b->tv_nsec - a->tv_nsec) / 1000000;
}

/* Обрабатывает одно соединение (выполняется в отдельном процессе). */
static void handle_conn(AppContext *app, int client_fd) {
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    char buf[BUFFER_SIZE];
    /* Без таймаута молчащий клиент держал бы этот процесс бесконечно. */
    http_request_set_timeouts(client_fd, HTTP_REQ_TIMEOUT_SEC);

    long got = http_request_read(client_fd, buf, sizeof(buf));
    if (got == HTTP_REQ_TOO_LARGE) {
        /* Тело не влезает в буфер: честно отвечаем 413 вместо тихой обрезки. */
        long claimed = http_request_content_length(buf);
        fprintf(stderr,
                "[http] 413 Payload Too Large: заявлено %ld байт, лимит %d байт\n",
                claimed, BUFFER_SIZE);
        http_reply(client_fd, "413 Payload Too Large", "Payload Too Large");
        return;
    }
    if (got < 0) return;

    char method[16] = { 0 }, path[512] = { 0 };
    sscanf(buf, "%15s %511s", method, path);

    char *body = http_request_body(buf);

    if (!router_dispatch(app, client_fd, method, path, body, buf))
        http_reply(client_fd, "404 Not Found", "Not Found");

    /* Access-log: одна строка на запрос. Путь без query — в query бывают
       токены и прочие секреты, им не место в логах. ms — от чтения запроса
       до отправленного ответа. */
    clock_gettime(CLOCK_MONOTONIC, &t1);
    size_t plen = strcspn(path, "?");
    fprintf(stderr, "[http] %s %.*s %ldms\n",
            method[0] ? method : "-", (int)plen, path[0] ? path : "-",
            ms_between(&t0, &t1));
}

int http_server_run(AppContext *app, int port) {
    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) { perror("socket"); return 1; }
    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = INADDR_ANY,
        .sin_port = htons((unsigned short)port)
    };
    if (bind(server_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        return 1;
    }
    if (listen(server_fd, 10) < 0) { perror("listen"); return 1; }

    printf("[INFO] Bot webhook listening on 0.0.0.0:%d (path /webhook)\n", port);

    for (;;) {
        /* рейпим завершившихся детей-обработчиков webhook, не блокируясь */
        while (waitpid(-1, NULL, WNOHANG) > 0) {}

        struct sockaddr_in ca;
        socklen_t clen = sizeof(ca);
        int client_fd = accept(server_fd, (struct sockaddr *)&ca, &clen);
        if (client_fd < 0) continue;
        pid_t c = fork();
        if (c == 0) { handle_conn(app, client_fd); close(client_fd); _exit(0); }
        close(client_fd);
    }

    close(server_fd);
    return 0;
}
