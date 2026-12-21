// def rwkernel _copy(int64|bool|float64|[]char/utf32 #value) -> (int64|bool|float64|[]char/utf32 #result)
#include "rwkernel_argument.h"

RWKernelArgument rwkernel_copy(RWKernelArgument value) {
    return value;
}
