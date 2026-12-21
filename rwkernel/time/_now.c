// def rwkernel time/_now() -> (int64 #nanoseconds)
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdint.h>
#include <time.h>

int rwkernel_time_now(int64_t *nanoseconds) {
    struct timespec timestamp;
    if (clock_gettime(CLOCK_MONOTONIC, &timestamp))
        return -errno;
    *nanoseconds = (int64_t)timestamp.tv_sec * 1000000000 + timestamp.tv_nsec;
    return 0;
}
