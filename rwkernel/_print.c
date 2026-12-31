// def _print(R []char/utf32|[]char/utf8|char/utf32|char/utf8|char/ascii|[]uint8|uint8|uint32|uint64|int64|bool|float64... #values) -> ()
#include "kvlang_runtime.h"

static int rwkernel_print(HostCall *call) {
    return print_values(call, stdout, false);
}
