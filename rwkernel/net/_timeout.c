// def net/_timeout(R int64 #connection, R int64 #milliseconds) -> ()
#include "kvlang_runtime.h"
#include "connection.h"

static int rwkernel_net_timeout(HostCall *call) {
    NetworkSocket *endpoint = network_socket(call, CONNECTED_SOCKET);
    if (!endpoint) return -EBADF;
    int64_t milliseconds;
    if (!slot_integer(call->inputs[1].value, &milliseconds) || milliseconds < 0) return -EINVAL;
    struct timeval interval = {.tv_sec = milliseconds / 1000, .tv_usec = (milliseconds % 1000) * 1000};
    if (setsockopt(endpoint->descriptor, SOL_SOCKET, SO_RCVTIMEO, &interval, sizeof interval) ||
        setsockopt(endpoint->descriptor, SOL_SOCKET, SO_SNDTIMEO, &interval, sizeof interval)) return -errno;
    return 0;
}
