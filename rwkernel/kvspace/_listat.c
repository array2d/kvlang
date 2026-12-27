// def kvspace/_listat('[int64]'int64|'int64'int64|'[int64]'[]char/utf32|'bool'int64|'float64'int64|'[]char/utf8'int64|'[]char/utf32'int64|'[]char/ascii'int64|'[]char/utf8'[]char/utf32|'[2]int32'int64|'[2]int64'int64|'[2]float32'int64|'[2]float64'int64|'[2]float64'[]char/utf32 #group, int64 #index) -> (int64|bool|float64|[]char/utf8|[]char/utf32|[]char/ascii|[2]int32|[2]int64|[2]float32|[2]float64 #key)
#include "../rwkernel_slot.h"
#include <kvlangxvalue/char_codec.h>

static int write_member_key(const RWKernelCall *call, const IndexedMap *map, kvspace_segment_t member) {
    if (member.type != indexed_segment(map) || member.directory) return -EINVAL;
    if (member.type != KVSPACE_STRING || strcmp(map->key, "[]char/utf32"))
        return slot_put(call, map->key, member.data, member.length);
    if (member.length > UINT32_MAX / 4) return -EOVERFLOW;
    size_t length, capacity = 4 * member.length;
    uint8_t *text = malloc(capacity);
    if (!text) return -ENOMEM;
    int status = kvlangXvalueCharUtf8ToUtf32(member.data, member.length, text, capacity, &length)
        ? slot_put(call, map->key, text, length) : -EILSEQ;
    free(text);
    return status;
}

static int rwkernel_kvspace_listat(const RWKernelCall *call) {
    int64_t index;
    if (call->count != 2 || !slot_integer(call->inputs[1], &index)) return -EINVAL;
    const IndexedMap *map = indexed_map(call->inputs[0].type);
    if (!map) return -EINVAL;
    kvspace_anchor_t group;
    int status = kvspaceAnchorOf(call->space, call->source.data, call->source.length, NULL, KVSPACE_KEY_BINARY, &group);
    if (status) return status;
    kvspace_listing_t listing = {0};
    status = kvspaceListMembers(call->space, NULL, 0, &group, KVSPACE_KEY_SEGMENTS, &listing);
    if (status) return status;
    if (index < 0 || (uint64_t)index >= listing.count) return -ERANGE;
    if (listing.count > (SIZE_MAX - listing.bytes) / sizeof *listing.members) return -EOVERFLOW;
    listing.member_capacity = listing.count;
    listing.data_capacity = listing.bytes;
    listing.members = malloc(listing.count * sizeof *listing.members + listing.bytes);
    if (!listing.members) return -ENOMEM;
    listing.data = listing.members + listing.count;
    status = kvspaceListMembers(call->space, NULL, 0, &group, KVSPACE_KEY_SEGMENTS, &listing);
    if (!status)
        status = (uint64_t)index < listing.count ? write_member_key(call, map, listing.members[index]) : -ERANGE;
    free(listing.members);
    return status;
}
