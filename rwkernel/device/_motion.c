// def device/_motion(R /device/) -> (optional W float64 #x, optional W float64 #y, optional W float64 #movementx, optional W float64 #movementy, optional W float64 #wheelx, optional W float64 #wheely)
#include "kvlang_runtime.h"
#include "events.h"

static int rwkernel_device_motion(HostCall *call) {
    if (!call->window->handle) return -ENODEV;
    for (unsigned i = 0; i < MOUSE_AXES; ++i) {
        if (!call->outputs[i].binding.path.length) continue;
        double value;
        int status = device_load(call, &call->window->mouse, mouse_fields[i], &value, sizeof value, "float64");
        if (status) return status;
        status = put_result(call, i, "float64", &value, sizeof value);
        if (status) return status;
    }
    return 0;
}
