// def rwkernel networld/fs/_size([]char/utf32|[]char/utf8 #path) -> (int64 #result)
#include "kvlang_runtime.h"

static int rwkernel_networld_fs_size(HostCall *call) {
    struct stat metadata;
    return put_integer(call, stat(call->inputs[0].text, &metadata) ? -1 : (int64_t)metadata.st_size);
}
