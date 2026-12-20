#include <errno.h>
#include <stdlib.h>
#include "runtime_internal.h"

static const char *executable_name(void) {
#if defined(__APPLE__)
    const char *p = getprogname();
#else
    const char *p = program_invocation_short_name;
#endif
    return (p && p[0]) ? p : "kvlang";
}

static int kvlangLogLevel(void) {
    static int cached = -1;
    if (cached >= 0) return cached;
    const char *lv = getenv("LOG_LEVEL");
    if (!lv || !lv[0] || strcmp(lv, "warn") == 0) cached = 2;
    else if (strcmp(lv, "debug") == 0) cached = 0;
    else if (strcmp(lv, "info") == 0) cached = 1;
    else if (strcmp(lv, "error") == 0) cached = 3;
    else cached = 2;
    return cached;
}

__attribute__((visibility("hidden"))) int kvlangLogDebugOn;

__attribute__((constructor)) static void kvlang_log_init(void) {
    kvlangLogDebugOn = kvlangLogLevel() <= 0;
}

void kvlangLogDebug(const char *fmt, ...) {
    if (kvlangLogLevel() > 0) return;
    fprintf(stderr, "%s: ", executable_name());
    va_list ap; va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

void kvlangLogInfo(const char *fmt, ...) {
    if (kvlangLogLevel() > 1) return;
    fprintf(stderr, "%s: ", executable_name());
    va_list ap; va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

void kvlangLogError(const char *fmt, ...) {
    if (kvlangLogLevel() > 3) return;
    fprintf(stderr, "%s: error: ", executable_name());
    va_list ap; va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}
