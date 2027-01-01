// def ndarray/_shape(R [+]bool|[+]int8|[+]int16|[+]int32|[+]int64|[+]uint8|[+]uint16|[+]uint32|[+]uint64|[+]float16|[+]bfloat16|[+]float32|[+]float64 #array) -> (W []int64 #dimensions)
#include "../rwkernel_slot.h"

static int rwkernel_ndarray_shape(const RWKernelCall *call) {
    if (call->count != 1) return -EINVAL;
    int64_t dimensions[KVLANG_XVALUE_COMPACT_MAX_AXES];
    NdarrayShape shape;
    int status = ndarray_inspect(call->inputs[0], dimensions, &shape);
    if (status) return status;
    return ndarray_vector(call, (const uint8_t *)dimensions, shape.rank, "int64", sizeof *dimensions);
}
