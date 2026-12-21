// def rwkernel _mul(int64 #left, int64 #right) -> (int64 #result)
#include <stdint.h>

uint64_t rwkernel_mul(uint64_t left, uint64_t right) {
    return left * right;
}
