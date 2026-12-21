// def rwkernel math/_sinh(int64|float64 #value) -> (float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_sinh(RWKernelArgument value) {
    return sinh(rwkernel_number(value));
}
