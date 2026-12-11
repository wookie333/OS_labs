#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "chat.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

_Static_assert(sizeof(Packet) <= _POSIX_PIPE_BUF, "packet must fit in one FIFO write");

int setup_dir(void)
{
    char path[64];
    snprintf(path, sizeof(path), "/tmp/os-chat-%lu", (unsigned long)getuid());
    const char *dir = getenv("OS_CHAT_DIR");
    if (!dir || !*dir) dir = path;
    if (mkdir(dir, 0700) == -1 && errno != EEXIST) return -1;

    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (fd == -1) return -1;
    struct stat st;
    int result = fstat(fd, &st);
    if (result == 0 && (st.st_uid != getuid() || (st.st_mode & 077))) {
        errno = EACCES;
        result = -1;
    }
    if (result == 0) result = fchdir(fd);
    if (result == -1) {
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    return close(fd);
}

int valid_name(const char *name)
{
    size_t n = strnlen(name, sizeof(((Packet *)0)->from));
    if (n == 0 || n >= sizeof(((Packet *)0)->from)) return 0;
    return strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == n;
}

int reply_path(char *buf, size_t size, pid_t pid)
{
    int n = snprintf(buf, size, "reply-%ld", (long)pid);
    if (n >= 0 && (size_t)n < size) return 0;
    errno = ENAMETOOLONG;
    return -1;
}

int send_packet(int fd, const Packet *packet)
{
    ssize_t n;
    do {
        n = write(fd, packet, sizeof(*packet));
    } while (n < 0 && errno == EINTR);
    if (n == sizeof(*packet)) return 0;
    if (n >= 0) errno = EIO;
    return -1;
}

int read_packet(int fd, Packet *packet)
{
    ssize_t n;
    do {
        n = read(fd, packet, sizeof(*packet));
    } while (n < 0 && errno == EINTR);
    if (n == sizeof(*packet)) return 1;
    if (n == 0) return 0;
    if (n > 0) errno = EPROTO;
    return -1;
}

double now_seconds(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) == -1) {
        perror("clock_gettime");
        exit(1);
    }
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}
