// def kvlang/_resolvekey('[int64]'int64|'int64'int64|'[int64]'[]char/utf32|'bool'int64|'float64'int64|'[]char/utf8'int64|'[]char/utf32'int64|'[]char/ascii'int64 #map, int64|bool|float64|[]char/utf8|[]char/utf32|[]char/ascii #key) -> (int64|[]char/utf32 #result)
#include "../rwkernel_slot.h"
#include <kvlangxvalue/char_codec.h>

static int rwkernel_kvlang_resolvekey(const RWKernelCall *call) {
    if (call->count != 2)
        return -EINVAL;
    const IndexedMap *map = indexed_map(call->inputs[0].type);
    KVLangSlot key = call->inputs[1];
    if (!map || !slot_is(key.type, map->key))
        return -EINVAL;
    char directory[4096];
    int length = snprintf(directory, sizeof directory, "%s/", call->source);
    if (length < 0 || length >= (int)sizeof directory)
        return -ENAMETOOLONG;
    uint8_t path[4096];
    uint64_t prefix, suffix;
    int status = kvspaceKeyEncode(directory, length, NULL, KVSPACE_TEXT_STRICT, path, sizeof path, &prefix);
    if (status)
        return status;
    kvspace_segment_t member = {key.body.data, key.body.length, map->segment, 0};
    char text[4096];
    if (slot_string(key)) {
        size_t size;
        if (!kvlangXvalueCharUtf32ToUtf8(key.body.data, key.body.length, text, sizeof text, &size))
            return -EILSEQ;
        member.data = text;
        member.length = size;
    }
    status = kvspaceKeyEncode(&member, 1, NULL, KVSPACE_KEY_SEGMENTS, path + prefix, sizeof path - prefix, &suffix);
    return status ? status : slot_put(call, map->pointer, path, prefix + suffix);
}
