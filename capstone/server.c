#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "chat.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct User {
    char name[32];
    pid_t pid;
    int fd;
    int blocked;
    struct User *next;
} User;

typedef struct Letter {
    Packet packet;
    double due;
    struct Letter *next;
} Letter;

static User *users;
static Letter *mail;
static volatile sig_atomic_t stopping;

static void stop(int sig)
{
    (void)sig;
    stopping = 1;
}

static User *find_user(const char *name)
{
    for (User *u = users; u; u = u->next)
        if (!strcmp(u->name, name)) return u;
    return NULL;
}

static void remove_user(User **entry)
{
    User *u = *entry;
    char path[64];
    struct stat saved, current;
    if (reply_path(path, sizeof(path), u->pid) == 0 &&
        fstat(u->fd, &saved) == 0 && lstat(path, &current) == 0 &&
        saved.st_dev == current.st_dev && saved.st_ino == current.st_ino)
        unlink(path);
    close(u->fd);
    *entry = u->next;
    free(u);
}

static void check_users(void)
{
    User **entry = &users;
    while (*entry) {
        User *u = *entry;
        struct pollfd out = { .fd = u->fd, .events = 0 };
        poll(&out, 1, 0);
        if ((kill(u->pid, 0) < 0 && errno == ESRCH) ||
            (out.revents & (POLLERR | POLLHUP | POLLNVAL))) {
            remove_user(entry);
        } else {
            entry = &u->next;
        }
    }
}

static int enqueue(const Packet *p, double due)
{
    Letter *letter = malloc(sizeof(*letter));
    if (!letter) return -1;
    Letter **entry = &mail;
    while (*entry && (*entry)->due <= due) entry = &(*entry)->next;
    letter->packet = *p;
    letter->due = due;
    letter->next = *entry;
    *entry = letter;
    return 0;
}

static void notice(int fd, int kind, const char *text)
{
    Packet reply = { .kind = kind };
    snprintf(reply.text, sizeof(reply.text), "%s", text);
    if (send_packet(fd, &reply) < 0 && errno != EPIPE) perror("reply");
}

static void login(const Packet *p)
{
    char path[64];
    if (reply_path(path, sizeof(path), p->pid) < 0) return;
    int fd = open(path, O_WRONLY | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISFIFO(st.st_mode)) {
        close(fd);
        return;
    }
    check_users();
    for (User *u = users; u; u = u->next) {
        if (u->pid == p->pid || !strcmp(u->name, p->from)) {
            notice(fd, REFUSE, "Логин или сессия уже заняты");
            close(fd);
            return;
        }
    }
    User *u = calloc(1, sizeof(*u));
    if (!u) {
        notice(fd, REFUSE, "Недостаточно памяти");
        close(fd);
        return;
    }
    strcpy(u->name, p->from);
    u->pid = p->pid;
    u->fd = fd;
    u->next = users;
    users = u;
    notice(fd, INFO, "Вход выполнен");
}

static void handle(Packet p)
{
    if (p.pid <= 0 || !memchr(p.from, 0, sizeof(p.from)) ||
        !valid_name(p.from)) return;
    if (p.kind == LOGIN) {
        login(&p);
        return;
    }
    User **entry = &users;
    while (*entry && (*entry)->pid != p.pid) entry = &(*entry)->next;
    User *u = *entry;
    if (!u || strcmp(u->name, p.from)) return;
    if (p.kind == LOGOUT) {
        remove_user(entry);
        return;
    }
    if (p.kind != SEND || p.delay < 0 || !memchr(p.to, 0, sizeof(p.to)) ||
        !valid_name(p.to) || !memchr(p.text, 0, sizeof(p.text)) || !p.text[0]) {
        notice(u->fd, INFO, "Некорректное сообщение");
        return;
    }
    p.kind = MESSAGE;
    if (enqueue(&p, now_seconds() + p.delay) < 0) {
        notice(u->fd, INFO, "Недостаточно памяти");
        return;
    }
    Packet ack = { .kind = INFO, .pid = u->pid };
    strcpy(ack.to, u->name);
    strcpy(ack.text, "Сообщение принято");
    if (enqueue(&ack, 0) < 0) notice(u->fd, INFO, ack.text);
}

static int deliver(void)
{
    double now = now_seconds();
    int timeout = 1000;
    for (User *u = users; u; u = u->next) u->blocked = 0;
    Letter **entry = &mail;
    while (*entry) {
        Letter *letter = *entry;
        if (letter->due > now) {
            double ms = (letter->due - now) * 1000;
            if (ms < timeout) timeout = (int)ms + 1;
            break;
        }
        Packet *p = &letter->packet;
        User *u = find_user(p->to);
        int session_ended = p->kind == INFO && (!u || u->pid != p->pid);
        if (session_ended || (u && !u->blocked && send_packet(u->fd, p) == 0)) {
            *entry = letter->next;
            free(letter);
        } else {
            if (u) {
                u->blocked = 1;
                timeout = 50;
            }
            entry = &letter->next;
        }
    }
    return timeout;
}

static int run(int input)
{
    struct pollfd in = { .fd = input, .events = POLLIN };
    while (!stopping) {
        int timeout = deliver();
        int ready = poll(&in, 1, timeout);
        if (ready < 0) {
            if (errno == EINTR) continue;
            perror("poll");
            return 1;
        }
        if (ready) {
            Packet p;
            if (read_packet(input, &p) != 1) {
                if (errno == EINTR || errno == EAGAIN) continue;
                perror("read requests");
                return 1;
            }
            handle(p);
        } else {
            check_users();
        }
    }
    return 0;
}

int main(void)
{
    struct sigaction action = { .sa_handler = stop };
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) < 0 ||
        sigaction(SIGTERM, &action, NULL) < 0 || signal(SIGPIPE, SIG_IGN) == SIG_ERR ||
        setup_dir() < 0) {
        perror("server setup");
        return 1;
    }
    int lock = open("lock", O_RDWR | O_CREAT | O_NOFOLLOW, 0600);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) < 0) {
        perror("server lock");
        return 1;
    }
    struct stat st;
    if (lstat("requests", &st) == 0 && S_ISFIFO(st.st_mode) && unlink("requests") < 0) {
        perror("unlink requests");
        return 1;
    }
    if (mkfifo("requests", 0600) < 0) {
        perror("mkfifo requests");
        return 1;
    }
    int input = open("requests", O_RDONLY | O_NONBLOCK);
    int writer = open("requests", O_WRONLY | O_NONBLOCK);
    int result = 1;
    if (input < 0 || writer < 0) perror("open requests");
    else {
        puts("Сервер запущен");
        fflush(stdout);
        result = run(input);
    }
    if (writer >= 0) close(writer);
    if (input >= 0) close(input);
    unlink("requests");
    while (users) remove_user(&users);
    while (mail) {
        Letter *next = mail->next;
        free(mail);
        mail = next;
    }
    close(lock);
    return result;
}
