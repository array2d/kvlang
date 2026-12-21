// def rwkernel _ge(int64 #left, int64 #right) -> (bool #result)
#include <stdint.h>

uint64_t rwkernel_ge(uint64_t left, uint64_t right) {
    return (int64_t)left >= (int64_t)right;
}
