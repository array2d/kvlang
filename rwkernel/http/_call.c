// def http/_call(R []char/utf32 #method, R []char/utf32 #header, R []char/utf32 #url, R []char/utf32 #body) -> (W []char/utf32 #response)
#include "kvlang_runtime.h"

#include <curl/curl.h>

typedef struct {
    char *data;
    size_t size;
} Response;

static size_t receive_body(char *bytes, size_t size, size_t count, void *context) {
    Response *response = context;
    size_t length = size * count;
    if (length > UINT32_MAX / 4 - response->size)
        return 0;
    char *data = realloc(response->data, response->size + length + 1);
    if (!data)
        return 0;
    memcpy(data + response->size, bytes, length);
    response->size += length;
    data[response->size] = 0;
    response->data = data;
    return length;
}

static int rwkernel_http_call(HostCall *call) {
    if (!valid_c_strings(call, 3)) return -EINVAL;
    CURL *request = curl_easy_init();
    if (!request)
        return -ENOMEM;
    struct curl_slist *headers = NULL;
    char *state;
    for (char *line = strtok_r(call->inputs[1].text, "\r\n", &state); line; line = strtok_r(NULL, "\r\n", &state)) {
        struct curl_slist *next = curl_slist_append(headers, line);
        if (!next) {
            curl_slist_free_all(headers);
            curl_easy_cleanup(request);
            return -ENOMEM;
        }
        headers = next;
    }
    Response response = {0};
    curl_easy_setopt(request, CURLOPT_URL, call->inputs[2].text);
    curl_easy_setopt(request, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(request, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(request, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(request, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(request, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(request, CURLOPT_CUSTOMREQUEST, call->inputs[0].text);
    curl_easy_setopt(request, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(request, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(request, CURLOPT_WRITEFUNCTION, receive_body);
    curl_easy_setopt(request, CURLOPT_WRITEDATA, &response);
    if (call->inputs[3].length) {
        curl_easy_setopt(request, CURLOPT_POSTFIELDS, call->inputs[3].text);
        curl_easy_setopt(request, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)call->inputs[3].length);
    }
    CURLcode result = curl_easy_perform(request);
    long code;
    curl_easy_getinfo(request, CURLINFO_RESPONSE_CODE, &code);
    curl_slist_free_all(headers);
    curl_easy_cleanup(request);
    bool empty = !response.size || strspn(response.data, " \r\n\t") == response.size;
    Response message = {0};
    int length = 0;
    if (result)
        length = asprintf(&message.data, "http 失败: %s", curl_easy_strerror(result));
    else if (code >= 400)
        length = asprintf(&message.data, "(HTTP %ld)%s", code, empty ? "" : " ");
    else if (empty)
        length = asprintf(&message.data, "(空响应, status=%ld)", code);
    int status = -ENOMEM;
    if (!length)
        status = put_text(call, response.data, response.size);
    if (length > 0) {
        message.size = length;
        if (result || empty || receive_body(response.data, 1, response.size, &message))
            status = put_text(call, message.data, message.size);
        free(message.data);
    }
    free(response.data);
    return status;
}
