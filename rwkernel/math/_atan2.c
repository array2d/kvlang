// def rwkernel math/_atan2(int64|float64 #left, int64|float64 #right) -> (float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_atan2(RWKernelArgument left, RWKernelArgument right) {
    return atan2(rwkernel_number(left), rwkernel_number(right));
}
