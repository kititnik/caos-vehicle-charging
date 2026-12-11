#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "config_file.h"
#include "net.h"
#include "remote.h"
#include "sim_context.h"
#include "stats.h"

#define PEER_SIZE 64
#define WATCHER_TIMEOUT_SECS 10
#define END_REPEATS 3

typedef struct Server {
    Config config;
    Logger logger;
    Station station;
    SimContext sim;
    // cars first, then chargers
    Remote* remotes;
    int remotes_count;
    int fd;
    int failed;
    // last watch from the observer, same order as logger.watchers
    time_t watcher_seen[MAX_WATCHERS];
} Server;

typedef enum {
    OPENED_NOTHING,
    OPENED_CONFIG,
    OPENED_LOGGER,
    OPENED_STATION,
    OPENED_SIM,
    OPENED_REMOTES,
    OPENED_SOCKET
} Opened;

static ErrorCode start_server(Server* server, const char* config_path, const char* address, const char* port);
static void stop_server(Server* server, Opened opened);
static ErrorCode subscribe_all(Server* server);
static ErrorCode accept_all(Server* server);
static ErrorCode accept_one(Server* server, int* joined);
static void accept_waiting(Server* server);
static void watch(Server* server, const struct sockaddr_in* from);
static void bye(Server* server, const struct sockaddr_in* from);
static void remove_watcher(Server* server, int i, const char* why);
static void drop_gone_watchers(Server* server);
static void send_close(Server* server, const struct sockaddr_in* to);
static Remote* find_slot(Server* server, const Message* hello, const struct sockaddr_in* from);
static void send_end(Server* server);
static const char* config_error_message(ErrorCode error);
static const char* end_reason(const Server* server);
static void on_interrupt(int signum);

static volatile sig_atomic_t interrupted = 0;

int main(int argc, char** argv) {
    const char* config_path = NULL;
    const char* address = NULL;
    const char* port = NULL;

    int valid = argc % 2 == 1;
    for (int i = 1; valid && i < argc; i += 2) {
        if (strcmp(argv[i], "--config") == 0) {
            config_path = argv[i + 1];
        } else if (strcmp(argv[i], "--address") == 0) {
            address = argv[i + 1];
        } else if (strcmp(argv[i], "--port") == 0) {
            port = argv[i + 1];
        } else {
            valid = 0;
        }
    }
    if (!valid || config_path == NULL || address == NULL || port == NULL) {
        fprintf(stderr, "Usage: %s --config <file> --address <ip> --port <port>\n", argv[0]);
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

    Server server;
    if (start_server(&server, config_path, address, port) != ERR_OK) {
        return 1;
    }

    logger_write(&server.logger, "ожидание участников на %s:%s: %d", address, port, server.remotes_count);
    ErrorCode error = accept_all(&server);
    if (error == ERR_OK) {
        logger_write(&server.logger, "все участники подключились");
    } else if (error != ERR_INTERRUPTED) {
        logger_write(&server.logger, "ошибка приёма подключений");
        server.failed = 1;
    }

    while (error == ERR_OK && !interrupted && !server.failed && !sim_is_finished(&server.sim)) {
        accept_waiting(&server);
        drop_gone_watchers(&server);
        sim_tick(&server.sim);
        usleep(server.sim.display_delay_ms * 1000);
    }
    if (interrupted) {
        logger_write(&server.logger, "моделирование прервано пользователем");
    }
    stats_print(&server.sim, end_reason(&server));

    // clients get the final state and exit, sent a few times in case some get lost
    for (int i = 0; i < END_REPEATS; i++) {
        send_end(&server);
    }
    int code = interrupted ? 128 + interrupted : (server.failed ? 1 : 0);
    stop_server(&server, OPENED_SOCKET);
    return code;
}

// on failure prints why and leaves nothing behind
static ErrorCode start_server(Server* server, const char* config_path, const char* address, const char* port) {
    memset(server, 0, sizeof(*server));
    int error_line;
    ErrorCode error = config_file_load(&server->config, config_path, &error_line);
    if (error != ERR_OK) {
        if (error_line > 0) {
            fprintf(stderr, "%s:%d: %s\n", config_path, error_line, config_error_message(error));
        } else {
            fprintf(stderr, "%s: %s\n", config_path, config_error_message(error));
        }
        return error;
    }

    Opened opened = OPENED_CONFIG;
    error = logger_init(&server->logger, &server->sim.now, server->config.log_path);
    if (error != ERR_OK) {
        fprintf(stderr, "%s: cannot open log file\n", server->config.log_path);
    } else {
        opened = OPENED_LOGGER;
        error = station_init(&server->station, &server->config, &server->logger);
        if (error != ERR_OK) {
            fprintf(stderr, "cannot initialize station\n");
        }
    }
    if (error == ERR_OK) {
        opened = OPENED_STATION;
        error = sim_init(&server->sim, &server->config, &server->station, &server->logger);
        if (error != ERR_OK) {
            fprintf(stderr, "cannot initialize simulation\n");
        }
    }
    if (error == ERR_OK) {
        opened = OPENED_SIM;
        error = subscribe_all(server);
        if (error != ERR_OK) {
            fprintf(stderr, "cannot subscribe participants\n");
        }
    }
    if (error == ERR_OK) {
        opened = OPENED_REMOTES;
        error = net_bind(address, port, &server->fd);
        if (error != ERR_OK) {
            fprintf(stderr, "cannot bind %s:%s\n", address, port);
        }
        server->logger.watch_fd = server->fd;
    }
    if (error != ERR_OK) {
        stop_server(server, opened);
    }
    return error;
}

static void stop_server(Server* server, Opened opened) {
    if (opened >= OPENED_SOCKET) {
        close(server->fd);
    }
    free(server->remotes);
    if (opened >= OPENED_SIM) {
        sim_destroy(&server->sim);
    }
    if (opened >= OPENED_STATION) {
        station_destroy(&server->station);
    }
    if (opened >= OPENED_LOGGER) {
        logger_close(&server->logger);
    }
    config_destroy(&server->config);
}

// cars and chargers are remote, the station runs here
static ErrorCode subscribe_all(Server* server) {
    int cars_count = server->config.cars_count;
    server->remotes_count = cars_count + server->config.chargers_count;
    server->remotes = malloc((size_t)server->remotes_count * sizeof(Remote));
    if (server->remotes == NULL) {
        return ERR_OUT_OF_MEMORY;
    }
    for (int i = 0; i < server->remotes_count; i++) {
        server->remotes[i].fd = -1;
        server->remotes[i].index = i < cars_count ? i : i - cars_count;
    }

    ErrorCode error = ERR_OK;
    for (int i = 0; i < cars_count && error == ERR_OK; i++) {
        error = sim_subscribe(&server->sim, &server->remotes[i], remote_vehicle_on_tick, ORDER_VEHICLE);
    }
    if (error == ERR_OK) {
        error = sim_subscribe(&server->sim, &server->station, station_on_tick, ORDER_STATION);
    }
    for (int i = cars_count; i < server->remotes_count && error == ERR_OK; i++) {
        error = sim_subscribe(&server->sim, &server->remotes[i], remote_charger_on_tick, ORDER_CHARGER);
    }
    return error;
}

// until every slot is taken
static ErrorCode accept_all(Server* server) {
    int joined = 0;
    ErrorCode error = ERR_OK;
    while (error == ERR_OK && joined < server->remotes_count && !interrupted) {
        error = accept_one(server, &joined);
    }
    return interrupted ? ERR_INTERRUPTED : error;
}

// bad packets are just dropped
// a gone car or charger can come back into its old slot
static ErrorCode accept_one(Server* server, int* joined) {
    Message message;
    struct sockaddr_in from;
    ErrorCode error = net_receive_from(server->fd, &message, &from, -1);
    if (error == ERR_INTERRUPTED) {
        return error;
    }
    if (error == ERR_OK && message.type == MSG_WATCH) {
        watch(server, &from);
    }
    if (error == ERR_OK && message.type == MSG_BYE) {
        bye(server, &from);
    }
    if (error != ERR_OK || message.type != MSG_HELLO) {
        return ERR_OK;
    }

    char peer[PEER_SIZE];
    net_address_string(&from, peer, sizeof(peer));
    Remote* remote = find_slot(server, &message, &from);
    if (remote == NULL) {
        logger_write(&server->logger, "подключение %s отклонено", peer);
        return ERR_OK;
    }

    TickOrder role = message.role;
    memset(&message, 0, sizeof(message));
    message.type = MSG_WELCOME;
    message.role = role;
    message.index = remote->index;
    message.now = server->sim.now;
    message.tick_duration = server->sim.tick_duration;
    if (role == ORDER_VEHICLE) {
        message.vehicle = server->config.cars[remote->index];
    } else {
        message.charger = server->config.chargers[remote->index];
    }
    error = net_send_to(server->fd, &from, &message);
    if (error != ERR_OK) {
        return error == ERR_INTERRUPTED ? error : ERR_OK;
    }
    if (remote->fd >= 0) {
        return ERR_OK;
    }

    remote->fd = server->fd;
    remote->address = from;
    if (role == ORDER_CHARGER) {
        server->config.chargers[remote->index].offline = 0;
    }
    (*joined)++;
    if (role == ORDER_VEHICLE) {
        logger_write(&server->logger, "машина %d подключилась (%s)", remote->index + 1, peer);
    } else {
        logger_write(&server->logger, "устройство %d подключилось (%s)", remote->index + 1, peer);
    }
    return ERR_OK;
}

static void accept_waiting(Server* server) {
    int joined = 0;
    while (net_can_read(server->fd) && accept_one(server, &joined) == ERR_OK) {
    }
}

// first watch adds the observer, the next ones are keepalive
static void watch(Server* server, const struct sockaddr_in* from) {
    Logger* logger = &server->logger;
    for (int i = 0; i < logger->watchers_count; i++) {
        if (net_same_address(&logger->watchers[i], from)) {
            server->watcher_seen[i] = time(NULL);
            return;
        }
    }
    char peer[PEER_SIZE];
    net_address_string(from, peer, sizeof(peer));
    if (logger->watchers_count == MAX_WATCHERS) {
        logger_write(logger, "наблюдатель %s отклонён: уже %d", peer, MAX_WATCHERS);
        send_close(server, from);
        return;
    }
    logger->watchers[logger->watchers_count] = *from;
    server->watcher_seen[logger->watchers_count] = time(NULL);
    logger->watchers_count++;
    logger_write(logger, "наблюдатель подключился (%s)", peer);
}

// an observer or a client leaves
static void bye(Server* server, const struct sockaddr_in* from) {
    for (int i = 0; i < server->logger.watchers_count; i++) {
        if (net_same_address(&server->logger.watchers[i], from)) {
            remove_watcher(server, i, "отключился");
            return;
        }
    }
    for (int i = 0; i < server->remotes_count; i++) {
        Remote* remote = &server->remotes[i];
        if (remote->fd < 0 || !net_same_address(&remote->address, from)) {
            continue;
        }
        remote->fd = -1;
        if (i < server->config.cars_count) {
            logger_write(&server->logger, "машина %d отключилась", remote->index + 1);
        } else {
            logger_write(&server->logger, "устройство %d отключилось", remote->index + 1);
        }
        return;
    }
}

static void remove_watcher(Server* server, int i, const char* why) {
    Logger* logger = &server->logger;
    char peer[PEER_SIZE];
    net_address_string(&logger->watchers[i], peer, sizeof(peer));
    logger->watchers_count--;
    logger->watchers[i] = logger->watchers[logger->watchers_count];
    server->watcher_seen[i] = server->watcher_seen[logger->watchers_count];
    logger_write(logger, "наблюдатель %s (%s)", why, peer);
}

static void drop_gone_watchers(Server* server) {
    time_t now = time(NULL);
    for (int i = server->logger.watchers_count - 1; i >= 0; i--) {
        if (now - server->watcher_seen[i] > WATCHER_TIMEOUT_SECS) {
            remove_watcher(server, i, "не отвечает, отключён");
        }
    }
}

// empty datagram tells the observer to exit
static void send_close(Server* server, const struct sockaddr_in* to) {
    sendto(server->fd, "", 0, 0, (const struct sockaddr*)to, sizeof(*to));
}

// slot for the role and index from hello, NULL if wrong or taken by someone else
static Remote* find_slot(Server* server, const Message* hello, const struct sockaddr_in* from) {
    if (hello->index < 0) {
        return NULL;
    }
    int cars_count = server->config.cars_count;
    Remote* remote = NULL;
    if (hello->role == ORDER_VEHICLE && hello->index < cars_count) {
        remote = &server->remotes[hello->index];
    } else if (hello->role == ORDER_CHARGER && hello->index < server->config.chargers_count) {
        remote = &server->remotes[cars_count + hello->index];
    }
    if (remote == NULL || (remote->fd >= 0 && !net_same_address(&remote->address, from))) {
        return NULL;
    }
    return remote;
}

// errors do not matter
static void send_end(Server* server) {
    int cars_count = server->config.cars_count;
    for (int i = 0; i < server->remotes_count; i++) {
        Remote* remote = &server->remotes[i];
        if (remote->fd < 0) {
            continue;
        }
        Message message;
        memset(&message, 0, sizeof(message));
        message.type = MSG_END;
        message.index = remote->index;
        message.now = server->sim.now;
        if (i < cars_count) {
            message.vehicle = server->config.cars[remote->index];
        } else {
            message.charger = server->config.chargers[remote->index];
        }
        net_send_to(remote->fd, &remote->address, &message);
    }
    for (int i = 0; i < server->logger.watchers_count; i++) {
        send_close(server, &server->logger.watchers[i]);
    }
}

static const char* end_reason(const Server* server) {
    if (interrupted) {
        return "прервано пользователем";
    }
    if (server->failed) {
        return "ошибка сети";
    }
    if (server->sim.mode == MODE_LIMITED && server->sim.now >= server->sim.period_time) {
        return "окончание периода";
    }
    return "все машины обслужены";
}

static void on_interrupt(int signum) {
    interrupted = signum;
}

static const char* config_error_message(ErrorCode error) {
    switch (error) {
        case ERR_FILE_OPEN:
            return "cannot open file";
        case ERR_FILE_READ:
            return "cannot read file";
        case ERR_OUT_OF_MEMORY:
            return "out of memory";
        case ERR_CONFIG_SYNTAX:
            return "syntax error";
        case ERR_CONFIG_VALUE:
            return "invalid value";
        case ERR_CONFIG_MISSING:
            return "missing required parameters";
        default:
            return "unknown error";
    }
}
