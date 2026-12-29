// def compactarray/_copy([+]int64|[+]float64 #source) -> ([+]int64|[+]float64 #result) on cpu
#include "../rwkernel_slot.h"

static int rwkernel_compactarray_copy(const RWKernelCall *call) {
    if (call->count != 1) return -EINVAL;
    KVLangSlot source = call->inputs[0];
    CompactShape shape;
    int status = compact_inspect(source, NULL, &shape);
    if (status) return status;
    char type[KVLANG_XVALUE_COMPACT_MAX_AXES * 11 + sizeof "]float64"];
    if (source.type.length >= sizeof type) return -EOVERFLOW;
    memcpy(type, source.type.data, source.type.length);
    type[source.type.length] = 0;
    return slot_put(call, type, source.body.data, shape.bytes);
}
