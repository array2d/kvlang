#pragma once

#include "headers.h"
#include <event2/event.h>
#include <event2/http.h>
#include <event2/keyvalq_struct.h>

typedef struct {
    struct event_base *loop;
    struct evhttp *listener;
    struct evhttp_bound_socket *binding;
    struct evhttp_request *request;
    int64_t identifier;
    size_t sending;
} HttpServer;

static int http_dispatch(HttpServer *server) {
    struct sigaction ignore = {.sa_handler = SIG_IGN}, previous;
    sigemptyset(&ignore.sa_mask);
    if (sigaction(SIGPIPE, &ignore, &previous)) return -errno;
    int result = event_base_dispatch(server->loop);
    if (sigaction(SIGPIPE, &previous, NULL)) return -errno;
    return result < 0 ? -EIO : 0;
}
