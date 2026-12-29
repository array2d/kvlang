// def math/_sin(int64|float64 #value) -> (float64 #result) on cpu
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_sin(RWKernelArgument value) {
    return sin(rwkernel_number(value));
}
