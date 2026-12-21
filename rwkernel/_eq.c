// def rwkernel _eq(int64|bool #left, int64|bool #right) -> (bool #result)
#include <stdint.h>

uint64_t rwkernel_eq(uint64_t left, uint64_t right) {
    return left == right;
}
