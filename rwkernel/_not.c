// def _not(bool #value) -> (bool #result) on cpu
#include <stdint.h>

uint64_t rwkernel_not(uint64_t value) {
    return !value;
}
