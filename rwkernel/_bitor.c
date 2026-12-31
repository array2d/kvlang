// def _bitor(R int64 #left, R int64 #right) -> (W int64 #result)
#include <stdint.h>

uint64_t rwkernel_bitor(uint64_t left, uint64_t right) {
    return left | right;
}
