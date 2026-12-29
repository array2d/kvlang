// def compactarray/_numel([+]int64|[+]float64 #array) -> (int64 #count) on cpu
#include "../rwkernel_slot.h"

static int rwkernel_compactarray_numel(const RWKernelCall *call) {
    if (call->count != 1) return -EINVAL;
    CompactShape shape;
    int status = compact_inspect(call->inputs[0], NULL, &shape);
    if (status) return status;
    int64_t count = shape.elements;
    return slot_put(call, "int64", &count, sizeof count);
}
