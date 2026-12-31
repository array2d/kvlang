// def struct/_new() -> (W struct #result)
#include "../rwkernel_slot.h"

static int initialize_array(void *space, const kvspace_anchor_t *directory, const kvspace_segment_t *name, const void *context) {
    const RWKernelCall *call = context;
    uint64_t offset;
    int status = kvspaceResolveOffset(space, name, 1, directory, KVSPACE_KEY_SEGMENTS, &offset);
    if (status) return status;
    const uint8_t *wire = kvspaceXvalueInProcessAddress(space) + offset;
    if (kvspaceXvalueHeadLen((const kvspaceXvalueHead *)wire)) return 0;
    const uint8_t *type;
    uint16_t length = kvlangXvalueAttrLangtype(wire, &type);
    if (length < 3 || type[0] != '[' || type[1] == ']') return 0;
    char concrete[KVLANG_PATH_CAPACITY];
    if (length >= sizeof concrete) return -ENAMETOOLONG;
    memcpy(concrete, type, length);
    concrete[length] = 0;
    uint32_t bytes;
    if (!call->storage_bytes(call->types, concrete, &bytes)) return -EINVAL;
    uint8_t *array = kvlangXvalueNewKey(space, name, 1, directory, KVSPACE_KEY_SEGMENTS, NULL, bytes, concrete);
    if (!array) return -ENOMEM;
    memset(array + KVSPACE_XVALUE_HEAD_LEN, 0, bytes);
    return 0;
}

static int rwkernel_struct_new(const RWKernelCall *call) {
    if (call->count) return -EINVAL;
    int status = slot_struct_prototype(call->space, call->library, call->type);
    if (status) return status;
    const char *prototype = call->type + 5;
    status = kvspaceCopyTree(call->space, prototype, strlen(prototype), call->library, KVSPACE_TEXT_STRICT,
                             call->destination.data, call->destination.length, call->anchor, KVSPACE_KEY_BINARY);
    if (status) return status;
    kvspace_anchor_t group;
    status = kvspaceAnchorOf(call->space, call->destination.data, call->destination.length, call->anchor,
                             KVSPACE_KEY_BINARY, &group);
    if (!status) status = slot_visit_leaves(call->space, &group, call, initialize_array);
    return status ? status : slot_put(call, call->type, NULL, 0);
}
