// def compactarray/_fill(int64|float64... #values) -> ([+]int64|[+]float64 #array)
#include "../rwkernel_slot.h"

static int rwkernel_compactarray_fill(const RWKernelCall *call) {
    const char *type = call->type;
    char concrete[sizeof "[4294967295]float64"];
    if (!strncmp(type, "[]", 2)) {
        int length = snprintf(concrete, sizeof concrete, "[%u]%s", call->count, type + 2);
        if (length < 0 || length >= (int)sizeof concrete) return -EINVAL;
        type = concrete;
    }
    return compact_create(call->space, call->destination, call->anchor, type, call->inputs, call->count);
}
