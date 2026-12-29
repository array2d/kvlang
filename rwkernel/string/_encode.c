// def string/_encode([]char/utf8|[]char/utf32|[]char/ascii #value) -> ([]char/utf8|[]char/utf32|[]char/ascii #result) on cpu
#include "../rwkernel_slot.h"
#include <kvlangxvalue/char_codec.h>

static int rwkernel_string_encode(const RWKernelCall *call) {
    if (call->count != 1) return -EINVAL;
    KVLangSlot value = call->inputs[0];
    uint8_t source = slot_string_encoding(value);
    KVLangSlice type = {(const uint8_t *)call->type, strlen(call->type)};
    uint8_t target = slot_string_encoding((KVLangSlot){.type = type});
    if (!source || !target) return -EINVAL;
    const uint8_t *data = value.body.data;
    size_t length = value.body.length;
    uint8_t *converted = NULL;
    if ((source == RWKERNEL_UTF32) != (target == RWKERNEL_UTF32)) {
        if (target == RWKERNEL_UTF32 && length > UINT32_MAX / 4) return -EOVERFLOW;
        size_t capacity = target == RWKERNEL_UTF32 ? 4 * length : length + 1;
        converted = malloc(capacity ? capacity : 1);
        if (!converted) return -ENOMEM;
        bool valid = target == RWKERNEL_UTF32
            ? kvlangXvalueCharUtf8ToUtf32(data, length, converted, capacity, &length)
            : kvlangXvalueCharUtf32ToUtf8(data, length, (char *)converted, capacity, &length);
        if (!valid) {
            free(converted);
            return -EILSEQ;
        }
        data = converted;
    }
    int status = 0;
    if (target == RWKERNEL_ASCII)
        for (size_t index = 0; index < length; ++index)
            if (data[index] > 127) { status = -EILSEQ; break; }
    if (!status) status = slot_put(call, string_langtype(target), data, length);
    free(converted);
    return status;
}
