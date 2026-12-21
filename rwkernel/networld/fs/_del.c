// def rwkernel networld/fs/_del([]char/utf32|[]char/utf8 #path) -> (int64 #result)
#include "kvlang_runtime.h"

static int rwkernel_networld_fs_del(HostCall *call) {
    return put_integer(call, remove(call->inputs[0].text));
}
