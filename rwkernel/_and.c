// def rwkernel _and(bool #left, bool #right) -> (bool #result)
#include <stdint.h>

uint64_t rwkernel_and(uint64_t left, uint64_t right) {
    return left && right;
}
