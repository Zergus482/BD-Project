/*
 * LMS TCP JSON server (one JSON object per line, UTF-8).
 * Build: see Makefile. Requires libpq and pthread (MinGW-w64 / Linux / macOS).
 */

#include "db.h"
#include "handlers.h"
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET socket_t;
#define CLOSESOCK(s) closesocket(s)
#define SOCKERR WSAGetLastError()
static int winsock_ready = 0;
/* Инициализирует Winsock один раз перед работой TCP-сокетов на Windows. */
static void winsock_once(void) {
    if (!winsock_ready) {
        WSADATA w;
        if (WSAStartup(MAKEWORD(2, 2), &w) != 0) {
            fprintf(stderr, "WSAStartup failed\n");
            exit(1);
        }
        winsock_ready = 1;
    }
}
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
typedef int socket_t;
#define CLOSESOCK(s) close(s)
#define SOCKERR errno
#define INVALID_SOCKET (-1)
#define SOCKET_ERROR (-1)
static void winsock_once(void) {}
#endif

#define MAX_LINE (256 * 1024)
#define DEFAULT_PORT 8765

typedef struct {
    socket_t fd;
} client_arg_t;

/* Обрабатывает одно клиентское подключение: читает 1 JSON-строку и отправляет 1 JSON-ответ. */
static void *client_thread(void *arg) {
    client_arg_t *ca = (client_arg_t *)arg;
    socket_t cfd = ca->fd;
    free(ca);

    unsigned char *buf = (unsigned char *)malloc(MAX_LINE + 1);
    if (!buf) {
        CLOSESOCK(cfd);
        return NULL;
    }

    size_t pos = 0;
    while (pos < MAX_LINE) {
        char ch;
        ssize_t n;
#ifdef _WIN32
        n = recv(cfd, &ch, 1, 0);
#else
        n = read(cfd, &ch, 1);
#endif
        if (n <= 0)
            break;
        if (ch == '\n' || ch == '\r') {
            if (ch == '\r') {
#ifdef _WIN32
                recv(cfd, &ch, 1, 0);
#else
                read(cfd, &ch, 1);
#endif
            }
            break;
        }
        buf[pos++] = (unsigned char)ch;
    }
    buf[pos] = '\0';

    char response[MAX_LINE + 64];
    if (pos > 0)
        handle_request((char *)buf, response, sizeof response);
    else
        snprintf(response, sizeof response, "{\"ok\":false,\"error\":\"empty request\"}");

    size_t rlen = strlen(response);
    if (rlen + 1 < sizeof response) {
        response[rlen] = '\n';
        response[rlen + 1] = '\0';
        rlen++;
    }
#ifdef _WIN32
    send(cfd, response, (int)rlen, 0);
#else
    (void)write(cfd, response, rlen);
#endif

    free(buf);
    CLOSESOCK(cfd);
    return NULL;
}

static volatile sig_atomic_t stop_flag = 0;

static void on_shutdown_signal(int sig) {
    (void)sig;
    stop_flag = 1;
}

#ifndef _WIN32
/* Без SA_RESTART accept прерывается сигналом — иначе после Ctrl+C процесс ждёт нового клиента. */
static void setup_signals(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_shutdown_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    (void)sigaction(SIGINT, &sa, NULL);
    (void)sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
}
#endif

int main(int argc, char **argv) {
    int port = DEFAULT_PORT;
    const char *conninfo = getenv("LMS_PGCONN");
    /* Дефолт под ваш сервер БД; пароль лучше передавать через LMS_PGCONN. */
    if (!conninfo || !*conninfo)
        conninfo = "host=pvot-cluster.tstu.tver.ru port=5432 dbname=lms user=mpi";

    if (argc >= 2)
        port = atoi(argv[1]);
    if (argc >= 3)
        conninfo = argv[2];

    winsock_once();

    if (db_init(conninfo) < 0) {
        fprintf(stderr, "db_init failed: %s\n", db_last_error());
        return 1;
    }

#ifdef _WIN32
    signal(SIGINT, on_shutdown_signal);
#else
    setup_signals();
#endif

    socket_t srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv == INVALID_SOCKET) {
        fprintf(stderr, "socket: %d\n", (int)SOCKERR);
        db_shutdown();
        return 1;
    }

    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);

    if (bind(srv, (struct sockaddr *)&addr, sizeof addr) == SOCKET_ERROR) {
        fprintf(stderr, "bind port %d failed: %d\n", port, (int)SOCKERR);
        CLOSESOCK(srv);
        db_shutdown();
        return 1;
    }
    if (listen(srv, 32) == SOCKET_ERROR) {
        fprintf(stderr, "listen failed\n");
        CLOSESOCK(srv);
        db_shutdown();
        return 1;
    }

    printf("LMS server listening on TCP %d (LMS_PGCONN or argv[2] for DB)\n", port);
    fprintf(stderr, "Остановка: Ctrl+C или kill -TERM <pid>. Уже запущенные потоки клиентов доработают запрос.\n");
    fflush(stderr);

    while (!stop_flag) {
        struct sockaddr_in cli;
        socklen_t clen = sizeof cli;
        socket_t cfd = accept(srv, (struct sockaddr *)&cli, &clen);
        if (cfd == INVALID_SOCKET) {
            if (stop_flag)
                break;
#ifndef _WIN32
            if (errno == EINTR)
                continue;
#endif
            continue;
        }

        client_arg_t *ca = (client_arg_t *)malloc(sizeof *ca);
        if (!ca) {
            CLOSESOCK(cfd);
            continue;
        }
        ca->fd = cfd;

        pthread_t th;
        if (pthread_create(&th, NULL, client_thread, ca) != 0) {
            free(ca);
            CLOSESOCK(cfd);
            continue;
        }
        pthread_detach(th);
    }

    fprintf(stderr, "LMS: останавливаюсь, порт %d и БД закрываются...\n", port);
    fflush(stderr);
    CLOSESOCK(srv);
    db_shutdown();
#ifdef _WIN32
    WSACleanup();
#endif
    fprintf(stderr, "LMS: выход (новые подключения не принимаются; отсоединённые потоки могут ещё кратко работать).\n");
    fflush(stderr);
    return 0;
}
