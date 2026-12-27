// def compactarray/_numel([+]int64|[+]float64 #array) -> (int64 #count)
#include "../rwkernel_slot.h"

static int rwkernel_compactarray_numel(const RWKernelCall *call) {
    if (call->count != 1) return -EINVAL;
    size_t bytes;
    int status = compact_bytes(call->inputs[0], &bytes);
    if (status) return status;
    int64_t count = bytes / 8;
    return slot_put(call, "int64", &count, sizeof count);
}
