// def _cerr([]char/utf32|[]char/utf8|char/utf32|char/utf8|char/ascii|[]uint8|uint8|int64|bool|float64... #values) -> () on cpu
#include "kvlang_runtime.h"

static int rwkernel_cerr(HostCall *call) {
    return print_values(call, stderr, true);
}
