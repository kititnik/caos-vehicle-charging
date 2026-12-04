#include "remote.h"

#include <string.h>
#include <time.h>

#include "net.h"

#define EPS 1e-9
#define REPLY_TIMEOUT_MS 500
#define ATTEMPTS 3

static int exchange(Remote* remote, SimContext* sim, Message* message, MessageType answer_type, const char* name);
static ErrorCode receive_reply(Remote* remote, int now, MessageType answer_type, Message* message);
static void disconnect(Remote* remote);

// send the car its state, get back what it decided, a gone car does nothing
void remote_vehicle_on_tick(void* self, SimContext* sim) {
    Remote* remote = (Remote*)self;
    Vehicle* vehicle = &sim->cars[remote->index];

    Message message;
    memset(&message, 0, sizeof(message));
    message.vehicle = *vehicle;
    if (exchange(remote, sim, &message, MSG_ACTION, "машиной")) {
        vehicle_act(vehicle, message.action, sim);
    }
}

// send the charger its state and car, get back the new charge, a gone charger does nothing
void remote_charger_on_tick(void* self, SimContext* sim) {
    Remote* remote = (Remote*)self;
    Charger* charger = &sim->station->chargers[remote->index];

    Message message;
    memset(&message, 0, sizeof(message));
    message.charger = *charger;
    if (!charger_is_free(charger)) {
        message.vehicle = sim->cars[charger->vehicle_index];
    }
    if (!exchange(remote, sim, &message, MSG_RESULT, "устройством")) {
        charger->offline = remote->fd < 0;
        return;
    }
    if (charger_is_free(charger)) {
        return;
    }

    Vehicle* vehicle = &sim->cars[charger->vehicle_index];
    double charge = message.vehicle.current_charge;
    double most = vehicle->current_charge + charger->allocated_power * sim->tick_duration + EPS;
    if (!(charge >= vehicle->current_charge && charge <= most && charge <= vehicle->target_charge)) {
        logger_write(sim->logger, "устройство %d прислало неверный заряд, отключено", charger->id);
        disconnect(remote);
        charger->offline = 1;
        return;
    }
    vehicle->current_charge = charge;
    charger_complete_tick(charger, vehicle, charge == vehicle->target_charge, sim);
}

// 0 if the client is gone or did not answer
static int exchange(Remote* remote, SimContext* sim, Message* message, MessageType answer_type, const char* name) {
    if (remote->fd < 0) {
        return 0;
    }
    message->type = MSG_TICK;
    message->index = remote->index;
    message->now = sim->now;

    Message tick = *message;
    for (int i = 0; i < ATTEMPTS; i++) {
        ErrorCode error = net_send_to(remote->fd, &remote->address, &tick);
        if (error == ERR_OK) {
            error = receive_reply(remote, sim->now, answer_type, message);
        }
        if (error == ERR_OK) {
            return 1;
        }
        if (error == ERR_INTERRUPTED) {
            return 0;
        }
    }
    logger_write(sim->logger, "связь с %s %d потеряна, ждём переподключения", name, remote->index + 1);
    disconnect(remote);
    return 0;
}

// skips packets from others and late answers
static ErrorCode receive_reply(Remote* remote, int now, MessageType answer_type, Message* message) {
    struct timespec start, current;
    clock_gettime(CLOCK_MONOTONIC, &start);
    while (1) {
        clock_gettime(CLOCK_MONOTONIC, &current);
        int left = REPLY_TIMEOUT_MS - (int)((current.tv_sec - start.tv_sec) * 1000 +
                                            (current.tv_nsec - start.tv_nsec) / 1000000);
        if (left <= 0) {
            return ERR_TIMEOUT;
        }
        struct sockaddr_in from;
        ErrorCode error = net_receive_from(remote->fd, message, &from, left);
        if (error == ERR_INTERRUPTED || error == ERR_TIMEOUT) {
            return error;
        }
        if (error == ERR_OK && net_same_address(&from, &remote->address) &&
            message->type == answer_type && message->now == now) {
            return ERR_OK;
        }
    }
}

static void disconnect(Remote* remote) {
    Message message;
    memset(&message, 0, sizeof(message));
    message.type = MSG_BYE;
    net_send_to(remote->fd, &remote->address, &message);
    remote->fd = -1;
}
