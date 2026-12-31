// def math/_log10(R int64|float64 #value) -> (W float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_log10(RWKernelArgument value) {
    return log10(rwkernel_number(value));
}
