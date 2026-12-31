// def networld/fs/_rename(R []char/utf32|[]char/utf8 #source, R []char/utf32|[]char/utf8 #destination) -> (W int64 #result)
#include "kvlang_runtime.h"

static int rwkernel_networld_fs_rename(HostCall *call) {
    if (!valid_c_strings(call, 2)) return -EINVAL;
    return put_integer(call, rename(call->inputs[0].text, call->inputs[1].text));
}
