#include "net.h"

#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

static ErrorCode make_address(struct sockaddr_in* result, const char* address, const char* port);

ErrorCode net_bind(const char* address, const char* port, int* fd) {
    struct sockaddr_in result;
    ErrorCode error = make_address(&result, address, port);
    if (error != ERR_OK) {
        return error;
    }

    *fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (*fd < 0) {
        return ERR_NETWORK;
    }
    int yes = 1;
    setsockopt(*fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    if (bind(*fd, (struct sockaddr*)&result, sizeof(result)) != 0) {
        close(*fd);
        *fd = -1;
        return ERR_NETWORK;
    }
    return ERR_OK;
}

ErrorCode net_open(const char* address, const char* port, int* fd, struct sockaddr_in* server) {
    ErrorCode error = make_address(server, address, port);
    if (error != ERR_OK) {
        return error;
    }
    *fd = socket(AF_INET, SOCK_DGRAM, 0);
    return *fd < 0 ? ERR_NETWORK : ERR_OK;
}

int net_can_read(int fd) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    struct timeval timeout = {0, 0};
    return select(fd + 1, &set, NULL, NULL, &timeout) > 0;
}

int net_same_address(const struct sockaddr_in* a, const struct sockaddr_in* b) {
    return a->sin_addr.s_addr == b->sin_addr.s_addr && a->sin_port == b->sin_port;
}

void net_address_string(const struct sockaddr_in* address, char* buffer, size_t size) {
    snprintf(buffer, size, "%s:%d", inet_ntoa(address->sin_addr), ntohs(address->sin_port));
}

ErrorCode net_send_to(int fd, const struct sockaddr_in* to, const Message* message) {
    ssize_t done = sendto(fd, message, sizeof(*message), 0, (const struct sockaddr*)to, sizeof(*to));
    if (done < 0 && errno == EINTR) {
        return ERR_INTERRUPTED;
    }
    return done == (ssize_t)sizeof(*message) ? ERR_OK : ERR_NETWORK;
}

ErrorCode net_receive_from(int fd, Message* message, struct sockaddr_in* from, int timeout_ms) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    struct timeval timeout = {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
    int ready = select(fd + 1, &set, NULL, NULL, timeout_ms < 0 ? NULL : &timeout);
    if (ready < 0) {
        return errno == EINTR ? ERR_INTERRUPTED : ERR_NETWORK;
    }
    if (ready == 0) {
        return ERR_TIMEOUT;
    }

    socklen_t size = sizeof(*from);
    ssize_t done = recvfrom(fd, message, sizeof(*message), 0, (struct sockaddr*)from, &size);
    if (done < 0) {
        return errno == EINTR ? ERR_INTERRUPTED : ERR_NETWORK;
    }
    return done == (ssize_t)sizeof(*message) ? ERR_OK : ERR_NETWORK;
}

static ErrorCode make_address(struct sockaddr_in* result, const char* address, const char* port) {
    char* end;
    long number = strtol(port, &end, 10);
    if (end == port || *end != '\0' || number < 1 || number > 65535) {
        return ERR_INVALID_ARGUMENT;
    }
    memset(result, 0, sizeof(*result));
    result->sin_family = AF_INET;
    result->sin_port = htons((unsigned short)number);
    result->sin_addr.s_addr = inet_addr(address);
    if (result->sin_addr.s_addr == INADDR_NONE) {
        return ERR_INVALID_ARGUMENT;
    }
    return ERR_OK;
}
