// def rwkernel _copy(int64|bool #value) -> (int64|bool #result)
#include <stdint.h>

uint64_t rwkernel_copy(uint64_t value) {
    return value;
}
