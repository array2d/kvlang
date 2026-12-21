// def rwkernel _int64(float64 #value) -> (int64 #result)
#include "rwkernel_slot.h"

static int rwkernel_int64(const RWKernelCall *call) {
    if (call->count != 1 || !slot_is(call->inputs[0].type, "float64") || call->inputs[0].body.length != 8)
        return -EINVAL;
    double number;
    memcpy(&number, call->inputs[0].body.data, sizeof number);
    if (!(number >= -0x1p63 && number < 0x1p63))
        return -ERANGE;
    int64_t integer = (int64_t)number;
    return slot_put(call, "int64", &integer, sizeof integer);
}
