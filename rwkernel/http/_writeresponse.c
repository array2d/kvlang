// def http/_writeresponse(R int64 #identifier, R int64 #status, R []char/utf32 #headers, R []uint8|[]char/utf32 #body) -> ()
#include "kvlang_runtime.h"
#include "server.h"

static int http_response_field(void *headers, const char *name, const char *value) {
    return evhttp_add_header(headers, name, value) ? -EINVAL : 0;
}

static void http_sent(struct evhttp_connection *connection, void *context) {
    HttpServer *server = context;
    evhttp_connection_set_closecb(connection, NULL, NULL);
    if (!--server->sending && !server->binding) event_base_loopbreak(server->loop);
}

static void http_complete(struct evhttp_request *request, void *context) {
    http_sent(evhttp_request_get_connection(request), context);
}

static int rwkernel_http_writeresponse(HostCall *call) {
    int64_t identifier, code;
    if (!slot_integer(call->inputs[0].value, &identifier) || !slot_integer(call->inputs[1].value, &code) ||
        !valid_c_strings(call, 3) || code < 200 || code > 599) return -EINVAL;
    HttpServer *server = NULL;
    for (NetworkSocket *endpoint = call->network->sockets; endpoint; endpoint = endpoint->next) {
        if (endpoint->role != HTTP_SERVER) continue;
        HttpServer *candidate = endpoint->state;
        if (candidate->request && candidate->identifier == identifier) {
            server = candidate;
            break;
        }
    }
    if (!server) return -EBADF;
    struct evhttp_request *request = server->request;
    struct evkeyvalq *headers = evhttp_request_get_output_headers(request);
    int status = http_headers(call->inputs[2].text, headers, http_response_field);
    if (status) return status;
    KVLangSlice body = host_payload(&call->inputs[3]);
    if (body.length && (code == 204 || code == 205 || code == 304)) return -EINVAL;
    if (evhttp_request_get_command(request) == EVHTTP_REQ_HEAD) {
        char length[32];
        snprintf(length, sizeof length, "%zu", body.length);
        if (code != 204 && code != 304 && evhttp_add_header(headers, "Content-Length", length)) return -ENOMEM;
    } else if (evbuffer_add(evhttp_request_get_output_buffer(request), body.data, body.length)) return -ENOMEM;
    evhttp_request_set_on_complete_cb(request, http_complete, server);
    evhttp_connection_set_closecb(evhttp_request_get_connection(request), http_sent, server);
    ++server->sending;
    server->request = NULL;
    evhttp_send_reply(request, (int)code, NULL, NULL);
    return 0;
}
