// def math/_ceil(int64|float64 #value) -> (float64 #result) on cpu
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_ceil(RWKernelArgument value) {
    return ceil(rwkernel_number(value));
}
