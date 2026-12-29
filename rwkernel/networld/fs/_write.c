// def networld/fs/_write([]char/utf32|[]char/utf8 #path, []uint8 #data) -> (int64 #result) on cpu
#include "kvlang_runtime.h"

static int rwkernel_networld_fs_write(HostCall *call) {
    return write_file(call, "wb");
}
