// def rwkernel math/_isinf(int64|float64 #value) -> (bool #result)
#include "../rwkernel_argument.h"
#include <math.h>

uint64_t rwkernel_isinf(RWKernelArgument value) {
    return !!isinf(rwkernel_number(value));
}
