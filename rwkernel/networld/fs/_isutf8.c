// def networld/fs/_isutf8([]char/utf32|[]char/utf8 #path) -> (bool #result) on cpu
#include "kvlang_runtime.h"

static int rwkernel_networld_fs_isutf8(HostCall *call) {
    if (!valid_c_strings(call, 1)) return -EINVAL;
    FILE *file = fopen(call->inputs[0].text, "rb");
    if (!file)
        return put_boolean(call, false);
    char *line = NULL;
    size_t capacity = 0, length;
    ssize_t size;
    bool valid = true;
    while (valid && (size = getline(&line, &capacity, file)) >= 0)
        valid = kvlangXvalueTextToBytes("[]char/utf32", strlen("[]char/utf32"), line, size, NULL, 0, &length, NULL);
    valid = valid && !ferror(file);
    free(line);
    fclose(file);
    return put_boolean(call, valid);
}
