// def struct/_new() -> (struct #result)
#include "../rwkernel_slot.h"

static int rwkernel_struct_new(const RWKernelCall *call) {
    if (call->count) return -EINVAL;
    int status = slot_struct_prototype(call->space, call->library, call->type);
    if (status) return status;
    const char *prototype = call->type + 5;
    status = kvspaceCopyTree(call->space, prototype, strlen(prototype), call->library, KVSPACE_TEXT_STRICT,
                             call->destination.data, call->destination.length, call->anchor, KVSPACE_KEY_BINARY);
    return status ? status : slot_put(call, call->type, NULL, 0);
}
