// def math/_hypot(R int64|float64 #left, R int64|float64 #right) -> (W float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_hypot(RWKernelArgument left, RWKernelArgument right) {
    return hypot(rwkernel_number(left), rwkernel_number(right));
}
