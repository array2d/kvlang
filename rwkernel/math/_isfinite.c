// def rwkernel math/_isfinite(int64|float64 #value) -> (bool #result)
#include "../rwkernel_argument.h"
#include <math.h>

uint64_t rwkernel_isfinite(RWKernelArgument value) {
    return !!isfinite(rwkernel_number(value));
}
