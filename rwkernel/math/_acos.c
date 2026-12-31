// def math/_acos(R int64|float64 #value) -> (W float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_acos(RWKernelArgument value) {
    return acos(rwkernel_number(value));
}
