// def math/_floor(R int64|float64 #value) -> (W float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_floor(RWKernelArgument value) {
    return floor(rwkernel_number(value));
}
