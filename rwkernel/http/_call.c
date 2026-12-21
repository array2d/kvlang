// def rwkernel http/_call([]char/utf32 #method, []char/utf32 #header, []char/utf32 #url, []char/utf32 #body) -> ([]char/utf32 #response)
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
    char *text = response.data;
    bool empty = !text || strspn(text, " \r\n\t") == response.size;
    int length = 0;
    if (result)
        length = asprintf(&text, "http 失败: %s", curl_easy_strerror(result));
    else if (code >= 400)
        length = asprintf(&text, "(HTTP %ld)%s%s", code, empty ? "" : " ", empty ? "" : response.data);
    else if (empty)
        length = asprintf(&text, "(空响应, status=%ld)", code);
    int status = length < 0 ? -ENOMEM : put_text(call, text, length ? (size_t)length : response.size);
    if (length > 0)
        free(text);
    free(response.data);
    return status;
}
