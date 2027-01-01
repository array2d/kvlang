// def net/_endpoint(R int64 #handle, R bool #peer) -> (W []char/utf32 #address, W int64 #port)
#include "kvlang_runtime.h"
#include "connection.h"

static int rwkernel_net_endpoint(HostCall *call) {
    NetworkSocket **position = network_position(call);
    if (!position) return -EBADF;
    struct sockaddr_storage address;
    socklen_t length = sizeof address;
    int descriptor = (*position)->descriptor;
    bool peer = call->inputs[1].value.body.data[0];
    int result = peer ? getpeername(descriptor, (struct sockaddr *)&address, &length)
                      : getsockname(descriptor, (struct sockaddr *)&address, &length);
    if (result) return -errno;
    char name[NI_MAXHOST];
    int64_t port;
    int status = network_address((struct sockaddr *)&address, length, name, &port);
    if (!status) status = put_text(call, name, strlen(name));
    return status ? status : put_result(call, 1, "int64", &port, sizeof port);
}
