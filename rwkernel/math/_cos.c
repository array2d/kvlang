// def math/_cos(R int64|float64 #value) -> (W float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_cos(RWKernelArgument value) {
    return cos(rwkernel_number(value));
}
