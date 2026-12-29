// def math/_asin(int64|float64 #value) -> (float64 #result) on cpu
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_asin(RWKernelArgument value) {
    return asin(rwkernel_number(value));
}
