// def device/_key(R /device/, R []char/utf32 #key) -> (optional W bool #down, optional W bool #pressed, optional W bool #released)
#include "kvlang_runtime.h"
#include "device.h"

static int rwkernel_device_key(HostCall *call) {
    if (memchr(call->inputs[1].text, 0, call->inputs[1].length)) return -EINVAL;
    SDL_Scancode key = SDL_GetScancodeFromName(call->inputs[1].text);
    if (key == SDL_SCANCODE_UNKNOWN) return -EINVAL;
    return device_button(call, &call->window->keyboard, key, SDL_NUM_SCANCODES);
}
