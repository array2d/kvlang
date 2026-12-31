// def networld/fs/_append(R []char/utf32|[]char/utf8 #path, R []uint8 #data) -> (W int64 #result)
#include "kvlang_runtime.h"

static int rwkernel_networld_fs_append(HostCall *call) {
    return write_file(call, "ab");
}
