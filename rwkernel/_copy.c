// def rwkernel _copy(int64|bool|float64 #value) -> (int64|bool|float64 #result)
#include "rwkernel_argument.h"

RWKernelArgument rwkernel_copy(RWKernelArgument value) {
    return value;
}
