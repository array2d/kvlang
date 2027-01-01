// def device/_poll() -> (RW /device/, W bool #open, W bool #focused, W int64 #width, W int64 #height, W float64 #seconds)
#include "kvlang_runtime.h"
#include "events.h"

static int rwkernel_device_poll(HostCall *call) {
    return window_events(call, false);
}
