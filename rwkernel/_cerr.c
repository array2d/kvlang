// def _cerr(R []char/utf32|[]char/utf8|char/utf32|char/utf8|char/ascii|[]uint8|uint8|int64|bool|float64... #values) -> ()
#include "kvlang_runtime.h"

static int rwkernel_cerr(HostCall *call) {
    static const HostOperand space = {.text = " ", .length = 1}, newline = {.text = "\n", .length = 1};
    return print_values(stderr, call->inputs, call->reads, &space, &newline);
}
