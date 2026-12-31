// def kvspace/_listlen(R '[int64]'int64|'int64'int64|'[int64]'[]char/utf32|'bool'int64|'float64'int64|'[]char/utf8'int64|'[]char/utf32'int64|'[]char/ascii'int64|'[]char/utf8'[]char/utf32|'[2]int32'int64|'[2]int64'int64|'[2]int64'[]char/utf32|'[2]float32'int64|'[2]float64'int64|'[2]float64'[]char/utf32 #group) -> (W int64 #count)
#include "../rwkernel_slot.h"

static int rwkernel_kvspace_listlen(const RWKernelCall *call) {
    if (call->count != 1 || !indexed_map(call->inputs[0].type)) return -EINVAL;
    kvspace_listing_t listing = {0};
    int status = kvspaceListMembers(call->space, call->source.data, call->source.length, NULL,
                                    KVSPACE_KEY_BINARY, &listing);
    int64_t count = listing.count;
    return status ? status : slot_put(call, "int64", &count, sizeof count);
}
