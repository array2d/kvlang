// def ndarray/_reinterpret(R [+]int64|[+]float64|[]uint8|[]char/utf8|[]char/utf32 #source) -> (W []int64|[]float64|[]uint8|[]char/utf8|[]char/utf32 #result)
#include "../rwkernel_slot.h"

static int rwkernel_ndarray_reinterpret(const RWKernelCall *call) {
    if (call->count != 1) return -EINVAL;
    KVLangSlice body = call->inputs[0].body;
    const char *element = strchr(call->type, ']');
    if (!element) return -EINVAL;
    ++element;
    uint32_t width;
    if (!call->storage_bytes(call->types, element, &width) || body.length % width) return -EINVAL;
    return ndarray_vector(call, body.data, body.length / width, element, width);
}
