// def rwkernel time/_now() -> (int64 #nanoseconds)
#include "kvlang_runtime.h"

#include <time.h>

static int rwkernel_time_now(HostCall *call) {
    struct timespec timestamp;
    if (clock_gettime(CLOCK_MONOTONIC, &timestamp))
        return -errno;
    return put_integer(call, (int64_t)timestamp.tv_sec * 1000000000 + timestamp.tv_nsec);
}
