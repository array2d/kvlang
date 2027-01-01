#pragma once

#include <arpa/inet.h>
#include <curl/curl.h>
#include <netdb.h>
#include <sys/random.h>
#include <sys/time.h>

enum { ACTIVE_NETWORK = -4100 };
typedef enum { LISTENING_SOCKET, CONNECTED_SOCKET, HTTP_SERVER } SocketRole;

typedef struct NetworkSocket {
    int64_t identifier;
    int descriptor;
    SocketRole role;
    void *state;
    void (*release)(void *);
    struct NetworkSocket *next;
} NetworkSocket;

typedef struct HostNetwork {
    NetworkSocket *sockets;
    int64_t sequence;
    CURL *client;
} HostNetwork;

static int network_address(const struct sockaddr *address, socklen_t length, char *name, int64_t *port) {
    char number[NI_MAXSERV];
    int result = getnameinfo(address, length, name, NI_MAXHOST, number, sizeof number, NI_NUMERICHOST | NI_NUMERICSERV);
    if (result) return -EADDRNOTAVAIL;
    *port = strtol(number, NULL, 10);
    return 0;
}

static NetworkSocket **network_position(HostCall *call) {
    int64_t identifier;
    if (!slot_integer(call->inputs[0].value, &identifier)) return NULL;
    NetworkSocket **position = &call->network->sockets;
    while (*position && (*position)->identifier != identifier) position = &(*position)->next;
    return *position ? position : NULL;
}

static NetworkSocket *network_socket(HostCall *call, SocketRole role) {
    NetworkSocket **position = network_position(call);
    return position && (*position)->role == role ? *position : NULL;
}

static int network_release(NetworkSocket **position) {
    NetworkSocket *endpoint = *position;
    *position = endpoint->next;
    int status = 0;
    if (endpoint->release) endpoint->release(endpoint->state);
    else if (close(endpoint->descriptor)) status = -errno;
    free(endpoint);
    return status;
}

static void network_finish(HostNetwork *network) {
    while (network->sockets) network_release(&network->sockets);
    if (network->client) curl_easy_cleanup(network->client);
}

static int network_register(HostCall *call, int descriptor, SocketRole role) {
    HostNetwork *network = call->network;
    int status = 0;
    if (!network->sequence) {
        if (getentropy(&network->sequence, sizeof network->sequence)) status = -errno;
        network->sequence &= INT64_MAX / 2;
    }
    if (fcntl(descriptor, F_SETFD, FD_CLOEXEC) < 0) status = -errno;
#ifdef SO_NOSIGPIPE
    int enabled = 1;
    if (setsockopt(descriptor, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof enabled)) status = -errno;
#endif
    NetworkSocket *endpoint = calloc(1, sizeof *endpoint);
    if (!endpoint) status = -ENOMEM;
    if (!status) status = put_integer(call, ++network->sequence);
    if (status) {
        free(endpoint);
        close(descriptor);
        return status;
    }
    *endpoint = (NetworkSocket){.identifier = network->sequence, .descriptor = descriptor,
                                .role = role, .next = network->sockets};
    network->sockets = endpoint;
    return 0;
}

static int network_open(HostCall *call, SocketRole role) {
    int64_t port;
    if (!valid_c_strings(call, 1) || !call->inputs[0].length ||
        !slot_integer(call->inputs[1].value, &port) || port < 0 || port > UINT16_MAX ||
        (role == CONNECTED_SOCKET && !port)) return -EINVAL;
    char service[6];
    snprintf(service, sizeof service, "%u", (unsigned)port);
    struct addrinfo *addresses, hints = {.ai_socktype = SOCK_STREAM, .ai_flags = AI_NUMERICSERV};
    if (role == LISTENING_SOCKET) hints.ai_flags |= AI_NUMERICHOST;
    if (getaddrinfo(call->inputs[0].text, service, &hints, &addresses)) return -EADDRNOTAVAIL;
    int status = -EADDRNOTAVAIL;
    for (struct addrinfo *entry = addresses; entry; entry = entry->ai_next) {
        int descriptor = socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
        if (descriptor < 0) {
            status = -errno;
            continue;
        }
        int result;
        if (role == LISTENING_SOCKET) {
            int enabled = 1;
            result = setsockopt(descriptor, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof enabled);
            if (!result) result = bind(descriptor, entry->ai_addr, entry->ai_addrlen);
            if (!result) result = listen(descriptor, SOMAXCONN);
        } else {
            result = connect(descriptor, entry->ai_addr, entry->ai_addrlen);
        }
        if (!result) {
            status = network_register(call, descriptor, role);
            break;
        }
        status = -errno;
        close(descriptor);
    }
    freeaddrinfo(addresses);
    return status;
}
