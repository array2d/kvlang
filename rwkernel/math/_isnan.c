// def math/_isnan(R int64|float64 #value) -> (W bool #result)
#include "../rwkernel_argument.h"
#include <math.h>

uint64_t rwkernel_isnan(RWKernelArgument value) {
    return !!isnan(rwkernel_number(value));
}
