// def stdout/_write(R []char/utf32 #separator, R []char/utf32 #ending, R []bit... #values) -> ()
#include "kvlang_runtime.h"

static int rwkernel_stdout_write(HostCall *call) {
    return print_values(stdout, call->inputs + 2, call->reads - 2, call->inputs, call->inputs + 1);
}
