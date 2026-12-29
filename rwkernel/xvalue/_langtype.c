// def xvalue/_langtype(bool|int8|uint8|int16|uint16|int32|uint32|int64|uint64|float32|float64|char/utf32|[]char/ascii|[]char/utf8|[]char/utf32|[]uint8|[+]int64|[+]float64 #value) -> ([]char/utf8 #result) on cpu
#include "../rwkernel_slot.h"

static int rwkernel_xvalue_langtype(const RWKernelCall *call) {
    if (call->count != 1) return -EINVAL;
    KVLangSlice type = call->inputs[0].type;
    return slot_put(call, "[]char/utf8", type.data, type.length);
}
