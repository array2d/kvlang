// def compactarray/_slice([]int64|[]float64 #array, int64 #start, int64 #end) -> ([]int64|[]float64 #result) on cpu
#include "../rwkernel_slot.h"

static int rwkernel_compactarray_slice(const RWKernelCall *call) {
    int64_t start, end;
    if (call->count != 3 || !slot_integer(call->inputs[1], &start) || !slot_integer(call->inputs[2], &end))
        return -EINVAL;
    KVLangSlot source = call->inputs[0];
    CompactShape shape;
    int status = compact_inspect(source, NULL, &shape);
    if (status) return status;
    if (shape.rank != 1 || start < 0 || end < start || (uint64_t)end > shape.elements) return -ERANGE;
    return compact_vector(call, source.body.data + start * shape.width, end - start, shape.element, shape.width);
}
