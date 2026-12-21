// def rwkernel kvlang/_resolvekey(*'[int64]'int64|'int64'int64|'[int64]'[]char/utf32 #map, int64 #key) -> (*int64|[]char/utf32 #result)
#include "../rwkernel_slot.h"

static int rwkernel_kvlang_resolvekey(const RWKernelCall *call) {
    int64_t index;
    if (call->count != 2 || !slot_integer(call->inputs[1], &index))
        return -EINVAL;
    const char *pointer = indexed_map_pointer(call->inputs[0].type);
    if (!pointer)
        return -EINVAL;
    char key[4096];
    const char *pattern = call->inputs[0].type.data[1] == '[' ? "%s/[%" PRId64 "]" : "%s/%" PRId64;
    int length = snprintf(key, sizeof key, pattern, call->source, index);
    if (length < 0 || length >= (int)sizeof key)
        return -ENAMETOOLONG;
    return kvlangXvalueNewPtr(call->space, call->destination, (const uint8_t *)key, length, pointer + 1) ? 0 : -ENOMEM;
}
