// def math/_ceil(R int64|float64 #value) -> (W float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_ceil(RWKernelArgument value) {
    return ceil(rwkernel_number(value));
}
