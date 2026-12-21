// def rwkernel _bitxor(int64 #left, int64 #right) -> (int64 #result)
#include <stdint.h>

uint64_t rwkernel_bitxor(uint64_t left, uint64_t right) {
    return left ^ right;
}
