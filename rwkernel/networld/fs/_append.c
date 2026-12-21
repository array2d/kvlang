// def rwkernel networld/fs/_append([]char/utf32|[]char/utf8 #path, []uint8 #data) -> (int64 #result)
#include "kvlang_runtime.h"

static int rwkernel_networld_fs_append(HostCall *call) {
    return write_file(call, "ab");
}
