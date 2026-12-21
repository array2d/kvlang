// def rwkernel kvlang/_resolvekey(*'[int64]'int64|'int64'int64 #map, int64 #key) -> (*int64 #result)
#include "../rwkernel_slot.h"

static int rwkernel_kvlang_resolvekey(const RWKernelCall *call) {
    int64_t index;
    if (call->count != 2 || !integer_map(call->inputs[0].type) || !slot_integer(call->inputs[1], &index))
        return -EINVAL;
    char key[4096];
    const char *pattern = call->inputs[0].type.data[1] == '[' ? "%s/[%" PRId64 "]" : "%s/%" PRId64;
    int length = snprintf(key, sizeof key, pattern, call->source, index);
    if (length < 0 || length >= (int)sizeof key)
        return -ENAMETOOLONG;
    return slot_put(call, "*int64", key, length);
}
