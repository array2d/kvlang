// def compactarray/_shape([+]int64|[+]float64 #array) -> ([]int64 #dimensions) on cpu
#include "../rwkernel_slot.h"

static int rwkernel_compactarray_shape(const RWKernelCall *call) {
    if (call->count != 1) return -EINVAL;
    int64_t dimensions[KVLANG_XVALUE_COMPACT_MAX_AXES];
    CompactShape shape;
    int status = compact_inspect(call->inputs[0], dimensions, &shape);
    if (status) return status;
    return compact_vector(call, (const uint8_t *)dimensions, shape.rank, "int64", sizeof *dimensions);
}
