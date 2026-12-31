// def _mod(R int64 #left, R int64 #right) -> (W int64 #result)
#include <stdint.h>

uint64_t rwkernel_mod(uint64_t left, uint64_t right) {
    return right == UINT64_MAX ? 0 : (int64_t)left % (int64_t)right;
}
