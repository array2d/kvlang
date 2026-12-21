// def rwkernel networld/fs/_rename([]char/utf32|[]char/utf8 #source, []char/utf32|[]char/utf8 #destination) -> (int64 #result)
#include "kvlang_runtime.h"

static int rwkernel_networld_fs_rename(HostCall *call) {
    return put_integer(call, rename(call->inputs[0].text, call->inputs[1].text));
}
