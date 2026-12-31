// def map/_nextindex(R '[int64]'int64|'[int64]'[]char/utf32 #members) -> (W int64 #index)
#include "../rwkernel_slot.h"

static int rwkernel_map_nextindex(const RWKernelCall *call) {
    if (call->count != 1) return -EINVAL;
    kvspace_anchor_t group;
    int status = kvspaceAnchorOf(call->space, call->source.data, call->source.length, NULL, KVSPACE_KEY_BINARY, &group);
    if (status) return status;
    kvspace_listing_t listing = {0};
    status = slot_list_members(call->space, &group, &listing);
    int64_t maximum = -1;
    for (uint64_t index = 0; !status && index < listing.count; ++index) {
        const kvspace_segment_t *member = &listing.members[index];
        if (member->type != KVSPACE_INT64 || member->directory) {
            status = -EINVAL;
            break;
        }
        int64_t key;
        memcpy(&key, member->data, sizeof key);
        if (key > maximum) maximum = key;
    }
    free(listing.members);
    if (status) return status;
    if (maximum == INT64_MAX) return -EOVERFLOW;
    int64_t next = maximum + 1;
    return slot_put(call, "int64", &next, sizeof next);
}
