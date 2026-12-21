// def rwkernel math/_floor(int64|float64 #value) -> (float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_floor(RWKernelArgument value) {
    return floor(rwkernel_number(value));
}
