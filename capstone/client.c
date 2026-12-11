#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "chat.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int requests = -1;
static int login_sent;
static Packet user;
static char path[64];
static volatile sig_atomic_t stopped;

static void stop(int sig)
{
    (void)sig;
    stopped = 1;
}

static void leave(void)
{
    if (login_sent) {
        user.kind = LOGOUT;
        send_packet(requests, &user);
    }
    unlink(path);
}

static char *word(char **rest)
{
    char *start = *rest + strspn(*rest, " \t");
    char *end = start + strcspn(start, " \t");
    if (*end) *end++ = '\0';
    *rest = end;
    return *start ? start : NULL;
}

static int command(char *line)
{
    char *rest = line;
    char *cmd = word(&rest);
    if (!cmd) return 0;
    if (!strcmp(cmd, "/quit") && rest[strspn(rest, " \t")] == 0) return 1;

    Packet p = user;
    p.kind = SEND;
    if (!strcmp(cmd, "/after")) {
        char *seconds = word(&rest);
        char *end;
        errno = 0;
        long n = seconds ? strtol(seconds, &end, 10) : -1;
        if (n < 0 || n > INT_MAX || errno || *end) goto usage;
        p.delay = (int)n;
    } else if (strcmp(cmd, "/send")) {
        goto usage;
    }
    char *to = word(&rest);
    if (!to || !valid_name(to)) goto usage;
    rest += strspn(rest, " \t");
    if (!*rest || strlen(rest) >= sizeof(p.text)) goto usage;
    strcpy(p.to, to);
    strcpy(p.text, rest);
    if (send_packet(requests, &p) == 0) return 0;
    if (errno == EAGAIN) {
        fputs("Канал заполнен, повторите отправку.\n", stderr);
        return 0;
    }
    perror("write requests");
    return -1;

usage:
    fputs("Команды: /send ЛОГИН ТЕКСТ, /after СЕКУНДЫ ЛОГИН ТЕКСТ, /quit\n", stderr);
    return 0;
}

static int session(int inbox)
{
    char line[512];
    size_t used = 0;
    int online = 0;
    int leaving = 0;
    double deadline = now_seconds() + 5;
    while (!stopped) {
        struct pollfd fds[] = {{inbox, POLLIN, 0}, {online && !leaving ? STDIN_FILENO : -1, POLLIN, 0}};
        if ((!online || leaving) && now_seconds() >= deadline) {
            fputs("Сервер не подтвердил запрос вовремя.\n", stderr);
            return 1;
        }
        int ready = poll(fds, 2, 500);
        if (ready < 0) {
            if (errno == EINTR) continue;
            perror("poll");
            return 1;
        }
        if (fds[0].revents || (online && ready == 0)) {
            Packet p;
            int n = read_packet(inbox, &p);
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (n == 0 && leaving) return 0;
            if (n != 1) {
                fputs("Связь с сервером закрыта.\n", stderr);
                return 1;
            }
            p.text[sizeof(p.text) - 1] = '\0';
            p.from[sizeof(p.from) - 1] = '\0';
            if (p.kind == REFUSE) {
                fprintf(stderr, "%s\n", p.text);
                if (!online) return 1;
            } else if (p.kind == INFO) {
                if (!online) printf("Вход: %s\n", user.from);
                online = 1;
                puts(p.text);
            } else if (p.kind == MESSAGE) {
                printf("%s: %s\n", p.from, p.text);
            }
        }
        if (fds[1].revents) {
            char chunk[512];
            ssize_t n = read(STDIN_FILENO, chunk, sizeof(chunk));
            if (n < 0) {
                if (errno == EINTR) continue;
                perror("read stdin");
                return 1;
            }
            for (ssize_t i = 0; i < n || (n == 0 && used && i == 0); i++) {
                char c = n ? chunk[i] : '\n';
                if (c == '\n') {
                    if (used == sizeof(line)) {
                        fputs("Команда слишком длинная или содержит нулевой байт.\n", stderr);
                    } else {
                        if (used && line[used - 1] == '\r') used--;
                        line[used] = '\0';
                        int result = command(line);
                        if (result < 0) return 1;
                        if (result > 0) {
                            leaving = 1;
                            break;
                        }
                    }
                    used = 0;
                } else if (c == '\0') {
                    used = sizeof(line);
                } else if (used < sizeof(line)) {
                    line[used++] = c;
                }
            }
            if (n == 0) leaving = 1;
            if (leaving) {
                user.kind = LOGOUT;
                if (send_packet(requests, &user) < 0) {
                    perror("logout");
                    return 1;
                }
                login_sent = 0;
                deadline = now_seconds() + 5;
            }
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 2 || !valid_name(argv[1])) {
        fprintf(stderr, "Использование: %s ЛОГИН\n", argv[0]);
        return 1;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    user.pid = getpid();
    user.kind = LOGIN;
    strcpy(user.from, argv[1]);
    if (setup_dir() < 0 || reply_path(path, sizeof(path), user.pid) < 0) {
        perror("chat directory");
        return 1;
    }
    if (unlink(path) < 0 && errno != ENOENT) {
        perror("unlink inbox");
        return 1;
    }
    if (mkfifo(path, 0600) < 0) {
        perror("mkfifo inbox");
        return 1;
    }
    atexit(leave);
    int inbox = open(path, O_RDONLY | O_NONBLOCK);
    if (inbox < 0) {
        perror("open inbox");
        return 1;
    }
    requests = open("requests", O_WRONLY | O_NONBLOCK | O_NOFOLLOW);
    if (requests < 0 || send_packet(requests, &user) < 0) {
        perror("Подключение к серверу");
        return 1;
    }
    login_sent = 1;
    return session(inbox);
}
