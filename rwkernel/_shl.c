// def _shl(R int64 #value, R int64 #count) -> (W int64 #result)
#include <stdint.h>

uint64_t rwkernel_shl(uint64_t value, uint64_t count) {
    return value << (count & 63);
}
