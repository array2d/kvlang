// def math/_sinh(R int64|float64 #value) -> (W float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_sinh(RWKernelArgument value) {
    return sinh(rwkernel_number(value));
}
