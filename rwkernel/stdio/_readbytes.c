// def stdio/_readbytes(R int64 #limit) -> (W []uint8 #data)
#include "kvlang_runtime.h"

static int rwkernel_stdio_readbytes(HostCall *call) {
    int64_t limit;
    if (!slot_integer(call->inputs[0].value, &limit) || limit <= 0) return -EINVAL;
    uint8_t data[65536];
    size_t capacity = limit < (int64_t)sizeof data ? (size_t)limit : sizeof data;
    ssize_t length;
    do {
        length = read(STDIN_FILENO, data, capacity);
    } while (length < 0 && errno == EINTR);
    return length < 0 ? -errno : put_result(call, 0, "[]uint8", data, (size_t)length);
}
