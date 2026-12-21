// def rwkernel string/_ord(char/utf32 #value) -> (int64 #result)
#include "../rwkernel_slot.h"

static int rwkernel_string_ord(const RWKernelCall *call) {
    if (call->count != 1 || !slot_is(call->inputs[0].type, "char/utf32") || call->inputs[0].body.length != 4)
        return -EINVAL;
    uint32_t character;
    memcpy(&character, call->inputs[0].body.data, 4);
    int64_t number = character;
    return slot_put(call, "int64", &number, sizeof number);
}
