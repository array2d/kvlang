// def xvalue/_langtype(R []bit #value) -> (W []char/utf8 #result)
#include "../rwkernel_slot.h"

static int rwkernel_xvalue_langtype(const RWKernelCall *call) {
    if (call->count != 1) return -EINVAL;
    KVLangSlice type = call->inputs[0].type;
    return slot_put(call, "[]char/utf8", type.data, type.length);
}
