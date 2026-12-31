// def vthread/_stackkey() -> (W []char/utf32 #path)
#include "../rwkernel_slot.h"
#include <kvlangxvalue/char_codec.h>

static int rwkernel_vthread_stackkey(const RWKernelCall *call) {
    if (call->count) return -EINVAL;
    uint8_t text[KVLANG_PATH_CAPACITY];
    size_t length;
    if (!kvlangXvalueCharUtf8ToUtf32((const uint8_t *)call->stack_key, strlen(call->stack_key),
                                    text, sizeof text, &length)) return -EILSEQ;
    return slot_put(call, "[]char/utf32", text, length);
}
