// def networld/fs/_read(R []char/utf32|[]char/utf8 #path, R int64 #start, R int64 #length) -> (W []uint8 #data)
#include "kvlang_runtime.h"

static int read_file_range(FILE *file, int64_t start, int64_t length, uint8_t **data) {
    struct stat metadata;
    if (fstat(fileno(file), &metadata) || (start && fseeko(file, start, SEEK_SET)))
        return -errno;
    if (S_ISDIR(metadata.st_mode)) return -EISDIR;
    if (S_ISREG(metadata.st_mode) && length > metadata.st_size - start)
        length = metadata.st_size - start;
    if (length <= 0) return 0;
    if (length > INT32_MAX) return -EOVERFLOW;
    *data = malloc(length);
    if (!*data) return -ENOMEM;
    size_t size = fread(*data, 1, length, file);
    return ferror(file) ? -errno : (int)size;
}

static int rwkernel_networld_fs_read(HostCall *call) {
    int64_t start, length;
    if (!valid_c_strings(call, 1) || !slot_integer(call->inputs[1].value, &start) ||
        !slot_integer(call->inputs[2].value, &length) || start < 0 || length < 0)
        return -EINVAL;
    FILE *file = fopen(call->inputs[0].text, "rb");
    if (!file) return -errno;
    uint8_t *data = NULL;
    int size = read_file_range(file, start, length, &data);
    if (fclose(file) && size >= 0) size = -errno;
    int status = size < 0 ? size : put_result(call, 0, "[]uint8", data, size);
    free(data);
    return status;
}
