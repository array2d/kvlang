// def kvlang/_resolvekey(R '[int64]'int64|'int64'int64|'[int64]'[]char/utf32|'bool'int64|'float64'int64|'[]char/utf8'int64|'[]char/utf32'int64|'[]char/ascii'int64|'[]char/utf8'[]char/utf32|'[2]int32'int64|'[2]int64'int64|'[2]int64'[]char/utf32|'[2]float32'int64|'[2]float64'int64|'[2]float64'[]char/utf32 #map, R int64|bool|float64|[]char/utf8|[]char/utf32|[]char/ascii|[2]int32|[2]int64|[2]float32|[2]float64 #key) -> (W int64|[]char/utf32 #result)
#include "../rwkernel_slot.h"
#include <kvlangxvalue/char_codec.h>

static int rwkernel_kvlang_resolvekey(const RWKernelCall *call) {
    if (call->count != 2)
        return -EINVAL;
    const IndexedMap *map = indexed_map(call->inputs[0].type);
    KVLangSlot key = call->inputs[1];
    if (!map || !slot_is(key.type, map->key))
        return -EINVAL;
    uint8_t path[4096];
    uint64_t length;
    kvspace_segment_t member = {key.body.data, key.body.length, indexed_segment(map), 0};
    char text[4096];
    if (slot_string(key)) {
        size_t size;
        if (!kvlangXvalueCharUtf32ToUtf8(key.body.data, key.body.length, text, sizeof text, &size))
            return -EILSEQ;
        member.data = text;
        member.length = size;
    }
    int status = append_member(call->source, &member, 1, KVSPACE_KEY_SEGMENTS, path, sizeof path, &length);
    return status ? status : slot_put(call, map->pointer, path, length);
}
