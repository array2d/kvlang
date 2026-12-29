// def _min(int64 #left, int64 #right) -> (int64 #result) on cpu
#include <stdint.h>

uint64_t rwkernel_min(uint64_t left, uint64_t right) {
    return (int64_t)left < (int64_t)right ? left : right;
}
