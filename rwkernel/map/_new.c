// def map/_new() -> ('[int64]'int64|'int64'int64|'[int64]'[]char/utf32|'bool'int64|'float64'int64|'[]char/utf8'int64|'[]char/utf32'int64|'[]char/ascii'int64 #result)
#include "../rwkernel_slot.h"

static int rwkernel_map_new(const RWKernelCall *call) {
    KVLangSlice type = {(const uint8_t *)call->type, strlen(call->type)};
    if (call->count || !indexed_map(type))
        return -EINVAL;
    uint8_t directory[4096];
    uint64_t length;
    int status = map_directory(call->destination, call->anchor, directory, sizeof directory, &length);
    if (status) return status;
    status = kvspaceDeleteTree(call->space, directory, length, call->anchor, KVSPACE_KEY_BINARY);
    if (status && status != -ENOENT)
        return status;
    status = kvspaceMakeIndex(call->space, directory, length, call->anchor, KVSPACE_KEY_BINARY);
    return status ? status : slot_put(call, call->type, NULL, 0);
}
