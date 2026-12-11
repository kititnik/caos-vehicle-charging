#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "net.h"

#define BUFFER_SIZE 1024
#define KEEPALIVE_SECS 2

static void send_type(int fd, const struct sockaddr_in* server, MessageType type);
static void on_interrupt(int signum);

static volatile sig_atomic_t interrupted = 0;

int main(int argc, char** argv) {
    const char* address = NULL;
    const char* port = NULL;

    int valid = argc % 2 == 1;
    for (int i = 1; valid && i < argc; i += 2) {
        if (strcmp(argv[i], "--address") == 0) {
            address = argv[i + 1];
        } else if (strcmp(argv[i], "--port") == 0) {
            port = argv[i + 1];
        } else {
            valid = 0;
        }
    }
    if (!valid || address == NULL || port == NULL) {
        fprintf(stderr, "Usage: %s --address <ip> --port <port>\n", argv[0]);
        return 1;
    }

    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = on_interrupt;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) != 0 || sigaction(SIGTERM, &action, NULL) != 0) {
        fprintf(stderr, "cannot install interrupt handler\n");
        return 1;
    }

    int fd;
    struct sockaddr_in server;
    if (net_open(address, port, &fd, &server) != ERR_OK) {
        fprintf(stderr, "cannot open socket for %s:%s\n", address, port);
        return 1;
    }

    // watch again every few seconds or the server forgets us
    char buffer[BUFFER_SIZE];
    time_t last_watch = 0;
    while (!interrupted) {
        if (time(NULL) - last_watch >= KEEPALIVE_SECS) {
            send_type(fd, &server, MSG_WATCH);
            last_watch = time(NULL);
        }
        fd_set set;
        FD_ZERO(&set);
        FD_SET(fd, &set);
        struct timeval timeout = {1, 0};
        if (select(fd + 1, &set, NULL, NULL, &timeout) <= 0) {
            continue;
        }

        struct sockaddr_in from;
        socklen_t size = sizeof(from);
        ssize_t done = recvfrom(fd, buffer, sizeof(buffer), 0, (struct sockaddr*)&from, &size);
        if (done < 0 && errno == EINTR) {
            continue;
        }
        if (done < 0 || !net_same_address(&from, &server)) {
            continue;
        }
        if (done == 0) {
            printf("соединение с сервером закрыто\n");
            close(fd);
            return 0;
        }
        write(STDOUT_FILENO, buffer, (size_t)done);
    }
    send_type(fd, &server, MSG_BYE);
    close(fd);
    return 0;
}

static void send_type(int fd, const struct sockaddr_in* server, MessageType type) {
    Message message;
    memset(&message, 0, sizeof(message));
    message.type = type;
    net_send_to(fd, server, &message);
}

static void on_interrupt(int signum) {
    interrupted = signum;
}
