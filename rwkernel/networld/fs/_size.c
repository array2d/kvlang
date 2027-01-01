// def networld/fs/_size(R []char/utf32|[]char/utf8 #path) -> (W int64 #result)
#include "kvlang_runtime.h"

static int rwkernel_networld_fs_size(HostCall *call) {
    if (!valid_c_strings(call, 1)) return -EINVAL;
    struct stat metadata;
    bool regular = !stat(call->inputs[0].text, &metadata) && S_ISREG(metadata.st_mode);
    return put_integer(call, regular ? (int64_t)metadata.st_size : -1);
}
