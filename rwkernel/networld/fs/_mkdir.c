// def networld/fs/_mkdir([]char/utf32|[]char/utf8 #path) -> (int64 #result) on cpu
#include "kvlang_runtime.h"

static int rwkernel_networld_fs_mkdir(HostCall *call) {
    if (!valid_c_strings(call, 1)) return -EINVAL;
    char *path = call->inputs[0].text;
    for (char *end = path; ; ++end) {
        if (*end && *end != '/')
            continue;
        char separator = *end;
        *end = 0;
        struct stat metadata;
        if (*path && mkdir(path, 0777) && (errno != EEXIST || stat(path, &metadata) || !S_ISDIR(metadata.st_mode)))
            return put_integer(call, -1);
        if (!separator)
            return put_integer(call, *path ? 0 : -1);
        *end = separator;
    }
}
