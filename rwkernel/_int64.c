// def rwkernel _int64(int8|int16|int32|int64|uint8|uint16|uint32|uint64|float32|float64 #value) -> (int64 #result)
#include "rwkernel_slot.h"

static int rwkernel_int64(const RWKernelCall *call) {
    return slot_convert_number(call, true);
}
