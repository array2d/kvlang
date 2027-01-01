// def stdio/_isterminal(R int64 #descriptor) -> (W bool #result)
#include "kvlang_runtime.h"

static int rwkernel_stdio_isterminal(HostCall *call) {
    int64_t descriptor;
    if (!slot_integer(call->inputs[0].value, &descriptor) ||
        descriptor < STDIN_FILENO || descriptor > STDERR_FILENO) return -EINVAL;
    return put_boolean(call, isatty((int)descriptor));
}
