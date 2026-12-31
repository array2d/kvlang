// def math/_atan2(R int64|float64 #left, R int64|float64 #right) -> (W float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_atan2(RWKernelArgument left, RWKernelArgument right) {
    return atan2(rwkernel_number(left), rwkernel_number(right));
}
