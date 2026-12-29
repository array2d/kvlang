#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct LayoutLibrary;

typedef struct KVLangV9Compiler {
    struct LayoutLibrary *library;
    void *context;
    void (*artifact)(void *context, const char *path);
    void (*diagnostic)(void *context, const char *level, const char *code, const char *location, const char *message);
} KVLangV9Compiler;

int kvlangV9Compile(const KVLangV9Compiler *compiler, const char *path, uint32_t loop, int64_t expected_ctime);

#ifdef __cplusplus
}
#endif
