// def networld/fs/_size([]char/utf32|[]char/utf8 #path) -> (int64 #result) on cpu
#include "kvlang_runtime.h"

static int rwkernel_networld_fs_size(HostCall *call) {
    if (!valid_c_strings(call, 1)) return -EINVAL;
    struct stat metadata;
    return put_integer(call, stat(call->inputs[0].text, &metadata) ? -1 : (int64_t)metadata.st_size);
}
