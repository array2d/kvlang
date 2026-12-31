// def vthread/_stackid() -> (W uint32 #id)
#include "../rwkernel_slot.h"

static int rwkernel_vthread_stackid(const RWKernelCall *call) {
    if (call->count) return -EINVAL;
    return slot_put(call, "uint32", &call->stack_identifier, sizeof call->stack_identifier);
}
