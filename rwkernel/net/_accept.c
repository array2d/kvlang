// def net/_accept(R int64 #listener) -> (W int64 #connection)
#include "kvlang_runtime.h"
#include "connection.h"

static int rwkernel_net_accept(HostCall *call) {
    NetworkSocket *listener = network_socket(call, LISTENING_SOCKET);
    if (!listener) return -EBADF;
    int descriptor;
    do {
        descriptor = accept(listener->descriptor, NULL, NULL);
    } while (descriptor < 0 && errno == EINTR);
    return descriptor < 0 ? -errno : network_register(call, descriptor, CONNECTED_SOCKET);
}
