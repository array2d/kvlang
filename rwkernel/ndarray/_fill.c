// def ndarray/_fill(R bool|int8|int16|int32|int64|uint8|uint16|uint32|uint64|float16|bfloat16|float32|float64... #values) -> (W [+]bool|[+]int8|[+]int16|[+]int32|[+]int64|[+]uint8|[+]uint16|[+]uint32|[+]uint64|[+]float16|[+]bfloat16|[+]float32|[+]float64 #array)
#include "../rwkernel_slot.h"

static int rwkernel_ndarray_fill(const RWKernelCall *call) {
    const char *type = call->type;
    char concrete[sizeof "[4294967295]bfloat16"];
    if (!strncmp(type, "[]", 2) || !strncmp(type, "[+]", 3)) {
        int length = snprintf(concrete, sizeof concrete, "[%u]%s", call->count, strchr(type, ']') + 1);
        if (length < 0 || length >= (int)sizeof concrete) return -EINVAL;
        type = concrete;
    }
    return ndarray_create(call->space, call->destination, call->anchor, type, call->inputs, call->count);
}
