// def rwkernel _print([]char/utf32|[]char/utf8|[]uint8|uint8|int64|bool|float64... #values) -> ()
#include "kvlang_runtime.h"

static int rwkernel_print(HostCall *call) {
    return print_values(call, stdout, false);
}
