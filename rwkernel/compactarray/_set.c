// def compactarray/_set(int64|float64... #operands) -> ([+]int64|[+]float64 #array)
#include "../rwkernel_slot.h"

static int rwkernel_compactarray_set(const RWKernelCall *call) {
    if (call->count < 2)
        return -EINVAL;
    uint64_t address;
    int status = kvspaceResolveOffset(call->space, call->destination.data, call->destination.length,
                                      call->anchor, KVSPACE_KEY_BINARY, &address);
    if (status)
        return status;
    uint8_t *wire = kvspaceXvalueInProcessAddress(call->space) + address;
    KVLangSlice type;
    type.length = kvlangXvalueAttrLangtype(wire, &type.data);
    if (!slot_type_matches((KVLangSlice){(const uint8_t *)call->type, strlen(call->type)}, type))
        return -EINVAL;
    size_t size, offset;
    const char *element;
    status = compact_shape(type, call->inputs, call->count - 1, &size, &offset, &element);
    if (status)
        return status;
    KVLangSlot value = call->inputs[call->count - 1];
    if (size != ((kvspaceXvalueHead *)wire)->bodylen || !slot_is(value.type, element) || value.body.length != 8)
        return -EINVAL;
    memcpy(wire + KVSPACE_XVALUE_HEAD_LEN + 8 * offset, value.body.data, 8);
    return 0;
}
