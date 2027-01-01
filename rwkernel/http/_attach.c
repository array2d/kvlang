// def http/_attach(R int64 #listener) -> ()
#include "kvlang_runtime.h"
#include "server.h"

static void http_ready(struct evhttp_request *request, void *context) {
    HttpServer *server = context;
    if (!server->binding) {
        evhttp_send_error(request, HTTP_SERVUNAVAIL, NULL);
        return;
    }
    server->request = request;
    event_base_loopbreak(server->loop);
}

static void http_release(void *context) {
    HttpServer *server = context;
    if (server->binding && server->sending) {
        evhttp_del_accept_socket(server->listener, server->binding);
        server->binding = NULL;
        http_dispatch(server);
    }
    if (server->listener) evhttp_free(server->listener);
    if (server->loop) event_base_free(server->loop);
    free(server);
}

static int rwkernel_http_attach(HostCall *call) {
    NetworkSocket *endpoint = network_socket(call, LISTENING_SOCKET);
    if (!endpoint) return -EBADF;
    if (evutil_make_socket_nonblocking(endpoint->descriptor)) return -errno;
    HttpServer *server = calloc(1, sizeof *server);
    if (!server) return -ENOMEM;
    server->loop = event_base_new();
    if (server->loop) server->listener = evhttp_new(server->loop);
    if (server->listener)
        server->binding = evhttp_accept_socket_with_handle(server->listener, endpoint->descriptor);
    if (!server->binding) {
        http_release(server);
        return -EIO;
    }
    evhttp_set_allowed_methods(server->listener, EVHTTP_REQ_GET | EVHTTP_REQ_POST | EVHTTP_REQ_HEAD |
        EVHTTP_REQ_PUT | EVHTTP_REQ_PATCH | EVHTTP_REQ_DELETE | EVHTTP_REQ_OPTIONS);
    evhttp_set_max_headers_size(server->listener, 65536);
    evhttp_set_max_body_size(server->listener, 64 * 1024 * 1024);
    evhttp_set_timeout(server->listener, 15);
    evhttp_set_default_content_type(server->listener, NULL);
    evhttp_set_gencb(server->listener, http_ready, server);
    endpoint->role = HTTP_SERVER;
    endpoint->state = server;
    endpoint->release = http_release;
    return 0;
}
