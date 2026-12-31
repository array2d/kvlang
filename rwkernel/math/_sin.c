// def math/_sin(R int64|float64 #value) -> (W float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_sin(RWKernelArgument value) {
    return sin(rwkernel_number(value));
}
