// def rwkernel kvlang/_resolvekey(*'[int64]'int64|'int64'int64|'[int64]'[]char/utf32 #map, int64 #key) -> (*int64|[]char/utf32 #result)
#include "../rwkernel_slot.h"

static int rwkernel_kvlang_resolvekey(const RWKernelCall *call) {
    int64_t index;
    if (call->count != 2 || !slot_integer(call->inputs[1], &index))
        return -EINVAL;
    const char *pointer = indexed_map_pointer(call->inputs[0].type);
    if (!pointer)
        return -EINVAL;
    char directory[4096];
    int length = snprintf(directory, sizeof directory, "%s/", call->source);
    if (length < 0 || length >= (int)sizeof directory)
        return -ENAMETOOLONG;
    uint8_t path[4096];
    uint64_t prefix, suffix;
    int status = kvspaceKeyEncode(directory, length, NULL, KVSPACE_TEXT_STRICT, path, sizeof path, &prefix);
    if (status)
        return status;
    kvspace_segment_t member = {&index, sizeof index, KVSPACE_INT64, 0};
    status = kvspaceKeyEncode(&member, 1, NULL, KVSPACE_KEY_SEGMENTS, path + prefix, sizeof path - prefix, &suffix);
    return status ? status : slot_put(call, pointer, path, prefix + suffix);
}
