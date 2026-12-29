// def _println([]char/utf32|[]char/utf8|[]char/ascii|char/utf32|char/utf8|char/ascii|[]uint8|uint8|int64|bool|float64...) -> () on cpu
#include "kvlang_runtime.h"

static int rwkernel_println(HostCall *call) {
    return print_values(call, stdout, true);
}
