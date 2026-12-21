// def rwkernel math/_tanh(int64|float64 #value) -> (float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_tanh(RWKernelArgument value) {
    return tanh(rwkernel_number(value));
}
