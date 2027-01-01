// def device/_button(R /device/, R []char/utf32 #button) -> (optional W bool #down, optional W bool #pressed, optional W bool #released)
#include "kvlang_runtime.h"
#include "device.h"

static int rwkernel_device_button(HostCall *call) {
    const char *names[] = {"left", "middle", "right", "back", "forward"};
    const char *button = call->inputs[1].text;
    for (unsigned index = 0; index < MOUSE_BUTTON_COUNT; ++index) {
        if (call->inputs[1].length == strlen(names[index]) && !memcmp(button, names[index], strlen(names[index])))
            return device_button(call, &call->window->mouse, index, MOUSE_BUTTON_COUNT);
    }
    return -EINVAL;
}
