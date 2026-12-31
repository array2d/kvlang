// def _not(R bool #value) -> (W bool #result)
#include <stdint.h>

uint64_t rwkernel_not(uint64_t value) {
    return !value;
}
