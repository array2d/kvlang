#pragma once

#include <event2/buffer.h>
#include <strings.h>

static bool http_token(const char *name, size_t length) {
    if (!length) return false;
    for (size_t index = 0; index < length; ++index) {
        unsigned char character = name[index];
        if (!(character >= 'a' && character <= 'z') && !(character >= 'A' && character <= 'Z') &&
            !(character >= '0' && character <= '9') && !strchr("!#$%&'*+-.^_`|~", character)) return false;
    }
    return true;
}

static int http_headers(char *lines, void *context, int (*add)(void *, const char *, const char *)) {
    while (*lines) {
        char *line = strsep(&lines, "\n");
        size_t length = strlen(line);
        if (length && line[length - 1] == '\r') line[--length] = 0;
        char *value = strchr(line, ':');
        if (!value || !http_token(line, value - line)) return -EINVAL;
        *value++ = 0;
        if (!strcasecmp(line, "Content-Length") || !strcasecmp(line, "Transfer-Encoding")) return -EINVAL;
        value += strspn(value, " \t");
        for (const unsigned char *cursor = (const unsigned char *)value; *cursor; ++cursor)
            if ((*cursor < ' ' && *cursor != '\t') || *cursor == 127) return -EINVAL;
        int status = add(context, line, value);
        if (status || !lines) return status;
    }
    return 0;
}

static int http_put_buffer(HostCall *call, unsigned index, struct evbuffer *buffer, bool text) {
    size_t length = evbuffer_get_length(buffer);
    const unsigned char *data = length ? evbuffer_pullup(buffer, -1) : (const unsigned char *)"";
    if (!data) return -ENOMEM;
    return text ? put_text_at(call, index, (const char *)data, length)
                : put_result(call, index, "[]uint8", data, length);
}
