// def net/_shutdownwrite(R int64 #connection) -> ()
#include "kvlang_runtime.h"
#include "connection.h"

static int rwkernel_net_shutdownwrite(HostCall *call) {
    NetworkSocket *endpoint = network_socket(call, CONNECTED_SOCKET);
    if (!endpoint) return -EBADF;
    return shutdown(endpoint->descriptor, SHUT_WR) ? -errno : 0;
}
