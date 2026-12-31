// def networld/fs/_read(R []char/utf32|[]char/utf8 #path, R int64 #start, R int64 #length) -> (W []uint8 #data)
#include "kvlang_runtime.h"

static int rwkernel_networld_fs_read(HostCall *call) {
    if (!valid_c_strings(call, 1)) return -EINVAL;
    int64_t start, length;
    if (!slot_integer(call->inputs[1].value, &start) || !slot_integer(call->inputs[2].value, &length))
        return -EINVAL;
    FILE *file = fopen(call->inputs[0].text, "rb");
    uint8_t *data = NULL;
    size_t size = 0;
    int status = 0;
    if (file) {
        struct stat metadata;
        if (start < 0)
            start = 0;
        if (fstat(fileno(file), &metadata) || (start && fseeko(file, start, SEEK_SET)))
            length = 0;
        else if (S_ISREG(metadata.st_mode) && length > metadata.st_size - start)
            length = metadata.st_size - start;
        if (length > INT32_MAX)
            status = -EOVERFLOW;
        else if (length > 0) {
            data = malloc(length);
            if (data)
                size = fread(data, 1, length, file);
            else
                status = -ENOMEM;
        }
        fclose(file);
    }
    if (!status)
        status = put_result(call, 0, "[]uint8", data, size);
    free(data);
    return status;
}
