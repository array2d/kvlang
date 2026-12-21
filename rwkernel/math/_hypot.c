// def rwkernel math/_hypot(int64|float64 #left, int64|float64 #right) -> (float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_hypot(RWKernelArgument left, RWKernelArgument right) {
    return hypot(rwkernel_number(left), rwkernel_number(right));
}
