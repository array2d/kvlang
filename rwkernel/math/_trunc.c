// def math/_trunc(R int64|float64 #value) -> (W float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_trunc(RWKernelArgument value) {
    return trunc(rwkernel_number(value));
}
