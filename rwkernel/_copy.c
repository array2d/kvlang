// def rwkernel _copy(int64|bool|float64|[]char/utf8|[]char/utf32|[]char/ascii #value) -> (int64|bool|float64|[]char/utf8|[]char/utf32|[]char/ascii #result)
#include "rwkernel_argument.h"

RWKernelArgument rwkernel_copy(RWKernelArgument value) {
    return value;
}
