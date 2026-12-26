// def map/_new() -> ('[int64]'int64|'int64'int64|'[int64]'[]char/utf32|'bool'int64|'float64'int64|'[]char/utf8'int64|'[]char/utf32'int64|'[]char/ascii'int64 #result)
#include "../rwkernel_slot.h"

static int rwkernel_map_new(const RWKernelCall *call) {
    KVLangSlice type = {(const uint8_t *)call->type, strlen(call->type)};
    if (call->count || !indexed_map(type))
        return -EINVAL;
    char directory[4096];
    if (snprintf(directory, sizeof directory, "%s/", call->suffix) >= (int)sizeof directory)
        return -ENAMETOOLONG;
    int status = kvspaceDeleteTree(call->space, directory, strlen(directory), call->anchor, KVSPACE_TEXT_STRICT);
    if (status && status != -ENOENT)
        return status;
    status = kvspaceMakeIndex(call->space, directory, strlen(directory), call->anchor, KVSPACE_TEXT_STRICT);
    return status ? status : slot_put(call, call->type, NULL, 0);
}
