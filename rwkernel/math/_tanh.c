// def math/_tanh(R int64|float64 #value) -> (W float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_tanh(RWKernelArgument value) {
    return tanh(rwkernel_number(value));
}
