// def vthread/_vid() -> (W uint64 #id)
#include "../rwkernel_slot.h"

static int rwkernel_vthread_vid(const RWKernelCall *call) {
    if (call->count) return -EINVAL;
    return slot_put(call, "uint64", &call->thread_identifier, sizeof call->thread_identifier);
}
