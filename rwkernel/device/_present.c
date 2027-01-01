// def device/_present(R /device/) -> ()
#include "kvlang_runtime.h"
#include "device.h"

static int rwkernel_device_present(HostCall *call) {
    HostWindow *window = call->window;
    if (!window->handle) return -ENODEV;
    if (window->pass == DRAW_DEPTH) return -EINVAL;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glBlitFramebuffer(0, 0, window->width, window->height, 0, 0, window->width, window->height,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
    if (glGetError()) return -EIO;
    SDL_GL_SwapWindow(window->handle);
    return 0;
}
