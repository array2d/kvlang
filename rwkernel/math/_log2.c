// def rwkernel math/_log2(int64|float64 #value) -> (float64 #result)
#include "../rwkernel_argument.h"
#include <math.h>

double rwkernel_log2(RWKernelArgument value) {
    return log2(rwkernel_number(value));
}
