// def xvalue/_bodylen(bool|int8|uint8|int16|uint16|int32|uint32|int64|uint64|float32|float64|char/utf32|[]char/ascii|[]char/utf8|[]char/utf32|[]uint8|[+]int64|[+]float64 #value) -> (int64 #bytes) on cpu
#include "../rwkernel_slot.h"

static int rwkernel_xvalue_bodylen(const RWKernelCall *call) {
    if (call->count != 1) return -EINVAL;
    int64_t length = call->inputs[0].body.length;
    return slot_put(call, "int64", &length, sizeof length);
}
