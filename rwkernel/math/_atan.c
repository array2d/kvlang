// def rwkernel math/_atan(int64|float64 #value) -> (float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_atan(RWKernelArgument value) {
    return atan(rwkernel_number(value));
}
