// def compactarray/_reinterpret([+]int64|[+]float64|[]uint8|[]char/utf8 #source) -> ([]int64|[]float64|[]uint8|[]char/utf8 #result)
#include "../rwkernel_slot.h"

static int rwkernel_compactarray_reinterpret(const RWKernelCall *call) {
    if (call->count != 1) return -EINVAL;
    KVLangSlice body = call->inputs[0].body;
    const char *element = strchr(call->type, ']');
    if (!element) return -EINVAL;
    ++element;
    if (!strcmp(element, "char/utf8")) return slot_put(call, "[]char/utf8", body.data, body.length);
    uint32_t width = !strcmp(element, "uint8") ? 1 : 8;
    if (body.length % width) return -EINVAL;
    return compact_vector(call, body.data, body.length / width, element, width);
}
