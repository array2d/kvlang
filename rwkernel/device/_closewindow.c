// def device/_closewindow() -> (RW /device/)
#include "kvlang_runtime.h"
#include "events.h"

static int rwkernel_device_closewindow(HostCall *call) {
    HostWindow *window = call->window;
    if (!window->handle) return -ENODEV;
    return window_finish(window, call->space);
}
