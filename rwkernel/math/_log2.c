// def math/_log2(R int64|float64 #value) -> (W float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_log2(RWKernelArgument value) {
    return log2(rwkernel_number(value));
}
