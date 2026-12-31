// def math/_round(R int64|float64 #value) -> (W float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_round(RWKernelArgument value) {
    return round(rwkernel_number(value));
}
