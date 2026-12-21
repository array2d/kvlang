// def rwkernel _neg(int64 #value) -> (int64 #result)
#include <stdint.h>

uint64_t rwkernel_neg(uint64_t value) {
    return 0 - value;
}
