// def rwkernel _max(int64 #left, int64 #right) -> (int64 #result)
#include <stdint.h>

uint64_t rwkernel_max(uint64_t left, uint64_t right) {
    return (int64_t)left > (int64_t)right ? left : right;
}
