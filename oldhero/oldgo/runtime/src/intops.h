#pragma once
#include <stdbool.h>
#include <stdint.h>
static inline int64_t kvi_add(int64_t a, int64_t b) {
    return (int64_t)((uint64_t)a + (uint64_t)b);
}
static inline int64_t kvi_sub(int64_t a, int64_t b) {
    return (int64_t)((uint64_t)a - (uint64_t)b);
}
static inline int64_t kvi_mul(int64_t a, int64_t b) {
    return (int64_t)((uint64_t)a * (uint64_t)b);
}
static inline int64_t kvi_neg(int64_t a) {
    return (int64_t)(0u - (uint64_t)a);
}
static inline int64_t kvi_abs(int64_t a) {
    return a < 0 ? kvi_neg(a) : a;
}
static inline int64_t kvi_div(int64_t a, int64_t b, bool u) {
    if (u)
        return (int64_t)((uint64_t)a / (uint64_t)b);
    return b == -1 ? kvi_neg(a) : a / b;
}
static inline int64_t kvi_mod(int64_t a, int64_t b, bool u) {
    if (u)
        return (int64_t)((uint64_t)a % (uint64_t)b);
    return b == -1 ? 0 : a % b;
}
static inline int64_t kvi_shl(int64_t a, int64_t n) {
    return (int64_t)((uint64_t)a << ((uint64_t)n & 63u));
}
static inline int64_t kvi_shr(int64_t a, int64_t n, bool u) {
    unsigned s = (unsigned)((uint64_t)n & 63u);
    if (u || a >= 0)
        return (int64_t)((uint64_t)a >> s);
    return (int64_t)~(~(uint64_t)a >> s);
}
