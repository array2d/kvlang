// def rwkernel math/_cosh(int64|float64 #value) -> (float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_cosh(RWKernelArgument value) {
    return cosh(rwkernel_number(value));
}
