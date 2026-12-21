// def rwkernel math/_tan(int64|float64 #value) -> (float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_tan(RWKernelArgument value) {
    return tan(rwkernel_number(value));
}
