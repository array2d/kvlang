// def rwkernel map/_new() -> (*'[int64]'int64|'int64'int64|'[int64]'[]char/utf32 #result)
#include "../rwkernel_slot.h"

static int rwkernel_map_new(const RWKernelCall *call) {
    KVLangSlice type = {(const uint8_t *)call->type, strlen(call->type)};
    if (call->count || !indexed_map_pointer(type))
        return -EINVAL;
    char directory[4096];
    if (snprintf(directory, sizeof directory, "%s/", call->destination) >= (int)sizeof directory)
        return -ENAMETOOLONG;
    int status = kvspaceDeltree(call->space, directory);
    if (status && status != -ENOENT)
        return status;
    status = kvspaceMkindex(call->space, directory);
    return status ? status : slot_put(call, call->type, NULL, 0);
}
