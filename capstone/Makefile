CFLAGS = -std=c11 -O2 -Wall -Wextra -Wpedantic

all: server client

server: server.c chat.c chat.h
	$(CC) $(CFLAGS) server.c chat.c -o server

client: client.c chat.c chat.h
	$(CC) $(CFLAGS) client.c chat.c -o client

.PHONY: all
