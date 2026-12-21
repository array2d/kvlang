// def rwkernel _shl(int64 #value, int64 #count) -> (int64 #result)
#include <stdint.h>

uint64_t rwkernel_shl(uint64_t value, uint64_t count) {
    return value << (count & 63);
}
