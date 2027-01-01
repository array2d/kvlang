// def http/_readrequest(R int64 #server) -> (W int64 #identifier, W []char/utf32 #method, W []char/utf32 #target, optional W []char/utf32 #headers, W []uint8 #body)
#include "kvlang_runtime.h"
#include "server.h"

static int http_receive_headers(HostCall *call, struct evkeyvalq *headers) {
    struct evbuffer *buffer = evbuffer_new();
    if (!buffer) return -ENOMEM;
    int status = 0;
    for (struct evkeyval *field = headers->tqh_first; field; field = field->next.tqe_next) {
        if (evbuffer_add_printf(buffer, "%s: %s\n", field->key, field->value) < 0) {
            status = -ENOMEM;
            break;
        }
    }
    if (!status) status = http_put_buffer(call, 3, buffer, true);
    evbuffer_free(buffer);
    return status;
}

static int rwkernel_http_readrequest(HostCall *call) {
    NetworkSocket *endpoint = network_socket(call, HTTP_SERVER);
    if (!endpoint) return -EBADF;
    HttpServer *server = endpoint->state;
    if (server->request) return -EALREADY;
    int status = http_dispatch(server);
    if (status) return status;
    struct evhttp_request *request = server->request;
    if (!request) return -EIO;
    static const char *const methods[] = {
        [EVHTTP_REQ_GET] = "GET", [EVHTTP_REQ_POST] = "POST", [EVHTTP_REQ_HEAD] = "HEAD",
        [EVHTTP_REQ_PUT] = "PUT", [EVHTTP_REQ_PATCH] = "PATCH", [EVHTTP_REQ_DELETE] = "DELETE",
        [EVHTTP_REQ_OPTIONS] = "OPTIONS"
    };
    const char *method = methods[evhttp_request_get_command(request)];
    const char *target = evhttp_request_get_uri(request);
    server->identifier = ++call->network->sequence;
    status = put_integer(call, server->identifier);
    if (!status) status = put_text_at(call, 1, method, strlen(method));
    if (!status) status = put_text_at(call, 2, target, strlen(target));
    if (!status && call->outputs[3].binding.path.length) status = http_receive_headers(call, evhttp_request_get_input_headers(request));
    return status ? status : http_put_buffer(call, 4, evhttp_request_get_input_buffer(request), false);
}
