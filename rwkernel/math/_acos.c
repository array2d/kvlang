// def rwkernel math/_acos(int64|float64 #value) -> (float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_acos(RWKernelArgument value) {
    return acos(rwkernel_number(value));
}
