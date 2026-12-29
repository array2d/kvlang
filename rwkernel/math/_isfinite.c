// def math/_isfinite(int64|float64 #value) -> (bool #result) on cpu
#include "../rwkernel_argument.h"
#include <math.h>

uint64_t rwkernel_isfinite(RWKernelArgument value) {
    return !!isfinite(rwkernel_number(value));
}
