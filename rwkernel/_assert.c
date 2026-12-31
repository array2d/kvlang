// def _assert(R bool #condition) -> ()
#include "rwkernel_slot.h"

static int rwkernel_assert(const RWKernelCall *call) {
    if (call->count != 1 || !slot_is(call->inputs[0].type, "bool") || call->inputs[0].body.length != 1)
        return -EINVAL;
    return call->inputs[0].body.data[0] ? 0 : KVLANG_ASSERTION_FAILED;
}
