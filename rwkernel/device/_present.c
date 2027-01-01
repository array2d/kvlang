// def device/_present(R /device/) -> ()
#include "kvlang_runtime.h"
#include "device.h"

static int rwkernel_device_present(HostCall *call) {
    if (!call->window->handle) return -ENODEV;
    if (call->window->pass == DRAW_DEPTH) return -EINVAL;
    SDL_GL_SwapWindow(call->window->handle);
    return 0;
}
