// def net/_send(R int64 #connection, R []uint8|[]char/utf32 #data) -> ()
#include "kvlang_runtime.h"
#include "connection.h"

static int rwkernel_net_send(HostCall *call) {
    NetworkSocket *endpoint = network_socket(call, CONNECTED_SOCKET);
    if (!endpoint) return -EBADF;
    KVLangSlice data = host_payload(&call->inputs[1]);
    size_t offset = 0;
    while (offset < data.length) {
        ssize_t count = send(endpoint->descriptor, data.data + offset, data.length - offset, MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return count ? -errno : -EPIPE;
        offset += count;
    }
    return 0;
}
