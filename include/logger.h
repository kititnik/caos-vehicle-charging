#ifndef LOGGER_H
#define LOGGER_H

#include <netinet/in.h>

#include "error_code.h"

#define MAX_WATCHERS 16

typedef struct Logger {
    int console_fd;
    int file_fd;
    // server socket or -1, not owned
    int watch_fd;
    struct sockaddr_in watchers[MAX_WATCHERS];
    int watchers_count;
    // points at sim.now for timestamps
    const int* now;
} Logger;

ErrorCode logger_init(Logger* logger, const int* now, const char* file_path);
void logger_close(Logger* logger);
void logger_write(const Logger* logger, const char* format, ...);

#endif //LOGGER_H
