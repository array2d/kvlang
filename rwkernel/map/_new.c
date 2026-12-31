// def map/_new() -> (W '[int64]'int64|'int64'int64|'[int64]'[]char/utf32|'bool'int64|'float64'int64|'[]char/utf8'int64|'[]char/utf32'int64|'[]char/ascii'int64|'[]char/utf8'[]char/utf32|'[2]int32'int64|'[2]int64'int64|'[2]int64'[]char/utf32|'[2]float32'int64|'[2]float64'int64|'[2]float64'[]char/utf32 #result)
#include "../rwkernel_slot.h"

static int rwkernel_map_new(const RWKernelCall *call) {
    KVLangSlice type = {(const uint8_t *)call->type, strlen(call->type)};
    if (call->count || !indexed_map(type))
        return -EINVAL;
    int status = kvspaceDeleteTree(call->space, call->destination.data, call->destination.length, call->anchor, KVSPACE_KEY_BINARY);
    return status ? status : slot_put(call, call->type, NULL, 0);
}
