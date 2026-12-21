// def rwkernel _mod(int64 #left, int64 #right) -> (int64 #result)
#include <stdint.h>

uint64_t rwkernel_mod(uint64_t left, uint64_t right) {
    return right == UINT64_MAX ? 0 : (int64_t)left % (int64_t)right;
}
