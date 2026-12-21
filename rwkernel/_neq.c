// def rwkernel _neq(int64|bool #left, int64|bool #right) -> (bool #result)
#include <stdint.h>

uint64_t rwkernel_neq(uint64_t left, uint64_t right) {
    return left != right;
}
