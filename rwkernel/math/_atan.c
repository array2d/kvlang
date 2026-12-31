// def math/_atan(R int64|float64 #value) -> (W float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_atan(RWKernelArgument value) {
    return atan(rwkernel_number(value));
}
