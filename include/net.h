#ifndef NET_H
#define NET_H

#include <netinet/in.h>
#include <stddef.h>

#include "message.h"
#include "error_code.h"

// ipv4 only, port as in argv
ErrorCode net_bind(const char* address, const char* port, int* fd);
// server gets the address to send to
ErrorCode net_open(const char* address, const char* port, int* fd, struct sockaddr_in* server);

int net_can_read(int fd);
int net_same_address(const struct sockaddr_in* a, const struct sockaddr_in* b);
// "ip:port"
void net_address_string(const struct sockaddr_in* address, char* buffer, size_t size);

ErrorCode net_send_to(int fd, const struct sockaddr_in* to, const Message* message);
ErrorCode net_receive_from(int fd, Message* message, struct sockaddr_in* from, int timeout_ms);

#endif //NET_H
