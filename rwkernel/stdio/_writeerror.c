// def stdio/_writeerror(R []char/utf32 #separator, R []char/utf32 #ending, R []bit... #values) -> ()
#include "kvlang_runtime.h"

static int rwkernel_stdio_writeerror(HostCall *call) {
    return print_values(stderr, call);
}
