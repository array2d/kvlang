// def string/_formatint(int64 #value, int64 #base) -> ([]char/utf32 #result) on cpu
#include "../rwkernel_slot.h"

static int rwkernel_string_formatint(const RWKernelCall *call) {
    int64_t value, base;
    if (call->count != 2 || !slot_integer(call->inputs[0], &value) || !slot_integer(call->inputs[1], &base))
        return -EINVAL;
    if (base < 2 || base > 36) return -ERANGE;
    uint64_t magnitude = value < 0 ? 0 - (uint64_t)value : (uint64_t)value;
    uint32_t digits[65];
    unsigned start = 65;
    do {
        digits[--start] = "0123456789abcdefghijklmnopqrstuvwxyz"[magnitude % base];
        magnitude /= base;
    } while (magnitude);
    if (value < 0) digits[--start] = '-';
    return slot_put(call, "[]char/utf32", digits + start, (65 - start) * sizeof *digits);
}
