// def networld/fs/_del(R []char/utf32|[]char/utf8 #path) -> (W int64 #result)
#include "kvlang_runtime.h"

static int rwkernel_networld_fs_del(HostCall *call) {
    if (!valid_c_strings(call, 1)) return -EINVAL;
    return put_integer(call, remove(call->inputs[0].text));
}
