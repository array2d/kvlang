// def string/_find([]char/utf32 #text, []char/utf32 #pattern) -> (int64 #position) on cpu
#include <stdint.h>

static int64_t rwkernel_find(const uint8_t *text, uint64_t length, const uint8_t *pattern, uint64_t pattern_length) {
    for (uint64_t offset = 0; offset + pattern_length <= length; offset += 4) {
        uint64_t matched = 0;
        while (matched < pattern_length) {
            uint32_t first, second;
            __builtin_memcpy(&first, text + offset + matched, 4);
            __builtin_memcpy(&second, pattern + matched, 4);
            if (first != second) break;
            matched += 4;
        }
        if (matched == pattern_length) return offset / 4;
    }
    return -1;
}

#ifdef KVLANG_SLOT_KERNELS
#include "../rwkernel_slot.h"

static int rwkernel_string_find(const RWKernelCall *call) {
    if (call->count != 2 || !slot_string(call->inputs[0]) || !slot_string(call->inputs[1]))
        return -EINVAL;
    KVLangSlice text = call->inputs[0].body, pattern = call->inputs[1].body;
    int64_t position = rwkernel_find(text.data, text.length, pattern.data, pattern.length);
    return slot_put(call, "int64", &position, sizeof position);
}
#endif
