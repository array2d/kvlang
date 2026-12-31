// def _and(R bool #left, R bool #right) -> (W bool #result)
#include <stdint.h>

uint64_t rwkernel_and(uint64_t left, uint64_t right) {
    return left && right;
}
