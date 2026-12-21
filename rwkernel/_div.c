// def rwkernel _div(int64 #left, int64 #right) -> (int64 #result)
#include <stdint.h>

uint64_t rwkernel_div(uint64_t left, uint64_t right) {
    return right == UINT64_MAX ? 0 - left : (uint64_t)((int64_t)left / (int64_t)right);
}
