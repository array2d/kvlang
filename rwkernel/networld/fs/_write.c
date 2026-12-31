// def networld/fs/_write(R []char/utf32|[]char/utf8 #path, R []uint8 #data) -> (W int64 #result)
#include "kvlang_runtime.h"

static int rwkernel_networld_fs_write(HostCall *call) {
    return write_file(call, "wb");
}
