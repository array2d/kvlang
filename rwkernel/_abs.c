// def rwkernel _abs(int64) -> (int64)
#include <stdint.h>

uint64_t rwkernel_abs(uint64_t value) {
    return (int64_t)value < 0 ? 0 - value : value;
}
