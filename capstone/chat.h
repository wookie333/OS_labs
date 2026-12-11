#ifndef CHAT_H
#define CHAT_H

#include <stddef.h>
#include <sys/types.h>

enum Kind { LOGIN = 1, LOGOUT, SEND, INFO, MESSAGE, REFUSE };

typedef struct {
    int kind;
    pid_t pid;
    int delay;
    char from[32];
    char to[32];
    char text[384];
} Packet;

int setup_dir(void);
int valid_name(const char *name);
int reply_path(char *buf, size_t size, pid_t pid);
int send_packet(int fd, const Packet *packet);
int read_packet(int fd, Packet *packet);
double now_seconds(void);

#endif
