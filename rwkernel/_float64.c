// def rwkernel _float64(int64 #value) -> (float64 #result)
#include "rwkernel_slot.h"

static int rwkernel_float64(const RWKernelCall *call) {
    int64_t integer;
    if (call->count != 1 || !slot_integer(call->inputs[0], &integer))
        return -EINVAL;
    double number = (double)integer;
    return slot_put(call, "float64", &number, sizeof number);
}
