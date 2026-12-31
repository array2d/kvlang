// def _min(R int64 #left, R int64 #right) -> (W int64 #result)
#include <stdint.h>

uint64_t rwkernel_min(uint64_t left, uint64_t right) {
    return (int64_t)left < (int64_t)right ? left : right;
}
