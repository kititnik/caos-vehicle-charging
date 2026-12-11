#ifndef REMOTE_H
#define REMOTE_H

#include <netinet/in.h>

#include "sim_context.h"

// server side of a participant that lives in a client
typedef struct Remote {
    // server socket, -1 while the client is gone
    int fd;
    struct sockaddr_in address;
    // in cars or chargers array
    int index;
} Remote;

void remote_vehicle_on_tick(void* self, SimContext* sim);
void remote_charger_on_tick(void* self, SimContext* sim);

#endif //REMOTE_H
