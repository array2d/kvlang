// def _shr(R int64 #value, R int64 #count) -> (W int64 #result)
#include <stdint.h>

uint64_t rwkernel_shr(uint64_t value, uint64_t count) {
    return (int64_t)value >> (count & 63);
}
