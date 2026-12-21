// def rwkernel math/_round(int64|float64 #value) -> (float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_round(RWKernelArgument value) {
    return round(rwkernel_number(value));
}
