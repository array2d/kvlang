// def http/_transfer(R []char/utf32 #method, R []char/utf32 #requestheaders, R []char/utf32 #url, R []uint8|[]char/utf32 #requestbody, R int64 #milliseconds) -> (W int64 #status, W []char/utf32 #headers, W []uint8 #body)
#include "kvlang_runtime.h"
#include "headers.h"
#include <curl/curl.h>

static int http_request_header(void *context, const char *name, const char *value) {
    struct curl_slist **headers = context;
    char *line;
    if (asprintf(&line, "%s%s%s", name, *value ? ": " : ";", value) < 0) return -ENOMEM;
    struct curl_slist *list = curl_slist_append(*headers, line);
    free(line);
    if (!list) return -ENOMEM;
    *headers = list;
    return 0;
}

static size_t http_response_data(char *bytes, size_t size, size_t count, void *context) {
    size_t length = size * count;
    if (length > UINT32_MAX - evbuffer_get_length(context)) return 0;
    return evbuffer_add(context, bytes, length) ? 0 : length;
}

static size_t http_response_header(char *line, size_t size, size_t count, void *context) {
    size_t length = size * count;
    if (length >= 5 && !memcmp(line, "HTTP/", 5)) {
        evbuffer_drain(context, evbuffer_get_length(context));
        return length;
    }
    size_t field = length;
    while (field && (line[field - 1] == '\r' || line[field - 1] == '\n')) --field;
    if (field && (evbuffer_add(context, line, field) || evbuffer_add(context, "\n", 1))) return 0;
    return length;
}

static int http_perform(HostCall *call, struct curl_slist *headers, struct evbuffer *fields, struct evbuffer *payload) {
    const char *method = call->inputs[0].text;
    KVLangSlice body = host_payload(&call->inputs[3]);
    int64_t milliseconds;
    if (!slot_integer(call->inputs[4].value, &milliseconds) || milliseconds <= 0 || milliseconds > LONG_MAX ||
        !http_token(method, call->inputs[0].length) || (!strcmp(method, "HEAD") && body.length)) return -EINVAL;
    CURL *client = call->network->client;
    if (!client) client = call->network->client = curl_easy_init();
    if (!client) return -ENOMEM;
    curl_easy_reset(client);
    curl_easy_setopt(client, CURLOPT_URL, call->inputs[2].text);
    curl_easy_setopt(client, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(client, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(client, CURLOPT_TIMEOUT_MS, (long)milliseconds);
    curl_easy_setopt(client, CURLOPT_CUSTOMREQUEST, method);
    curl_easy_setopt(client, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(client, CURLOPT_HEADERFUNCTION, http_response_header);
    curl_easy_setopt(client, CURLOPT_HEADERDATA, fields);
    curl_easy_setopt(client, CURLOPT_WRITEFUNCTION, http_response_data);
    curl_easy_setopt(client, CURLOPT_WRITEDATA, payload);
    if (!strcmp(method, "HEAD")) curl_easy_setopt(client, CURLOPT_NOBODY, 1L);
    if (body.length || !strcmp(method, "POST") || !strcmp(method, "PUT") || !strcmp(method, "PATCH")) {
        curl_easy_setopt(client, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)body.length);
        curl_easy_setopt(client, CURLOPT_POSTFIELDS, (const char *)body.data);
    }
    CURLcode result = curl_easy_perform(client);
    if (result == CURLE_OPERATION_TIMEDOUT) return -ETIMEDOUT;
    if (result != CURLE_OK) return -EIO;
    long code;
    if (curl_easy_getinfo(client, CURLINFO_RESPONSE_CODE, &code) != CURLE_OK) return -EIO;
    int status = put_integer(call, code);
    if (!status) status = http_put_buffer(call, 1, fields, true);
    return status ? status : http_put_buffer(call, 2, payload, false);
}

static int rwkernel_http_transfer(HostCall *call) {
    if (!valid_c_strings(call, 3)) return -EINVAL;
    struct curl_slist *headers = NULL;
    struct evbuffer *fields = evbuffer_new(), *payload = evbuffer_new();
    int status = fields && payload ? http_headers(call->inputs[1].text, &headers, http_request_header) : -ENOMEM;
    if (!status) status = http_perform(call, headers, fields, payload);
    curl_slist_free_all(headers);
    if (fields) evbuffer_free(fields);
    if (payload) evbuffer_free(payload);
    return status;
}
