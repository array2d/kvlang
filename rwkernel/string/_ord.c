// def string/_ord(char/utf32|[]char/utf32 #value) -> (int64 #result) on cpu
#include "../rwkernel_slot.h"

static int rwkernel_string_ord(const RWKernelCall *call) {
    if (call->count != 1)
        return -EINVAL;
    KVLangSlot value = call->inputs[0];
    if (slot_is(value.type, "char/utf32") ? value.body.length != 4 : !slot_string(value))
        return -EINVAL;
    if (!value.body.length)
        return -ERANGE;
    uint32_t character;
    memcpy(&character, value.body.data, 4);
    int64_t number = character;
    return slot_put(call, "int64", &number, sizeof number);
}
