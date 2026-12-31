// def networld/fs/_exists(R []char/utf32|[]char/utf8 #path) -> (W bool #result)
#include "kvlang_runtime.h"

static int rwkernel_networld_fs_exists(HostCall *call) {
    if (!valid_c_strings(call, 1)) return -EINVAL;
    return put_boolean(call, !access(call->inputs[0].text, F_OK));
}
