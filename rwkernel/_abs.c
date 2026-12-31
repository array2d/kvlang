// def _abs(R int64) -> (W int64)
#include <stdint.h>

uint64_t rwkernel_abs(uint64_t value) {
    return (int64_t)value < 0 ? 0 - value : value;
}
