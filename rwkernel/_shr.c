// def rwkernel _shr(int64 #value, int64 #count) -> (int64 #result)
#include <stdint.h>

uint64_t rwkernel_shr(uint64_t value, uint64_t count) {
    return (int64_t)value >> (count & 63);
}
