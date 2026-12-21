// def rwkernel _abs(int64 #value) -> (int64 #result)
#include <stdint.h>

uint64_t rwkernel_abs(uint64_t value) {
    return (int64_t)value < 0 ? 0 - value : value;
}
