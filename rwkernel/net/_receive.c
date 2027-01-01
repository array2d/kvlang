// def net/_receive(R int64 #connection, R int64 #limit) -> (W []uint8 #data)
#include "kvlang_runtime.h"
#include "connection.h"

static int rwkernel_net_receive(HostCall *call) {
    NetworkSocket *endpoint = network_socket(call, CONNECTED_SOCKET);
    if (!endpoint) return -EBADF;
    int64_t limit;
    if (!slot_integer(call->inputs[1].value, &limit) || limit <= 0) return -EINVAL;
    uint8_t block[65536];
    size_t capacity = limit < (int64_t)sizeof block ? (size_t)limit : sizeof block;
    ssize_t count;
    do {
        count = recv(endpoint->descriptor, block, capacity, 0);
    } while (count < 0 && errno == EINTR);
    return count < 0 ? -errno : put_result(call, 0, "[]uint8", block, (size_t)count);
}
