// def compactarray/_reinterpret([+]int64|[+]float64|[]uint8|[]char/utf8|[]char/utf32 #source) -> ([]int64|[]float64|[]uint8|[]char/utf8|[]char/utf32 #result) on cpu
#include "../rwkernel_slot.h"

static int rwkernel_compactarray_reinterpret(const RWKernelCall *call) {
    if (call->count != 1) return -EINVAL;
    KVLangSlice body = call->inputs[0].body;
    const char *element = strchr(call->type, ']');
    if (!element) return -EINVAL;
    ++element;
    if (!strcmp(element, "char/utf32") && body.length % 4) return -EINVAL;
    if (!strncmp(element, "char/", 5)) return slot_put(call, call->type, body.data, body.length);
    uint32_t width = !strcmp(element, "uint8") ? 1 : 8;
    if (body.length % width) return -EINVAL;
    return compact_vector(call, body.data, body.length / width, element, width);
}
