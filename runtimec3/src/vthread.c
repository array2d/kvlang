#include "vthread.h"
#include <errno.h>
#include <string.h>
#include <kvspace/kvspace.h>
#include <kvlangxvalue/kvlangxvalue.h>

#define REQUIRE_SUCCESS(expression) do { int error = (expression); if (error) return error; } while (0)

int reservevthread(void *space, uint64_t *counter, uint64_t *identifier) {
    uint64_t next = __atomic_load_n(counter, __ATOMIC_RELAXED);
    do {
        if (!next) return -EOVERFLOW;
    } while (!__atomic_compare_exchange_n(counter, &next, next + 1, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
    kvspace_segment_t path[] = {{"vthread", 7, KVSPACE_STRING, 1}, {&next, sizeof next, KVSPACE_UINT64, 1}};
    REQUIRE_SUCCESS(kvspaceMakeIndex(space, path, 2, NULL, KVSPACE_KEY_SEGMENTS));
    *identifier = next;
    return 0;
}

int vthreadanchor(void *space, uint64_t identifier, kvspace_anchor_t *thread) {
    kvspace_segment_t path[] = {{"vthread", 7, KVSPACE_STRING, 1}, {&identifier, sizeof identifier, KVSPACE_UINT64, 1}};
    return kvspaceAnchorOf(space, path, 2, NULL, KVSPACE_KEY_SEGMENTS, thread);
}

static const char ready_key[] = "‥ready";

int yieldvthread(KVLangRuntime *runtime, uint64_t identifier) {
    kvspace_anchor_t thread;
    REQUIRE_SUCCESS(vthreadanchor(runtime->kvspace, identifier, &thread));
    uint64_t offset;
    return kvspaceRealloc(runtime->kvspace, ready_key, sizeof ready_key - 1, &thread, KVSPACE_TEXT_LITERAL, 0, 0, &offset);
}

int claimvthread(KVLangRuntime *runtime, uint64_t identifier) {
    kvspace_anchor_t thread;
    REQUIRE_SUCCESS(vthreadanchor(runtime->kvspace, identifier, &thread));
    int status = kvspaceFree(runtime->kvspace, ready_key, sizeof ready_key - 1, &thread, KVSPACE_TEXT_LITERAL);
    return status == KVSPACE_MISSING ? -EBUSY : status;
}

int setvthreadstatus(void *space, uint64_t identifier, const char *value) {
    kvspace_anchor_t thread;
    REQUIRE_SUCCESS(vthreadanchor(space, identifier, &thread));
    return kvlangXvalueNewAt(space, "‥status", &thread, (const uint8_t *)value, strlen(value), "[]char/utf8") ? 0 : -ENOMEM;
}
